/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Background service thread, recompile/AOT queue, low-priority dump icon extraction,
   throttled NAPI threadsafe event push, and async launchCheck preflight. */
#define _GNU_SOURCE
#include "harmony_frontend.h"
#include "harmony_frontend_internal.h"
#include "common/utilities/common.h"
#include "common/utilities/game_ini.h"
#include "gui/aot.h"
#include "gui/browser.h"
#include "gui/gui_process.h"
#include "gui/launcher_core.h"
#include "gui/model.h"
#include "gui/queue.h"
#include "gui/steps.h"
#include <yyjson.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define JOB_LOG_CAP        (64u * 1024u)
#define JOB_PUSH_PERIOD_MS 100ull
#define ICON_TIMEOUT_MS    30000ull
#define SERVICE_STACK_SIZE (4u * 1024u * 1024u)
#define ICON_QUEUE_MAX     128u
#define ICON_FAILED_MAX    256u

typedef struct {
    napi_threadsafe_function tsfn;
    napi_ref cb_ref;
    bool closed;
} EventChannel;

typedef struct {
    uint32_t serial;
    char* data;
    size_t head;
    size_t len;
    bool truncated;
} JobLogRing;

typedef struct {
    char* dump_path;
    char* out_dir;
} IconTask;

static struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    bool inited;
    bool thread_started;
    bool shutting_down;
    pthread_t thread;

    EventChannel* channel;

    GuiQueue queue;
    GuiSteps steps;
    GuiProcess* proc;
    uint32_t running_serial;
    bool cancel_requested;
    JobLogRing logs[GUI_QUEUE_MAX];

    /* Low-priority icon extraction queue, paused immediately when real jobs or launch arrive. */
    GuiProcess* icon_proc;
    IconTask icon_active;
    uint64_t icon_started_ms;
    bool icon_aborted;
    uint32_t icon_pause_depth;
    bool icons_dirty;
    IconTask icon_queue[ICON_QUEUE_MAX];
    size_t icon_count;
    char* icon_failed[ICON_FAILED_MAX];
    size_t icon_failed_count;

    uint64_t last_import_push_ms;
    int last_import_pct;
} svc = {.lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER};

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static void ring_free(JobLogRing* r) {
    free(r->data);
    *r = (JobLogRing){0};
}

static JobLogRing* ring_find_locked(uint32_t serial, bool create) {
    int empty = -1;
    for (int i = 0; i < GUI_QUEUE_MAX; ++i) {
        if (svc.logs[i].serial == serial) return &svc.logs[i];
        if (svc.logs[i].serial == 0 && empty < 0) empty = i;
    }
    if (!create) return NULL;
    int slot = empty;
    if (slot < 0) {
        /* Evict an ended slot not currently in queue, or oldest slot 0. */
        slot = 0;
        for (int i = 0; i < GUI_QUEUE_MAX; ++i) {
            bool in_queue = false;
            for (int j = 0; j < svc.queue.count; ++j)
                if (svc.queue.job[j].serial == svc.logs[i].serial) in_queue = true;
            if (!in_queue) {
                slot = i;
                break;
            }
        }
        ring_free(&svc.logs[slot]);
    }
    svc.logs[slot].serial = serial;
    svc.logs[slot].data = (char*)malloc(JOB_LOG_CAP);
    if (!svc.logs[slot].data) {
        svc.logs[slot].serial = 0;
        return NULL;
    }
    svc.logs[slot].head = 0;
    svc.logs[slot].len = 0;
    svc.logs[slot].truncated = false;
    return &svc.logs[slot];
}

static void ring_append(JobLogRing* r, const char* chunk, size_t n) {
    if (!r || !r->data || n == 0) return;
    if (n >= JOB_LOG_CAP) {
        memcpy(r->data, chunk + (n - JOB_LOG_CAP), JOB_LOG_CAP);
        r->head = 0;
        r->len = JOB_LOG_CAP;
        r->truncated = true;
        return;
    }
    if (r->len + n > JOB_LOG_CAP) {
        size_t drop = (r->len + n) - JOB_LOG_CAP;
        r->head = (r->head + drop) % JOB_LOG_CAP;
        r->len -= drop;
        r->truncated = true;
    }
    size_t tail = (r->head + r->len) % JOB_LOG_CAP;
    size_t first = JOB_LOG_CAP - tail;
    if (first > n) first = n;
    memcpy(r->data + tail, chunk, first);
    if (n > first) memcpy(r->data, chunk + first, n - first);
    r->len += n;
}

static char* ring_tail_lines(const JobLogRing* r, int max_lines, bool* out_truncated) {
    if (out_truncated) *out_truncated = false;
    if (!r || !r->data || r->len == 0) return snx_strdup("");
    char* linear = (char*)malloc(r->len + 1);
    if (!linear) return snx_strdup("");
    size_t first = JOB_LOG_CAP - r->head;
    if (first > r->len) first = r->len;
    memcpy(linear, r->data + r->head, first);
    if (r->len > first) memcpy(linear + first, r->data, r->len - first);
    linear[r->len] = 0;

    bool truncated = r->truncated;
    size_t start = 0;
    if (max_lines > 0) {
        int lines = 0;
        size_t i = r->len;
        if (i > 0 && linear[i - 1] == '\n') --i;
        while (i > 0) {
            if (linear[i - 1] == '\n') {
                ++lines;
                if (lines >= max_lines) {
                    start = i;
                    truncated = true;
                    break;
                }
            }
            --i;
        }
    }
    if (out_truncated) *out_truncated = truncated;
    if (start == 0) return linear;
    char* sliced = snx_strdup(linear + start);
    free(linear);
    return sliced ? sliced : snx_strdup("");
}

static void ring_last_line(const JobLogRing* r, char* out, size_t out_size) {
    out[0] = 0;
    if (!r || !r->data || r->len == 0) return;
    char* text = ring_tail_lines(r, 4, NULL);
    if (!text) return;
    size_t len = strlen(text);
    while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r' || text[len - 1] == ' ')) --len;
    text[len] = 0;
    size_t start = len;
    while (start > 0 && text[start - 1] != '\n') --start;
    snprintf(out, out_size, "%s", text + start);
    free(text);
}

/* ---- Event TSFN push ---- */
static napi_value event_noop(napi_env env, napi_callback_info info) {
    (void)info;
    napi_value undef = NULL;
    napi_get_undefined(env, &undef);
    return undef;
}

static void event_tsfn_finalize(napi_env env, void* finalize_data, void* finalize_hint) {
    (void)finalize_hint;
    EventChannel* ch = (EventChannel*)finalize_data;
    if (!ch) return;
    if (env && ch->cb_ref) {
        napi_delete_reference(env, ch->cb_ref);
        ch->cb_ref = NULL;
    }
    free(ch);
}

static void event_js_cb(napi_env env, napi_value js_cb, void* context, void* data) {
    (void)js_cb;
    EventChannel* ch = (EventChannel*)context;
    char* json = (char*)data;
    if (env && ch && !ch->closed && ch->cb_ref && json) {
        napi_value cb = NULL, arg = NULL, undef = NULL, ignored = NULL;
        if (napi_get_reference_value(env, ch->cb_ref, &cb) == napi_ok && cb &&
            napi_get_undefined(env, &undef) == napi_ok &&
            napi_create_string_utf8(env, json, NAPI_AUTO_LENGTH, &arg) == napi_ok) {
            if (napi_call_function(env, undef, cb, 1, &arg, &ignored) != napi_ok) {
                bool pending = false;
                napi_is_exception_pending(env, &pending);
                if (pending) napi_get_and_clear_last_exception(env, &ignored);
            }
        }
    }
    free(json);
}

static void emit_event_locked(char* owned_json) {
    if (!owned_json) return;
    if (!svc.channel || svc.channel->closed || !svc.channel->tsfn) {
        free(owned_json);
        return;
    }
    if (napi_call_threadsafe_function(svc.channel->tsfn, owned_json, napi_tsfn_nonblocking) != napi_ok) {
        free(owned_json);
    }
}

static void emit_event_critical(napi_threadsafe_function tsfn, char* owned_json) {
    if (!tsfn || !owned_json) {
        free(owned_json);
        if (tsfn) napi_release_threadsafe_function(tsfn, napi_tsfn_release);
        return;
    }
    napi_status status = napi_call_threadsafe_function(tsfn, owned_json, napi_tsfn_nonblocking);
    if (status == napi_queue_full)
        status = napi_call_threadsafe_function(tsfn, owned_json, napi_tsfn_blocking);
    if (status != napi_ok) free(owned_json);
    napi_release_threadsafe_function(tsfn, napi_tsfn_release);
}

static const char* job_kind_str(GuiJobKind kind) {
    switch (kind) {
    case GUI_JOB_COMPILE: return "compile";
    case GUI_JOB_AOT: return "aot";
    default: return "recompile";
    }
}

static const char* job_state_str(GuiJobState state) {
    switch (state) {
    case GUI_JOB_WAITING: return "waiting";
    case GUI_JOB_RUNNING: return "running";
    case GUI_JOB_OK: return "ok";
    default: return "failed";
    }
}

static yyjson_mut_val* build_snapshot_obj_locked(yyjson_mut_doc* doc, uint64_t now) {
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);

    int run_idx = gui_queue_running(&svc.queue);
    uint32_t running_id = run_idx >= 0 ? svc.queue.job[run_idx].serial : 0;
    int overall = gui_queue_percent(&svc.queue);

    yyjson_mut_obj_add_uint(doc, root, "runningJobId", (uint64_t)running_id);
    yyjson_mut_obj_add_int(doc, root, "overallPercent", overall);

    yyjson_mut_val* arr = yyjson_mut_obj_add_arr(doc, root, "jobs");
    for (int i = 0; i < svc.queue.count; ++i) {
        const GuiJob* j = &svc.queue.job[i];
        const char* path = gui_queue_listed(&svc.queue, i);
        if (!path || !*path) path = gui_queue_file(&svc.queue, i);
        const char* name = gui_queue_name(&svc.queue, i);
        int place = gui_queue_place(&svc.queue, i);

        char step_label[16] = {0};
        char step_detail[128] = {0};
        char progress_text[64] = {0};
        if (j->state == GUI_JOB_RUNNING && svc.steps.count > 0) {
            const GuiStep* active = &svc.steps.step[svc.steps.count - 1];
            snprintf(step_label, sizeof step_label, "%s", active->label);
            snprintf(step_detail, sizeof step_detail, "%s", active->detail);
            gui_step_progress(active, GUI_PROGRESS_AMOUNT, now, progress_text, sizeof progress_text);
            if (!progress_text[0] && j->percent >= 0)
                snprintf(progress_text, sizeof progress_text, "%d%%", j->percent);
        } else if (j->percent >= 0) {
            snprintf(progress_text, sizeof progress_text, "%d%%", j->percent);
        }

        yyjson_mut_val* item = yyjson_mut_arr_add_obj(doc, arr);
        yyjson_mut_obj_add_uint(doc, item, "id", (uint64_t)j->serial);
        yyjson_mut_obj_add_str(doc, item, "kind", job_kind_str(j->kind));
        yyjson_mut_obj_add_str(doc, item, "state", job_state_str(j->state));
        yyjson_mut_obj_add_strcpy(doc, item, "path", path ? path : "");
        yyjson_mut_obj_add_strcpy(doc, item, "name", name ? name : "");
        yyjson_mut_obj_add_int(doc, item, "percent", j->percent);
        yyjson_mut_obj_add_strcpy(doc, item, "stepLabel", step_label);
        yyjson_mut_obj_add_strcpy(doc, item, "stepDetail", step_detail);
        yyjson_mut_obj_add_strcpy(doc, item, "progressText", progress_text);
        yyjson_mut_obj_add_strcpy(doc, item, "said", j->said);
        yyjson_mut_obj_add_int(doc, item, "place", place);
    }
    return root;
}

static char* serialize_snapshot_locked(uint64_t now) {
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = build_snapshot_obj_locked(doc, now);
    yyjson_mut_doc_set_root(doc, root);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化队列快照失败");
}

static void emit_jobs_changed_locked(uint64_t now) {
    if (!svc.channel || svc.channel->closed) return;
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return;
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_str(doc, root, "type", "jobsChanged");
    yyjson_mut_val* snap = build_snapshot_obj_locked(doc, now);
    yyjson_mut_obj_add_val(doc, root, "snapshot", snap);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    emit_event_locked(text);
}

static void emit_job_log_locked(uint32_t job_id, const char* chunk, size_t len) {
    if (!svc.channel || svc.channel->closed || !chunk || len == 0) return;
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return;
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_str(doc, root, "type", "jobLog");
    yyjson_mut_obj_add_uint(doc, root, "jobId", (uint64_t)job_id);
    yyjson_mut_obj_add_strncpy(doc, root, "chunk", chunk, len);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    emit_event_locked(text);
}

void hf_jobs_emit_library_changed(const char* reason) {
    char* text = NULL;
    napi_threadsafe_function tsfn = NULL;
    pthread_mutex_lock(&svc.lock);
    if (svc.channel && !svc.channel->closed && svc.channel->tsfn &&
        napi_acquire_threadsafe_function(svc.channel->tsfn) == napi_ok) {
        tsfn = svc.channel->tsfn;
    }
    pthread_mutex_unlock(&svc.lock);
    if (!tsfn) return;
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_str(doc, root, "type", "libraryChanged");
        yyjson_mut_obj_add_strcpy(doc, root, "reason", reason && *reason ? reason : "libraryEdit");
        text = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }
    emit_event_critical(tsfn, text);
}

void snx_ohos_emit_runtime_event(const char* json) {
    if (!json || !*json) return;
    char* copy = snx_strdup(json);
    if (!copy) return;
    pthread_mutex_lock(&svc.lock);
    emit_event_locked(copy);
    pthread_mutex_unlock(&svc.lock);
}

void hf_jobs_emit_game_exited_ex(int exit_code, const char* next_program, int next_program_index) {
    char* text = NULL;
    napi_threadsafe_function tsfn = NULL;
    pthread_mutex_lock(&svc.lock);
    if (svc.channel && !svc.channel->closed && svc.channel->tsfn &&
        napi_acquire_threadsafe_function(svc.channel->tsfn) == napi_ok) {
        tsfn = svc.channel->tsfn;
    }
    pthread_mutex_unlock(&svc.lock);
    if (!tsfn) return;
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_str(doc, root, "type", "gameExited");
        yyjson_mut_obj_add_int(doc, root, "exitCode", exit_code);
        if (next_program && *next_program) {
            yyjson_mut_obj_add_strcpy(doc, root, "nextProgram", next_program);
            yyjson_mut_obj_add_int(doc, root, "nextProgramIndex", next_program_index);
        }
        text = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }
    emit_event_critical(tsfn, text);
}

void hf_jobs_emit_game_exited(int exit_code) {
    hf_jobs_emit_game_exited_ex(exit_code, "", 0);
}

void hf_jobs_emit_import_progress(const char* kind, const char* file_name, const char* stage,
                                  uint64_t copied_bytes, uint64_t total_bytes, int percent, bool done) {
    uint64_t now = mono_ms();
    napi_threadsafe_function critical_tsfn = NULL;

    pthread_mutex_lock(&svc.lock);
    if (!svc.channel || svc.channel->closed || !svc.channel->tsfn) {
        pthread_mutex_unlock(&svc.lock);
        return;
    }
    if (!done && copied_bytes > 0) {
        int pct_diff = percent >= svc.last_import_pct ? (percent - svc.last_import_pct)
                                                      : (svc.last_import_pct - percent);
        if (now - svc.last_import_push_ms < 120ull && pct_diff < 2) {
            pthread_mutex_unlock(&svc.lock);
            return;
        }
    }
    svc.last_import_push_ms = now;
    svc.last_import_pct = done ? -1 : percent;
    if (done && napi_acquire_threadsafe_function(svc.channel->tsfn) == napi_ok) {
        critical_tsfn = svc.channel->tsfn;
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    char* text = NULL;
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_str(doc, root, "type", "importProgress");
        yyjson_mut_obj_add_strcpy(doc, root, "kind", kind ? kind : "");
        yyjson_mut_obj_add_strcpy(doc, root, "fileName", file_name ? file_name : "");
        yyjson_mut_obj_add_strcpy(doc, root, "stage", stage ? stage : "");
        yyjson_mut_obj_add_uint(doc, root, "copiedBytes", copied_bytes);
        yyjson_mut_obj_add_uint(doc, root, "totalBytes", total_bytes);
        yyjson_mut_obj_add_int(doc, root, "percent", percent);
        yyjson_mut_obj_add_bool(doc, root, "done", done);
        text = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }

    if (done) {
        pthread_mutex_unlock(&svc.lock);
        emit_event_critical(critical_tsfn, text);
    } else {
        emit_event_locked(text);
        pthread_mutex_unlock(&svc.lock);
    }
}

static bool icon_failed_has_locked(const char* dump_path) {
    for (size_t i = 0; i < svc.icon_failed_count; ++i)
        if (!strcmp(svc.icon_failed[i], dump_path)) return true;
    return false;
}

static void icon_failed_add_locked(const char* dump_path) {
    if (!dump_path || icon_failed_has_locked(dump_path)) return;
    if (svc.icon_failed_count >= ICON_FAILED_MAX) {
        free(svc.icon_failed[0]);
        memmove(svc.icon_failed, svc.icon_failed + 1, (ICON_FAILED_MAX - 1) * sizeof *svc.icon_failed);
        svc.icon_failed_count = ICON_FAILED_MAX - 1;
    }
    char* copy = snx_strdup(dump_path);
    if (copy) svc.icon_failed[svc.icon_failed_count++] = copy;
}

static void icon_task_free(IconTask* t) {
    free(t->dump_path);
    free(t->out_dir);
    *t = (IconTask){0};
}

static int queue_find_by_serial_locked(uint32_t serial) {
    for (int i = 0; i < svc.queue.count; ++i)
        if (svc.queue.job[i].serial == serial) return i;
    return -1;
}

/* Extract the temporary `cache/pack-*` directory path from a `--pack` driver job under svc.lock,
   returning an owned heap string so deletion runs safely after svc.lock is released. */
static char* dup_job_pack_temp_dir_locked(int idx) {
    if (idx < 0 || idx >= svc.queue.count) return NULL;
    const GuiJob* job = &svc.queue.job[idx];
    if (job->argc < 3) return NULL;
    const char** argv = (const char**)calloc((size_t)job->argc + 1, sizeof *argv);
    if (!argv) return NULL;
    gui_queue_argv(&svc.queue, idx, argv);
    char* found = NULL;
    for (int i = 1; i + 1 < job->argc; ++i) {
        if (argv[i] && !strcmp(argv[i], "--pack") && argv[i + 1] && argv[i + 1][0]) {
            const char* leaf = snx_path_leaf(argv[i + 1]);
            if (leaf && !strncmp(leaf, "pack-", 5)) {
                found = snx_strdup(argv[i + 1]);
            }
            break;
        }
    }
    free(argv);
    return found;
}

static void cleanup_pack_temp_dir(char* pack_dir) {
    if (!pack_dir) return;
    if (pack_dir[0]) {
        const char* leaf = snx_path_leaf(pack_dir);
        if (leaf && !strncmp(leaf, "pack-", 5) && !snx_is_link(pack_dir) && snx_is_dir(pack_dir)) {
            FrontendPaths paths = {0};
            if (hf_clone_paths(&paths)) {
                if (paths.cache_dir && *paths.cache_dir && hf_path_inside_dir(pack_dir, paths.cache_dir, false)) {
                    (void)snx_remove_tree(pack_dir);
                }
                hf_paths_free(&paths);
            }
        }
    }
    free(pack_dir);
}

/* ---- Background service thread ---- */
static void* service_thread_main(void* arg) {
    (void)arg;
    snx_thread_name("snx-frontend");

    char* read_buf = (char*)malloc(8192);
    char* log_pending = (char*)malloc(16384);
    size_t log_pending_len = 0;
    uint64_t last_push_ms = 0;
    if (!read_buf || !log_pending) {
        free(read_buf);
        free(log_pending);
        return NULL;
    }

    for (;;) {
        pthread_mutex_lock(&svc.lock);
        if (svc.shutting_down) {
            GuiProcess* p = svc.proc;
            GuiProcess* ip = svc.icon_proc;
            svc.proc = NULL;
            svc.icon_proc = NULL;
            icon_task_free(&svc.icon_active);
            pthread_mutex_unlock(&svc.lock);
            if (p) gui_process_destroy(p);
            if (ip) gui_process_destroy(ip);
            break;
        }

        /* 1. Active queue job running? */
        if (svc.proc) {
            GuiProcess* proc = svc.proc;
            uint32_t serial = svc.running_serial;
            bool canceled = svc.cancel_requested;
            pthread_mutex_unlock(&svc.lock);

            if (canceled) gui_process_terminate(proc);

            int n;
            size_t got = 0;
            while ((n = gui_process_read(proc, read_buf, 8192)) > 0) {
                uint64_t now = mono_ms();
                pthread_mutex_lock(&svc.lock);
                gui_steps_feed(&svc.steps, read_buf, (size_t)n, now);
                JobLogRing* ring = ring_find_locked(serial, true);
                if (ring) ring_append(ring, read_buf, (size_t)n);
                int idx = queue_find_by_serial_locked(serial);
                if (idx >= 0) svc.queue.job[idx].percent = gui_steps_percent(&svc.steps);
                pthread_mutex_unlock(&svc.lock);

                if (log_pending_len + (size_t)n <= 16384) {
                    memcpy(log_pending + log_pending_len, read_buf, (size_t)n);
                    log_pending_len += (size_t)n;
                } else {
                    pthread_mutex_lock(&svc.lock);
                    if (log_pending_len > 0) {
                        emit_job_log_locked(serial, log_pending, log_pending_len);
                        log_pending_len = 0;
                    }
                    emit_job_log_locked(serial, read_buf, (size_t)n);
                    pthread_mutex_unlock(&svc.lock);
                }
                got += (size_t)n;
                if (got >= 32768) break;
            }

            int status = 1;
            if (gui_process_finished(proc, &status)) {
                gui_process_destroy(proc);
                uint64_t now = mono_ms();

                pthread_mutex_lock(&svc.lock);
                svc.proc = NULL;
                if (log_pending_len > 0) {
                    emit_job_log_locked(serial, log_pending, log_pending_len);
                    log_pending_len = 0;
                }
                bool was_canceled = svc.cancel_requested;
                svc.cancel_requested = false;
                svc.running_serial = 0;
                gui_steps_finish(&svc.steps, !was_canceled && status == 0);

                char* pack_dir = NULL;
                int idx = queue_find_by_serial_locked(serial);
                if (idx >= 0) {
                    pack_dir = dup_job_pack_temp_dir_locked(idx);
                    GuiJob* job = &svc.queue.job[idx];
                    job->status = status;
                    job->ended_ms = now;
                    if (was_canceled) {
                        job->state = GUI_JOB_FAILED;
                        snprintf(job->said, sizeof job->said, "已取消");
                    } else if (status == 0) {
                        job->state = GUI_JOB_OK;
                        job->percent = 100;
                        snprintf(job->said, sizeof job->said, "完成");
                    } else {
                        job->state = GUI_JOB_FAILED;
                        char base_msg[96];
                        snprintf(base_msg, sizeof base_msg, "失败（退出码 %d）", status);
                        gui_steps_failure(&svc.steps, base_msg, job->said, sizeof job->said);
                        if (!svc.steps.refused[0]) {
                            char tail[128] = {0};
                            JobLogRing* ring = ring_find_locked(serial, false);
                            ring_last_line(ring, tail, sizeof tail);
                            if (tail[0]) snprintf(job->said, sizeof job->said, "%s", tail);
                        }
                    }
                }
                emit_jobs_changed_locked(now);
                last_push_ms = now;
                pthread_mutex_unlock(&svc.lock);

                cleanup_pack_temp_dir(pack_dir);
                hf_jobs_emit_library_changed("jobDone");
                continue;
            }

            uint64_t now = mono_ms();
            if (now - last_push_ms >= JOB_PUSH_PERIOD_MS) {
                pthread_mutex_lock(&svc.lock);
                if (log_pending_len > 0) {
                    emit_job_log_locked(serial, log_pending, log_pending_len);
                    log_pending_len = 0;
                }
                emit_jobs_changed_locked(now);
                pthread_mutex_unlock(&svc.lock);
                last_push_ms = now;
            }

            pthread_mutex_lock(&svc.lock);
            if (!svc.shutting_down && !svc.cancel_requested) {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 20000000l;
                if (ts.tv_nsec >= 1000000000l) {
                    ts.tv_sec += 1;
                    ts.tv_nsec -= 1000000000l;
                }
                pthread_cond_timedwait(&svc.cond, &svc.lock, &ts);
            }
            pthread_mutex_unlock(&svc.lock);
            continue;
        }

        /* 2. Active low-priority icon extractor running? Yield immediately if a real job or launch wants driver. */
        if (svc.icon_proc) {
            GuiProcess* iproc = svc.icon_proc;
            bool need_yield = (svc.icon_pause_depth > 0) || gui_queue_next(&svc.queue) >= 0 ||
                              (mono_ms() - svc.icon_started_ms > ICON_TIMEOUT_MS);
            if (need_yield && !svc.icon_aborted) {
                svc.icon_aborted = true;
            }
            bool aborted = svc.icon_aborted;
            pthread_mutex_unlock(&svc.lock);

            while (gui_process_read(iproc, read_buf, 8192) > 0) {}
            if (aborted) gui_process_terminate(iproc);

            int status = 1;
            if (gui_process_finished(iproc, &status)) {
                gui_process_destroy(iproc);
                bool emit_ready = false;

                pthread_mutex_lock(&svc.lock);
                svc.icon_proc = NULL;
                if (!svc.icon_aborted) {
                    char* jpg = svc.icon_active.out_dir ? snx_path_join(svc.icon_active.out_dir, "icon.jpg") : NULL;
                    char* png = svc.icon_active.out_dir ? snx_path_join(svc.icon_active.out_dir, "icon.png") : NULL;
                    char* tini = svc.icon_active.out_dir ? snx_path_join(svc.icon_active.out_dir, "title.ini") : NULL;
                    bool has_any = (jpg && snx_is_file(jpg)) || (png && snx_is_file(png)) || (tini && snx_is_file(tini));
                    if (status == 0 && has_any) {
                        emit_ready = true;
                    } else if (svc.icon_active.dump_path) {
                        icon_failed_add_locked(svc.icon_active.dump_path);
                    }
                    free(jpg);
                    free(png);
                    free(tini);
                }
                icon_task_free(&svc.icon_active);
                svc.icon_aborted = false;
                pthread_cond_broadcast(&svc.cond);
                pthread_mutex_unlock(&svc.lock);

                if (emit_ready) hf_jobs_emit_library_changed("iconReady");
                continue;
            }

            pthread_mutex_lock(&svc.lock);
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 20000000l;
            if (ts.tv_nsec >= 1000000000l) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000l;
            }
            pthread_cond_timedwait(&svc.cond, &svc.lock, &ts);
            pthread_mutex_unlock(&svc.lock);
            continue;
        }

        /* 3. Start next waiting job from queue. */
        int next_idx = gui_queue_next(&svc.queue);
        if (next_idx >= 0) {
            GuiJob* job = &svc.queue.job[next_idx];
            uint32_t serial = job->serial;
            const char** argv = (const char**)calloc((size_t)job->argc + 1, sizeof *argv);
            char** owned_argv = NULL;
            if (argv) {
                gui_queue_argv(&svc.queue, next_idx, argv);
                owned_argv = (char**)calloc((size_t)job->argc + 1, sizeof *owned_argv);
                if (owned_argv) {
                    for (int k = 0; k < job->argc; ++k) owned_argv[k] = snx_strdup(argv[k]);
                }
                free(argv);
            }
            uint64_t now = mono_ms();
            job->state = GUI_JOB_RUNNING;
            job->started_ms = now;
            job->percent = -1;
            job->said[0] = 0;
            svc.running_serial = serial;
            svc.cancel_requested = false;
            gui_steps_reset(&svc.steps);
            ring_find_locked(serial, true);
            emit_jobs_changed_locked(now);
            last_push_ms = now;
            pthread_mutex_unlock(&svc.lock);

            char start_err[256] = {0};
            GuiProcess* proc = owned_argv ? gui_process_create() : NULL;
            bool started = proc && gui_process_start(proc, (const char* const*)owned_argv, start_err, sizeof start_err);
            snx_launcher_play_argv_free(owned_argv);

            char* failed_pack_dir = NULL;
            pthread_mutex_lock(&svc.lock);
            if (started) {
                svc.proc = proc;
            } else {
                if (proc) gui_process_destroy(proc);
                int idx = queue_find_by_serial_locked(serial);
                if (idx >= 0) {
                    failed_pack_dir = dup_job_pack_temp_dir_locked(idx);
                    svc.queue.job[idx].state = GUI_JOB_FAILED;
                    svc.queue.job[idx].ended_ms = mono_ms();
                    snprintf(svc.queue.job[idx].said, sizeof svc.queue.job[idx].said, "%s",
                             start_err[0] ? start_err : "无法启动编译进程");
                }
                svc.running_serial = 0;
                emit_jobs_changed_locked(mono_ms());
            }
            pthread_mutex_unlock(&svc.lock);
            cleanup_pack_temp_dir(failed_pack_dir);
            continue;
        }

        /* 4. Queue is idle: start one low-priority dump icon extraction task if allowed. */
        if (svc.icon_pause_depth == 0 && svc.icon_count > 0) {
            svc.icons_dirty = false;
            IconTask task = svc.icon_queue[0];
            if (svc.icon_count > 1)
                memmove(svc.icon_queue, svc.icon_queue + 1, (svc.icon_count - 1) * sizeof *svc.icon_queue);
            svc.icon_count--;
            svc.icon_active = task;
            svc.icon_aborted = false;
            svc.icon_started_ms = mono_ms();
            pthread_mutex_unlock(&svc.lock);

            FrontendPaths paths = {0};
            bool have_paths = hf_clone_paths(&paths);
            char** argv = have_paths ? snx_launcher_icon_argv(paths.data_dir, task.dump_path, task.out_dir, NULL)
                                     : NULL;
            if (task.out_dir) snx_mkdirs(task.out_dir);
            char start_err[256] = {0};
            GuiProcess* iproc = argv ? gui_process_create() : NULL;
            bool started = iproc && gui_process_start(iproc, (const char* const*)argv, start_err, sizeof start_err);
            snx_launcher_play_argv_free(argv);
            hf_paths_free(&paths);

            pthread_mutex_lock(&svc.lock);
            if (started) {
                svc.icon_proc = iproc;
            } else {
                if (iproc) gui_process_destroy(iproc);
                icon_failed_add_locked(svc.icon_active.dump_path);
                icon_task_free(&svc.icon_active);
                pthread_cond_broadcast(&svc.cond);
            }
            pthread_mutex_unlock(&svc.lock);
            continue;
        }

        /* 5. Completely idle: wait for new work or shutdown. */
        pthread_cond_wait(&svc.cond, &svc.lock);
        pthread_mutex_unlock(&svc.lock);
    }

    free(read_buf);
    free(log_pending);
    return NULL;
}

static bool ensure_service_thread_locked(void) {
    if (svc.thread_started) return true;
    if (svc.shutting_down) return false;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, SERVICE_STACK_SIZE);
    int rc = pthread_create(&svc.thread, &attr, service_thread_main, NULL);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        fprintf(stderr, "HarmonyOS frontend: failed to start jobs service thread: %s\n", strerror(rc));
        return false;
    }
    svc.thread_started = true;
    return true;
}

void hf_jobs_init(void) {
    pthread_mutex_lock(&svc.lock);
    svc.inited = true;
    svc.shutting_down = false;
    pthread_mutex_unlock(&svc.lock);
}

void hf_jobs_shutdown(void) {
    pthread_mutex_lock(&svc.lock);
    svc.shutting_down = true;
    svc.cancel_requested = true;
    if (svc.icon_pause_depth < UINT32_MAX) svc.icon_pause_depth++;
    EventChannel* ch = svc.channel;
    svc.channel = NULL;
    if (ch) ch->closed = true;
    bool join = svc.thread_started;
    pthread_t tid = svc.thread;
    svc.thread_started = false;
    pthread_cond_broadcast(&svc.cond);
    pthread_mutex_unlock(&svc.lock);

    if (ch && ch->tsfn) napi_release_threadsafe_function(ch->tsfn, napi_tsfn_abort);
    if (join) pthread_join(tid, NULL);

    char* pack_dirs[GUI_QUEUE_MAX] = {NULL};
    int pack_count = 0;
    pthread_mutex_lock(&svc.lock);
    for (int i = 0; i < svc.queue.count && pack_count < GUI_QUEUE_MAX; ++i) {
        char* d = dup_job_pack_temp_dir_locked(i);
        if (d) pack_dirs[pack_count++] = d;
    }
    gui_queue_free(&svc.queue);
    for (int i = 0; i < GUI_QUEUE_MAX; ++i) ring_free(&svc.logs[i]);
    for (size_t i = 0; i < svc.icon_count; ++i) icon_task_free(&svc.icon_queue[i]);
    svc.icon_count = 0;
    svc.icons_dirty = false;
    for (size_t i = 0; i < svc.icon_failed_count; ++i) free(svc.icon_failed[i]);
    svc.icon_failed_count = 0;
    pthread_mutex_unlock(&svc.lock);

    for (int i = 0; i < pack_count; ++i) cleanup_pack_temp_dir(pack_dirs[i]);
}

bool hf_jobs_has_running(uint32_t* out_id, char* out_name, size_t out_name_size) {
    if (out_id) *out_id = 0;
    if (out_name && out_name_size) out_name[0] = 0;
    pthread_mutex_lock(&svc.lock);
    int idx = gui_queue_running(&svc.queue);
    bool running = idx >= 0 || svc.proc != NULL;
    if (idx >= 0) {
        if (out_id) *out_id = svc.queue.job[idx].serial;
        if (out_name && out_name_size) {
            const char* n = gui_queue_name(&svc.queue, idx);
            snprintf(out_name, out_name_size, "%s", n ? n : "");
        }
    }
    pthread_mutex_unlock(&svc.lock);
    return running;
}

uint32_t hf_jobs_active_id_for_path(const char* path) {
    if (!path || !*path) return 0;
    pthread_mutex_lock(&svc.lock);
    int idx = gui_queue_find(&svc.queue, path);
    uint32_t serial = idx >= 0 ? svc.queue.job[idx].serial : 0;
    pthread_mutex_unlock(&svc.lock);
    return serial;
}

void hf_jobs_abort_icons_and_wait(void) {
    pthread_mutex_lock(&svc.lock);
    if (svc.icon_pause_depth < UINT32_MAX) svc.icon_pause_depth++;
    if (svc.icon_proc) {
        svc.icon_aborted = true;
        pthread_cond_broadcast(&svc.cond);
        while (svc.icon_proc && svc.thread_started && !svc.shutting_down) {
            pthread_cond_wait(&svc.cond, &svc.lock);
        }
    }
    pthread_mutex_unlock(&svc.lock);
}

void hf_jobs_pause_icons_for_inspect(bool paused) {
    if (paused) {
        hf_jobs_abort_icons_and_wait();
        return;
    }
    pthread_mutex_lock(&svc.lock);
    if (svc.icon_pause_depth > 0) svc.icon_pause_depth--;
    if (svc.icon_pause_depth == 0) pthread_cond_broadcast(&svc.cond);
    pthread_mutex_unlock(&svc.lock);
}

/* ---- NAPI exports: §2.2 ---- */

napi_value gui_harmony_on_frontend_event(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc > 1) {
        napi_throw_error(env, NULL, "onFrontendEvent needs (cb: ((eventJson: string) => void) | null)");
        return NULL;
    }

    napi_valuetype type = napi_undefined;
    if (argc == 1 && napi_typeof(env, arg, &type) != napi_ok) {
        napi_throw_error(env, NULL, "onFrontendEvent invalid callback argument");
        return NULL;
    }
    if (argc == 1 && type != napi_null && type != napi_undefined && type != napi_function) {
        napi_throw_error(env, NULL, "onFrontendEvent callback must be a function, null, or undefined");
        return NULL;
    }

    EventChannel* next = NULL;
    if (argc == 1 && type == napi_function) {
        next = (EventChannel*)calloc(1, sizeof *next);
        if (!next) {
            char* err = hf_json_error("error", "注册事件监听失败：内存不足");
            napi_value res = hf_napi_json_string(env, err);
            free(err);
            return res;
        }
        napi_value name = NULL, noop = NULL;
        napi_status st = napi_create_reference(env, arg, 1, &next->cb_ref);
        if (st == napi_ok) st = napi_create_string_utf8(env, "ScarletNX FrontendEvent", NAPI_AUTO_LENGTH, &name);
        if (st == napi_ok) st = napi_create_function(env, "frontendEventNoop", NAPI_AUTO_LENGTH, event_noop, NULL, &noop);
        /* Pass non-null placeholder JS noop function as `func` to satisfy HarmonyOS NAPI TSFN compatibility. */
        if (st == napi_ok) {
            st = napi_create_threadsafe_function(env, noop, NULL, name, 256, 1, next, event_tsfn_finalize, next,
                                                 event_js_cb, &next->tsfn);
        }
        if (st != napi_ok) {
            if (next->cb_ref) napi_delete_reference(env, next->cb_ref);
            free(next);
            fprintf(stderr, "HarmonyOS frontend: onFrontendEvent create TSFN failed (status=%d)\n", (int)st);
            char* err = hf_json_error("error", "无法创建前端事件推送通道");
            napi_value res = hf_napi_json_string(env, err);
            free(err);
            return res;
        }
        napi_unref_threadsafe_function(env, next->tsfn);
    }

    pthread_mutex_lock(&svc.lock);
    EventChannel* prev = svc.channel;
    svc.channel = next;
    if (prev) prev->closed = true;
    pthread_mutex_unlock(&svc.lock);

    if (prev && prev->tsfn) napi_release_threadsafe_function(prev->tsfn, napi_tsfn_abort);
    return hf_napi_json_string(env, "{\"ok\":true}");
}

napi_value gui_harmony_jobs_snapshot(napi_env env, napi_callback_info info) {
    (void)info;
    pthread_mutex_lock(&svc.lock);
    char* text = serialize_snapshot_locked(mono_ms());
    pthread_mutex_unlock(&svc.lock);
    napi_value res = hf_napi_json_string(env, text);
    free(text);
    return res;
}

static const AddonSetRow* find_addon_set_for_game(const AddonSetList* addons, const char* path, const char* title_id,
                                                  bool is_dump) {
    if (!addons) return NULL;
    for (size_t i = 0; i < addons->count; ++i) {
        const AddonSetRow* s = &addons->sets[i];
        if (!is_dump && s->program && s->program[0] && (!strcmp(s->program, path) || snx_same_file(s->program, path)))
            return s;
        if (is_dump && s->dump && s->dump[0] && (!strcmp(s->dump, path) || snx_same_file(s->dump, path))) return s;
        if (title_id && title_id[0] && s->title_id[0] && !strcmp(s->title_id, title_id)) return s;
    }
    return NULL;
}

napi_value gui_harmony_enqueue_recompile(napi_env env, napi_callback_info info) {
    napi_value args[2] = {NULL, NULL};
    size_t argc = 2;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc < 1 || argc > 2) {
        napi_throw_error(env, NULL, "enqueueRecompile needs (path: string, optionsJson?: string)");
        return NULL;
    }
    char path[4096] = {0};
    if (!hf_napi_get_string(env, args[0], path, sizeof path)) {
        napi_throw_error(env, NULL, "enqueueRecompile path must be a valid string");
        return NULL;
    }
    bool with_addons = false;
    bool force = false;
    if (argc == 2) {
        napi_valuetype t1 = napi_undefined;
        if (napi_typeof(env, args[1], &t1) != napi_ok) {
            napi_throw_error(env, NULL, "enqueueRecompile invalid optionsJson");
            return NULL;
        }
        if (t1 != napi_undefined && t1 != napi_null) {
            if (t1 != napi_string) {
                napi_throw_error(env, NULL, "enqueueRecompile optionsJson must be a string");
                return NULL;
            }
            char* opt_str = NULL;
            if (!hf_napi_get_string_alloc(env, args[1], &opt_str, 16384)) {
                napi_throw_error(env, NULL, "enqueueRecompile failed to read optionsJson");
                return NULL;
            }
            if (opt_str[0]) {
                yyjson_doc* odoc = yyjson_read(opt_str, strlen(opt_str), 0);
                if (odoc && yyjson_is_obj(yyjson_doc_get_root(odoc))) {
                    yyjson_val* oroot = yyjson_doc_get_root(odoc);
                    yyjson_val* wa = yyjson_obj_get(oroot, "withAddons");
                    if (wa && yyjson_is_bool(wa)) with_addons = yyjson_get_bool(wa);
                    yyjson_val* fr = yyjson_obj_get(oroot, "force");
                    if (fr && yyjson_is_bool(fr)) force = yyjson_get_bool(fr);
                }
                yyjson_doc_free(odoc);
            }
            free(opt_str);
        }
    }
    (void)force;

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    if (!path[0] || !snx_path_exists(path)) {
        hf_paths_free(&paths);
        char* err = hf_json_error("notFound", "未找到指定的游戏或安装包文件");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    char* abs_path = hf_absolute_or_dup(path);
    bool is_recompiled = gui_game_folder(abs_path) ||
                         (paths.recompiled_dir && hf_path_inside_dir(abs_path, paths.recompiled_dir, false));
    bool is_dump = !is_recompiled && (gui_is_dump(snx_path_leaf(abs_path)) || snx_extracted_game(abs_path));

    if (!is_recompiled && !is_dump) {
        free(abs_path);
        hf_paths_free(&paths);
        char* err = hf_json_error("notFound", "该路径不是可编译的 Switch 游戏或安装包");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    if (is_dump && !snx_ends_with_nocase(snx_path_leaf(abs_path), ".nro") && !snx_extracted_game(abs_path)) {
        if (!paths.keys_path || !snx_is_file(paths.keys_path)) {
            free(abs_path);
            hf_paths_free(&paths);
            char* err = hf_json_error("keysMissing", "尚未安装 Switch 密钥（prod.keys），无法编译该安装包");
            napi_value res = hf_napi_json_string(env, err);
            free(err);
            return res;
        }
    }

    /* Resolve display title and optional update/DLC dumps. */
    char* display_name = NULL;
    char title_id[17] = {0};
    GameRowList rows = {0};
    AddonSetList addons = {0};
    char scan_err[256] = {0};
    if (hf_scan_game_rows(&paths, &rows, &addons, NULL, scan_err, sizeof scan_err)) {
        for (size_t i = 0; i < rows.count; ++i) {
            if (!strcmp(rows.rows[i].path, abs_path) || snx_same_file(rows.rows[i].path, abs_path)) {
                display_name = snx_strdup(rows.rows[i].title);
                snprintf(title_id, sizeof title_id, "%s", rows.rows[i].title_id);
                break;
            }
        }
    }
    if (!display_name) {
        if (is_recompiled) display_name = gui_game_shown(abs_path);
        if (!display_name || !*display_name) {
            free(display_name);
            display_name = snx_strdup(snx_path_leaf(abs_path));
        }
    }

    const char* const* updates = NULL;
    size_t update_count = 0;
    if (with_addons) {
        const AddonSetRow* set = find_addon_set_for_game(&addons, abs_path, title_id, is_dump);
        if (set && set->count > 0 && set->files) {
            updates = (const char* const*)set->files;
            update_count = set->count;
        }
    }

    char* target_prog = is_recompiled ? snx_launcher_played_program(abs_path) : snx_strdup(abs_path);
    int out_argc = 0;
    pthread_mutex_lock(hf_lock());
    hf_refresh_settings_locked();
    char** argv = snx_launcher_recompile_argv(hf_settings_locked(), paths.data_dir, target_prog, is_recompiled, updates,
                                              update_count, &out_argc);
    pthread_mutex_unlock(hf_lock());

    if (!argv || out_argc <= 0) {
        free(target_prog);
        free(display_name);
        hf_rows_free(&rows);
        hf_addon_sets_free(&addons);
        free(abs_path);
        hf_paths_free(&paths);
        char* err = hf_json_error("error", "构造编译参数失败");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    bool added = false;
    uint32_t job_id = 0;
    bool ok = false;
    pthread_mutex_lock(&svc.lock);
    int idx = gui_queue_add(&svc.queue, (const char* const*)argv, target_prog, abs_path, display_name,
                            is_recompiled ? GUI_JOB_RECOMPILE : GUI_JOB_COMPILE, is_recompiled, &added);
    if (idx >= 0) {
        svc.queue.job[idx].console = GUI_SWITCH;
        job_id = svc.queue.job[idx].serial;
        ok = ensure_service_thread_locked();
        if (ok) {
            emit_jobs_changed_locked(mono_ms());
            pthread_cond_broadcast(&svc.cond);
        }
    }
    pthread_mutex_unlock(&svc.lock);

    snx_launcher_play_argv_free(argv);
    free(target_prog);
    free(display_name);
    hf_rows_free(&rows);
    hf_addon_sets_free(&addons);
    free(abs_path);
    hf_paths_free(&paths);

    if (idx < 0) {
        char* err = hf_json_error("queueFull", "编译队列已满（最多 16 项），请先移除已完成任务");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }
    if (!ok) {
        char* err = hf_json_error("error", "无法启动后台编译服务线程");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    char* text = NULL;
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_bool(doc, root, "ok", true);
        yyjson_mut_obj_add_uint(doc, root, "jobId", (uint64_t)job_id);
        yyjson_mut_obj_add_bool(doc, root, "added", added);
        text = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }
    napi_value res = hf_napi_json_string(env, text ? text : "{\"ok\":true,\"jobId\":0,\"added\":false}");
    free(text);
    return res;
}

napi_value gui_harmony_enqueue_aot_pack(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1) {
        napi_throw_error(env, NULL, "enqueueAotPack needs (path: string)");
        return NULL;
    }
    char path[4096] = {0};
    if (!hf_napi_get_string(env, arg, path, sizeof path)) {
        napi_throw_error(env, NULL, "enqueueAotPack path must be a string");
        return NULL;
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    char* abs_path = hf_absolute_or_dup(path);
    if (!abs_path || !gui_game_folder(abs_path)) {
        free(abs_path);
        hf_paths_free(&paths);
        char* err = hf_json_error("error", "仅支持对已重编译的 Switch 游戏构建 AOT 加速包");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    char* folder = snx_dirname(abs_path);
    const char* name = folder ? snx_path_leaf(folder) : "";
    char* cache = (folder && *name) ? gui_aot_cache_path(folder, name) : NULL;
    free(folder);

    GuiAotInfo info_aot = {0};
    if (!cache || !snx_is_file(cache) || !gui_aot_cache_info(cache, &info_aot)) {
        free(cache);
        free(abs_path);
        hf_paths_free(&paths);
        char* err = hf_json_error("noCache", "该游戏尚无可用的 JIT 代码缓存，请先运行一次游戏后再构建 AOT 包");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }
    if (!gui_aot_levels_match("2", info_aot.opt)) {
        char msg[256];
        snprintf(msg, sizeof msg, "JIT 缓存优化等级（O%c）与当前重编译等级（O2）不匹配，请重新运行一次游戏刷新缓存",
                 info_aot.opt ? info_aot.opt : '?');
        free(cache);
        free(abs_path);
        hf_paths_free(&paths);
        char* err = hf_json_error("levelMismatch", msg);
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    char* played = snx_launcher_played_program(abs_path);
    char* shown = gui_game_shown(abs_path);
    const char* display_name = (shown && *shown) ? shown : snx_path_leaf(abs_path);

    int out_argc = 0;
    pthread_mutex_lock(hf_lock());
    hf_refresh_settings_locked();
    char** argv = snx_launcher_aot_argv(hf_settings_locked(), paths.data_dir, played, cache, '2', info_aot.hook,
                                        &out_argc);
    pthread_mutex_unlock(hf_lock());

    bool added = false;
    uint32_t job_id = 0;
    bool ok = false;
    int idx = -1;
    if (argv && out_argc > 0) {
        pthread_mutex_lock(&svc.lock);
        idx = gui_queue_add(&svc.queue, (const char* const*)argv, played, abs_path, display_name, GUI_JOB_AOT, true,
                            &added);
        if (idx >= 0) {
            svc.queue.job[idx].console = GUI_SWITCH;
            job_id = svc.queue.job[idx].serial;
            ok = ensure_service_thread_locked();
            if (ok) {
                emit_jobs_changed_locked(mono_ms());
                pthread_cond_broadcast(&svc.cond);
            }
        }
        pthread_mutex_unlock(&svc.lock);
    }

    snx_launcher_play_argv_free(argv);
    free(shown);
    free(played);
    free(cache);
    free(abs_path);
    hf_paths_free(&paths);

    if (idx < 0) {
        char* err = hf_json_error("queueFull", "编译队列已满（最多 16 项），请先移除已完成任务");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }
    if (!ok) {
        char* err = hf_json_error("error", "无法启动后台服务线程");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    char* text = NULL;
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_bool(doc, root, "ok", true);
        yyjson_mut_obj_add_uint(doc, root, "jobId", (uint64_t)job_id);
        yyjson_mut_obj_add_bool(doc, root, "added", added);
        text = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }
    napi_value res = hf_napi_json_string(env, text ? text : "{\"ok\":true,\"jobId\":0,\"added\":false}");
    free(text);
    return res;
}

napi_value gui_harmony_cancel_job(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    int id = 0;
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1 ||
        !hf_napi_get_int(env, arg, &id) || id <= 0) {
        napi_throw_error(env, NULL, "cancelJob needs a positive jobId integer");
        return NULL;
    }

    bool found = false;
    char* waiting_pack_dir = NULL;
    pthread_mutex_lock(&svc.lock);
    int idx = queue_find_by_serial_locked((uint32_t)id);
    if (idx >= 0) {
        GuiJobState st = svc.queue.job[idx].state;
        if (st == GUI_JOB_RUNNING) {
            svc.cancel_requested = true;
            if (svc.proc) gui_process_terminate(svc.proc);
            pthread_cond_broadcast(&svc.cond);
            found = true;
        } else if (st == GUI_JOB_WAITING) {
            waiting_pack_dir = dup_job_pack_temp_dir_locked(idx);
            gui_queue_remove(&svc.queue, idx);
            emit_jobs_changed_locked(mono_ms());
            found = true;
        }
    }
    pthread_mutex_unlock(&svc.lock);
    cleanup_pack_temp_dir(waiting_pack_dir);

    if (!found) {
        char* err = hf_json_error("notFound", "未找到处于等待或运行状态的该任务");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }
    return hf_napi_json_string(env, "{\"ok\":true}");
}

napi_value gui_harmony_remove_job(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    int id = 0;
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1 ||
        !hf_napi_get_int(env, arg, &id) || id <= 0) {
        napi_throw_error(env, NULL, "removeJob needs a positive jobId integer");
        return NULL;
    }

    const char* reason = NULL;
    char* removed_pack_dir = NULL;
    pthread_mutex_lock(&svc.lock);
    int idx = queue_find_by_serial_locked((uint32_t)id);
    if (idx < 0) {
        reason = "notFound";
    } else if (svc.queue.job[idx].state == GUI_JOB_RUNNING) {
        reason = "running";
    } else {
        uint32_t serial = svc.queue.job[idx].serial;
        removed_pack_dir = dup_job_pack_temp_dir_locked(idx);
        gui_queue_remove(&svc.queue, idx);
        JobLogRing* ring = ring_find_locked(serial, false);
        if (ring) ring_free(ring);
        emit_jobs_changed_locked(mono_ms());
    }
    pthread_mutex_unlock(&svc.lock);
    cleanup_pack_temp_dir(removed_pack_dir);

    if (reason) {
        const char* msg = !strcmp(reason, "running") ? "任务正在运行中，请先取消后再移除" : "未找到指定的任务";
        char* err = hf_json_error(reason, msg);
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }
    return hf_napi_json_string(env, "{\"ok\":true}");
}

napi_value gui_harmony_job_log(napi_env env, napi_callback_info info) {
    napi_value args[2] = {NULL, NULL};
    size_t argc = 2;
    int id = 0;
    int max_lines = 400;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc < 1 || argc > 2 ||
        !hf_napi_get_int(env, args[0], &id) || id <= 0) {
        napi_throw_error(env, NULL, "jobLog needs (jobId: number, maxLines?: number)");
        return NULL;
    }
    if (argc == 2) {
        napi_valuetype t1 = napi_undefined;
        if (napi_typeof(env, args[1], &t1) != napi_ok) {
            napi_throw_error(env, NULL, "jobLog invalid maxLines");
            return NULL;
        }
        if (t1 != napi_undefined && t1 != napi_null) {
            if (!hf_napi_get_int(env, args[1], &max_lines) || max_lines <= 0) {
                napi_throw_error(env, NULL, "jobLog maxLines must be a positive integer");
                return NULL;
            }
        }
    }

    bool truncated = false;
    char* text = NULL;
    pthread_mutex_lock(&svc.lock);
    JobLogRing* ring = ring_find_locked((uint32_t)id, false);
    text = ring_tail_lines(ring, max_lines, &truncated);
    pthread_mutex_unlock(&svc.lock);

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    char* out = NULL;
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_bool(doc, root, "ok", true);
        yyjson_mut_obj_add_int(doc, root, "jobId", id);
        yyjson_mut_obj_add_strcpy(doc, root, "text", text ? text : "");
        yyjson_mut_obj_add_bool(doc, root, "truncated", truncated);
        out = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }
    free(text);
    napi_value res = hf_napi_json_string(env, out ? out : "{\"ok\":true,\"jobId\":0,\"text\":\"\",\"truncated\":false}");
    free(out);
    return res;
}

/* The icon task of an already recompiled Switch game at p, when neither its data folder nor the dump cache holds one:
   1 with task filled, else 0. The caller queues task and owns its strings. */
static bool recompiled_icon_task(const FrontendPaths* paths, const char* p, IconTask* task) {
    *task = (IconTask){0};
    if (!p || !*p) return false;
    char* existing = gui_game_icon(p);
    if (existing) {
        free(existing);
        return false;
    }
    char* folder = snx_dirname(p);
    if (!folder) return false;
    const char* leaf = snx_path_leaf(folder);
    if (!leaf || !*leaf || snx_game_system(folder, leaf) != SNX_SYSTEM_SWITCH) {
        free(folder);
        return false;
    }
    int recorded = 0;
    char* source = snx_game_source(folder, leaf, &recorded);
    if (recorded && source && snx_is_link(source)) {
        char* target = snx_link_target(source);
        if (target) {
            free(source);
            source = target;
        }
    }
    char* src_abs = source ? hf_absolute_or_dup(source) : NULL;
    free(source);
    const char* src_leaf = src_abs ? snx_path_leaf(src_abs) : NULL;
    if (!src_abs || !snx_is_file(src_abs) || !gui_is_dump(src_leaf) || snx_ends_with_nocase(src_leaf, ".nro") ||
        snx_extracted_game(src_abs)) {
        free(src_abs);
        free(folder);
        return false;
    }
    char* out_dir = snx_format("%s/%s_data", folder, leaf);
    if (!out_dir || !snx_is_dir(out_dir)) {
        free(out_dir);
        out_dir = snx_launcher_dump_icon_dir(paths->cache_dir, paths->keys_path, src_abs);
    }
    free(folder);
    if (!out_dir) {
        free(src_abs);
        return false;
    }
    char* jpg = snx_path_join(out_dir, "icon.jpg");
    char* png = snx_path_join(out_dir, "icon.png");
    bool have = (jpg && snx_is_file(jpg)) || (png && snx_is_file(png));
    free(jpg);
    free(png);
    if (have || icon_failed_has_locked(src_abs)) {
        free(out_dir);
        free(src_abs);
        return false;
    }
    *task = (IconTask){.dump_path = src_abs, .out_dir = out_dir};
    return true;
}

napi_value gui_harmony_request_dump_icons(napi_env env, napi_callback_info info) {
    (void)info;
    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    if (!paths.keys_path || !snx_is_file(paths.keys_path)) {
        hf_paths_free(&paths);
        return hf_napi_json_string(env, "{\"ok\":true,\"queued\":0}");
    }

    GuiGames dumps = {0};
    GuiGames recompiled = {0};
    char scan_err[256] = {0};
    if (paths.dumps_dir && snx_is_dir(paths.dumps_dir))
        gui_games_add_deep(&dumps, paths.dumps_dir, GUI_GAMES_DUMP, FRONTEND_FOLDER_DEPTH, scan_err, sizeof scan_err);
    if (paths.recompiled_dir && snx_is_dir(paths.recompiled_dir))
        gui_games_add_deep(&recompiled, paths.recompiled_dir, GUI_GAMES_RUN, FRONTEND_FOLDER_DEPTH, scan_err,
                           sizeof scan_err);

    size_t queued = 0;
    pthread_mutex_lock(&svc.lock);
    svc.icons_dirty = true;
    for (size_t i = 0; i < dumps.count && svc.icon_count < ICON_QUEUE_MAX; ++i) {
        const char* p = dumps.paths[i];
        if (!p || !*p) continue;
        const char* leaf = snx_path_leaf(p);
        if (!gui_is_dump(leaf) || snx_ends_with_nocase(leaf, ".nro") || snx_extracted_game(p)) continue;

        char* abs = hf_absolute_or_dup(p);
        char* dir = snx_launcher_dump_icon_dir(paths.cache_dir, paths.keys_path, abs);
        if (!dir) {
            free(abs);
            continue;
        }
        char* jpg = snx_path_join(dir, "icon.jpg");
        char* png = snx_path_join(dir, "icon.png");
        char* tini = snx_path_join(dir, "title.ini");
        bool already = (jpg && snx_is_file(jpg)) || (png && snx_is_file(png)) || (tini && snx_is_file(tini));
        free(jpg);
        free(png);
        free(tini);

        if (already || icon_failed_has_locked(abs)) {
            free(dir);
            free(abs);
            continue;
        }
        bool dup = (svc.icon_active.dump_path && !strcmp(svc.icon_active.dump_path, abs));
        for (size_t k = 0; !dup && k < svc.icon_count; ++k)
            if (!strcmp(svc.icon_queue[k].dump_path, abs)) dup = true;
        if (dup) {
            free(dir);
            free(abs);
            continue;
        }
        svc.icon_queue[svc.icon_count++] = (IconTask){.dump_path = abs, .out_dir = dir};
        ++queued;
    }
    for (size_t i = 0; i < recompiled.count && svc.icon_count < ICON_QUEUE_MAX; ++i) {
        IconTask task = {0};
        if (!recompiled_icon_task(&paths, recompiled.paths[i], &task)) continue;
        bool dup = (svc.icon_active.dump_path && !strcmp(svc.icon_active.dump_path, task.dump_path));
        for (size_t k = 0; !dup && k < svc.icon_count; ++k)
            if (!strcmp(svc.icon_queue[k].dump_path, task.dump_path)) dup = true;
        if (dup) {
            icon_task_free(&task);
            continue;
        }
        svc.icon_queue[svc.icon_count++] = task;
        ++queued;
    }
    if ((queued > 0 || svc.icons_dirty) && ensure_service_thread_locked()) pthread_cond_broadcast(&svc.cond);
    pthread_mutex_unlock(&svc.lock);

    gui_games_free(&dumps);
    gui_games_free(&recompiled);
    hf_paths_free(&paths);

    char out[96];
    snprintf(out, sizeof out, "{\"ok\":true,\"queued\":%zu}", queued);
    return hf_napi_json_string(env, out);
}

/* ---- NAPI export: §2.3 launchCheck ---- */

typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    char path[4096];
    char* json;
} LaunchCheckJob;

static void launch_check_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((LaunchCheckJob*)data)->closing = true;
}

static void launch_check_execute(napi_env env, void* data) {
    (void)env;
    LaunchCheckJob* job = (LaunchCheckJob*)data;
    bool keys_installed = job->paths.keys_path && snx_is_file(job->paths.keys_path);

    uint32_t running_id = 0;
    char running_name[256] = {0};
    bool has_running = hf_jobs_has_running(&running_id, running_name, sizeof running_name);

    GameRowList rows = {0};
    AddonSetList addons = {0};
    MadeGames made = {0};
    char scan_err[512] = {0};
    if (!hf_scan_game_rows(&job->paths, &rows, &addons, &made, scan_err, sizeof scan_err)) {
        job->json = hf_json_error("error", scan_err[0] ? scan_err : "扫描游戏库失败");
        return;
    }

    const GameRow* match = NULL;
    for (size_t i = 0; i < rows.count; ++i) {
        if (!strcmp(rows.rows[i].path, job->path) || snx_same_file(rows.rows[i].path, job->path)) {
            match = &rows.rows[i];
            break;
        }
    }

    char* abs_target = hf_absolute_or_dup(job->path);
    const char* compiled_path = "";
    const char* action = "launch";
    const char* missing_src = "";
    char addon_summary[160] = {0};
    bool has_addon_dumps = false;
    bool room_warning = false;
    uint64_t need_bytes = 0, free_bytes = 0;
    char message[512] = {0};

    int cfg_backend = 0;
    bool rx_blocked = false;
    bool will_use_interp = false;
    int arch_bits = 0;
    char detected_tid[17] = {0};
    bool is_sparse_base = false;
    bool heavy_3d_hint = false;

    if (!match) {
        /* Target might be a dump hidden because it was already compiled into recompiled/. */
        const char* made_prog = hf_made_program(&made, abs_target);
        if (made_prog) {
            compiled_path = made_prog;
            for (size_t i = 0; i < rows.count; ++i) {
                if (!strcmp(rows.rows[i].path, made_prog) || snx_same_file(rows.rows[i].path, made_prog)) {
                    match = &rows.rows[i];
                    break;
                }
            }
            will_use_interp = hf_will_use_software_interpreter(made_prog, &cfg_backend, &rx_blocked);
            if (has_running) {
                action = "jobRunning";
                snprintf(message, sizeof message, "当前有编译任务正在运行，请等待完成或先取消任务");
            } else if (will_use_interp) {
                action = "launch";
                snprintf(message, sizeof message, "当前为纯软件解释器模式，免编译可直接启动");
            } else {
                action = "chooseCompiledOrRecompile";
                snprintf(message, sizeof message, "该安装包已有对应的已重编译游戏，可直接启动或重新编译");
            }
        } else {
            free(abs_target);
            hf_rows_free(&rows);
            hf_addon_sets_free(&addons);
            hf_made_free(&made);
            job->json = hf_json_error("notFound", "未在游戏库中找到该游戏");
            return;
        }
    } else {
        will_use_interp = hf_will_use_software_interpreter(match->path, &cfg_backend, &rx_blocked);
        const AddonSetRow* set = find_addon_set_for_game(&addons, match->path, match->title_id, match->is_dump);
        if (set && set->count > 0) {
            has_addon_dumps = true;
            hf_addon_summary(set, addon_summary, sizeof addon_summary);
        }

        if (has_running) {
            action = "jobRunning";
            snprintf(message, sizeof message, "当前有编译任务正在运行（%s），请等待完成或先取消任务",
                     running_name[0] ? running_name : "编译任务");
        } else if (!match->is_dump) {
            if (!strcmp(match->state, "sourceMissing")) {
                action = "sourceMissing";
                missing_src = match->source_path ? match->source_path : "";
                snprintf(message, sizeof message, "该游戏引用的源文件已缺失，请重新定位源文件");
            } else if (!strcmp(match->state, "needsRecompile") && !will_use_interp) {
                action = "needRecompile";
                snprintf(message, sizeof message, "该游戏与当前版本或 Mod 状态不匹配，需要重新编译后再启动");
            } else {
                action = "launch";
                snprintf(message, sizeof message, will_use_interp ? "纯软件解释器免编译直启" : "可直接启动");
            }
        } else {
            const char* leaf_name = snx_path_leaf(match->path);
            bool unencrypted_ext = snx_ends_with_nocase(leaf_name, ".nro") ||
                                   snx_ends_with_nocase(leaf_name, ".dnsp") ||
                                   snx_ends_with_nocase(leaf_name, ".dxci");
            const char* made_prog = hf_made_program(&made, match->path);
            if (will_use_interp) {
                if (made_prog && *made_prog) compiled_path = made_prog;
                if (!keys_installed && !unencrypted_ext) {
                    action = "keysMissing";
                    snprintf(message, sizeof message,
                             "运行加密 Switch 游戏需要先导入主机系统密钥（prod.keys），导入后在纯软件解释器模式下无需编译即可直接启动。");
                } else {
                    action = "launch";
                    snprintf(message, sizeof message, "纯软件解释器模式已就绪，免 AOT 编译直接启动");
                }
            } else {
                if (made_prog && *made_prog) {
                    compiled_path = made_prog;
                    action = "chooseCompiledOrRecompile";
                    snprintf(message, sizeof message, "该安装包已有对应的已重编译游戏，可直接启动或重新编译");
                } else {
                    action = "needCompile";
                    if (!keys_installed && !unencrypted_ext)
                        snprintf(message, sizeof message, "首次运行需要先安装 Switch 密钥（prod.keys）并进行编译");
                    else
                        snprintf(message, sizeof message, "首次运行前需要先编译该游戏安装包");
                }

                /* Disk room estimation matching main.c room_fits() via gui_room(). */
                uint64_t dump_size = snx_is_file(match->path) ? snx_file_size(match->path) : 0;
                if (dump_size > 0) {
                    SnxU64 work_free = 0, games_free = 0, total_tmp = 0;
                    const char* work_dir = (job->paths.work_dir && snx_is_dir(job->paths.work_dir)) ? job->paths.work_dir
                                                                                                    : job->paths.data_dir;
                    const char* games_dir = (job->paths.recompiled_dir && snx_is_dir(job->paths.recompiled_dir))
                                                ? job->paths.recompiled_dir
                                                : job->paths.data_dir;
                    if (!snx_disk_room(work_dir, &work_free, &total_tmp) &&
                        !snx_disk_room(games_dir, &games_free, &total_tmp)) {
                        bool shared = snx_same_disk(work_dir, games_dir) != 0;
                        bool fits = gui_room(dump_size, true, (uint64_t)work_free, (uint64_t)games_free, shared,
                                             &need_bytes, &free_bytes);
                        room_warning = !fits;
                    }
                }
            }
        }
    }

    /* Inspect 64-bit vs 32-bit NPDM architecture and sparse-base status before allowing launch. */
    if (!has_running && match) {
        char inspect_err[256] = {0};
        hf_jobs_pause_icons_for_inspect(true);
        hf_inspect_game_arch_and_title(&job->paths, match, &arch_bits, detected_tid, &is_sparse_base,
                                       inspect_err, sizeof inspect_err);
        hf_jobs_pause_icons_for_inspect(false);

        if (arch_bits == 32 && will_use_interp) {
            action = "unsupported32Bit";
            if (!rx_blocked && cfg_backend == 2) {
                snprintf(message, sizeof message,
                         "检测到《%s》为 32 位（ARMv7/AArch32）Switch 游戏。纯软件解释器仅支持 64 位（AArch64）游戏，已提前拦截以避免黑屏闪退；可在设置中将「CPU 执行引擎」切回「自动」或「高速重编译」后再编译运行。",
                         (match->title && match->title[0]) ? match->title : "该游戏");
            } else {
                snprintf(message, sizeof message,
                         "检测到《%s》为 32 位（ARMv7/AArch32）Switch 游戏。当前纯软件解释器模式仅支持 64 位（AArch64）Switch 游戏，已提前拦截以避免黑屏闪退。",
                         (match->title && match->title[0]) ? match->title : "该游戏");
            }
        } else if (!strcmp(action, "launch") && will_use_interp && match->is_dump && is_sparse_base) {
            action = "error";
            snprintf(message, sizeof message,
                     "该游戏本体为裁剪基座包（ExeFS 为空），无法单独直接运行，请先导入并合并配套升级档后再启动。");
        }

        const char* effective_tid = detected_tid[0] ? detected_tid : match->title_id;
        uint64_t rom_bytes = match->size_bytes;
        if (match->source_path && match->source_path[0] && snx_is_file(match->source_path)) {
            uint64_t src_sz = snx_file_size(match->source_path);
            if (src_sz > rom_bytes) rom_bytes = src_sz;
        }
        if (!strcmp(action, "launch") && will_use_interp && hf_is_heavy_3d_game(effective_tid, rom_bytes)) {
            heavy_3d_hint = true;
        }
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_bool(doc, root, "ok", strcmp(action, "error") != 0);
        yyjson_mut_obj_add_str(doc, root, "action", action);
        yyjson_mut_obj_add_uint(doc, root, "runningJobId", (uint64_t)running_id);
        yyjson_mut_obj_add_strcpy(doc, root, "runningJobName", running_name);
        yyjson_mut_obj_add_strcpy(doc, root, "compiledPath", compiled_path);
        yyjson_mut_obj_add_bool(doc, root, "hasAddonDumps", has_addon_dumps);
        yyjson_mut_obj_add_strcpy(doc, root, "addonSummary", addon_summary);
        yyjson_mut_obj_add_bool(doc, root, "roomWarning", room_warning);
        yyjson_mut_obj_add_uint(doc, root, "needBytes", need_bytes);
        yyjson_mut_obj_add_uint(doc, root, "freeBytes", free_bytes);
        yyjson_mut_obj_add_strcpy(doc, root, "missingSourcePath", missing_src);
        yyjson_mut_obj_add_bool(doc, root, "keysInstalled", keys_installed);
        yyjson_mut_obj_add_bool(doc, root, "is64Bit", arch_bits != 32);
        yyjson_mut_obj_add_int(doc, root, "archBits", arch_bits);
        yyjson_mut_obj_add_bool(doc, root, "willUseInterpreter", will_use_interp);
        yyjson_mut_obj_add_bool(doc, root, "heavy3dHint", heavy_3d_hint);
        yyjson_mut_obj_add_strcpy(doc, root, "message", message);
        job->json = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }
    if (!job->json) job->json = hf_json_error("error", "序列化启动检查结果失败");

    free(abs_target);
    hf_rows_free(&rows);
    hf_addon_sets_free(&addons);
    hf_made_free(&made);
}

static void launch_check_complete(napi_env env, napi_status status, void* data) {
    LaunchCheckJob* job = (LaunchCheckJob*)data;
    if (!job->closing) {
        char* fallback = NULL;
        const char* payload = job->json;
        if (status != napi_ok || !payload) {
            fallback = hf_json_error("error", "启动预检查工作线程异常结束");
            payload = fallback;
        }
        napi_resolve_deferred(env, job->deferred, hf_napi_json_string(env, payload));
        free(fallback);
    }
    napi_delete_async_work(env, job->work);
    napi_remove_async_cleanup_hook(job->cleanup);
    hf_paths_free(&job->paths);
    free(job->json);
    free(job);
}

napi_value gui_harmony_launch_check(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1) {
        napi_throw_error(env, NULL, "launchCheck needs (path: string)");
        return NULL;
    }
    LaunchCheckJob* job = (LaunchCheckJob*)calloc(1, sizeof *job);
    if (!job) {
        char* err = hf_json_error("error", "内存不足");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    if (!hf_napi_get_string(env, arg, job->path, sizeof job->path)) {
        free(job);
        napi_throw_error(env, NULL, "launchCheck path must be a string");
        return NULL;
    }
    if (!hf_clone_paths(&job->paths)) {
        free(job);
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }

    napi_value promise = NULL, name = NULL;
    napi_status st = napi_create_promise(env, &job->deferred, &promise);
    if (st == napi_ok) st = napi_create_string_utf8(env, "ScarletNX launchCheck", NAPI_AUTO_LENGTH, &name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, name, launch_check_execute, launch_check_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, launch_check_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        hf_paths_free(&job->paths);
        char* err = hf_json_error("error", "无法调度启动预检查任务");
        if (promise && job->deferred) {
            napi_resolve_deferred(env, job->deferred, hf_napi_json_string(env, err));
            free(err);
            free(job);
            return promise;
        }
        free(job);
        napi_value fallback = hf_napi_resolved_json(env, err);
        free(err);
        return fallback;
    }
    return promise;
}

int hf_jobs_enqueue_driver(const char* const* argv, const char* file, const char* listed, const char* name,
                           int kind, bool native, uint32_t* out_job_id, bool* out_added) {
    if (out_job_id) *out_job_id = 0;
    if (out_added) *out_added = false;
    bool added = false;
    uint32_t job_id = 0;
    bool ok = false;
    pthread_mutex_lock(&svc.lock);
    int idx = gui_queue_add(&svc.queue, argv, file, listed, name, (GuiJobKind)kind, native, &added);
    if (idx >= 0) {
        svc.queue.job[idx].console = GUI_SWITCH;
        job_id = svc.queue.job[idx].serial;
        ok = ensure_service_thread_locked();
        if (ok) {
            emit_jobs_changed_locked(mono_ms());
            pthread_cond_broadcast(&svc.cond);
        }
    }
    pthread_mutex_unlock(&svc.lock);
    if (idx < 0) return -1;
    if (!ok) return -2;
    if (out_job_id) *out_job_id = job_id;
    if (out_added) *out_added = added;
    return 0;
}
