/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#define _GNU_SOURCE
#include "harmony.h"
#include "harmony_execution.h"
#include "harmony_frontend.h"
#include "harmony_frontend_internal.h"
#include "harmony_import.h"
#include "harmony_log.h"
#include "harmony_storage.h"
#include "harmony_system_events.h"
#include "gui/i18n.h"
#include "gui/log.h"
#include "common/utilities/build_info.h"
#include "common/utilities/vpad.h"
#include <yyjson.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_error.h>
#include <napi/native_api.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    napi_async_work work;
    napi_deferred promise;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    int id, fd, result;
    int64_t expected;
    char name[256], kind[8], root[4096], path[4096], error[512];
    _Atomic int canceled;
} Import;
typedef struct { int id; char kind[8]; } Pick;
typedef struct {
    napi_async_work work;
    napi_deferred promise;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    int fd, result;
    uint64_t written;
    char diagnostic[8192], error[512];
} Export;
static struct {
    pthread_mutex_t lock;
    pthread_cond_t idle;
    unsigned callbacks;
    char root[4096], libraries[4096], logs[4096];
    napi_threadsafe_function picker;
    int sequence, pending;
    char kind[8];
    SDL_DialogFileCallback callback;
    void* data;
    Import* importing;
    napi_module module;
} harmony = {.lock = PTHREAD_MUTEX_INITIALIZER, .idle = PTHREAD_COND_INITIALIZER};

static napi_value undefined(napi_env env) {
    napi_value value = NULL;
    napi_get_undefined(env, &value);
    return value;
}
static napi_value throw_error(napi_env env, const char* text) {
    napi_throw_error(env, NULL, text);
    return NULL;
}
static bool string_arg(napi_env env, napi_value value, char* output, size_t size) {
    size_t n = 0;
    return napi_get_value_string_utf8(env, value, NULL, 0, &n) == napi_ok && n < size &&
           napi_get_value_string_utf8(env, value, output, size, &n) == napi_ok && strlen(output) == n;
}
static bool integer_arg(napi_env env, napi_value value, int* result) {
    double n = 0;
    if (napi_get_value_double(env, value, &n) != napi_ok || !(n >= 0 && n <= INT_MAX)) return false;
    *result = (int)n;
    return n == *result;
}
static void answer(SDL_DialogFileCallback callback, void* data, const char* path, const char* error) {
    if (!callback) return;
    const char* paths[] = {path, NULL};
    if (error && *error) {
        SDL_SetError("%s", error);
        callback(data, NULL, -1);
    } else callback(data, paths, -1);
}
static void answer_done(SDL_DialogFileCallback callback) {
    if (!callback) return;
    pthread_mutex_lock(&harmony.lock);
    if (--harmony.callbacks == 0) pthread_cond_broadcast(&harmony.idle);
    pthread_mutex_unlock(&harmony.lock);
}
static void cancel_pending(int id, const char* error) {
    SDL_DialogFileCallback callback = NULL;
    void* data = NULL;
    pthread_mutex_lock(&harmony.lock);
    if (id && harmony.pending == id) {
        fprintf(stderr, "HarmonyOS picker request %d %s%s%s\n", id,
                error && *error ? "failed" : "canceled", error && *error ? ": " : "", error ? error : "");
        fflush(stderr);
        if (harmony.importing) atomic_store_explicit(&harmony.importing->canceled, 1, memory_order_release);
        else {
            callback = harmony.callback;
            data = harmony.data;
            harmony.callback = NULL;
            harmony.data = NULL;
            harmony.pending = 0;
            if (callback) ++harmony.callbacks;
        }
    }
    pthread_mutex_unlock(&harmony.lock);
    answer(callback, data, NULL, error);
    answer_done(callback);
}
static void call_picker(napi_env env, napi_value callback, void* context, void* data) {
    (void)context;
    Pick* pick = data;
    if (env && callback) {
        napi_value args[3], ignored, receiver = undefined(env);
        napi_create_int32(env, pick->id, &args[0]);
        napi_create_string_utf8(env, pick->kind, NAPI_AUTO_LENGTH, &args[1]);
        napi_create_string_utf8(env, !strcmp(pick->kind, "keys") ? "Import Switch keys" : "Import a Switch game",
                                NAPI_AUTO_LENGTH, &args[2]);
        if (napi_call_function(env, receiver, callback, 3, args, &ignored) != napi_ok) {
            bool pending = false;
            napi_is_exception_pending(env, &pending);
            if (pending) napi_get_and_clear_last_exception(env, &ignored);
            cancel_pending(pick->id, snx_tr("The system file picker could not open"));
        }
    }
    free(pick);
}
int gui_harmony_pick(const char* kind, SDL_DialogFileCallback done, void* data, char* error, size_t size) {
    if (!kind || (strcmp(kind, "game") && strcmp(kind, "keys")) || !done) return 0;
    Pick* pick = calloc(1, sizeof *pick);
    if (!pick) { snprintf(error, size, "%s", snx_tr("Cannot open the picker: out of memory")); return 0; }
    pthread_mutex_lock(&harmony.lock);
    if (!harmony.picker || !*harmony.root || harmony.pending) {
        snprintf(error, size, "%s", harmony.pending ? snx_tr("A file import is already open") : snx_tr("The file picker is not configured"));
        pthread_mutex_unlock(&harmony.lock);
        free(pick);
        return 0;
    }
    harmony.sequence = harmony.sequence == INT_MAX ? 1 : harmony.sequence + 1;
    harmony.pending = pick->id = harmony.sequence;
    snprintf(pick->kind, sizeof pick->kind, "%s", kind);
    snprintf(harmony.kind, sizeof harmony.kind, "%s", kind);
    harmony.callback = done;
    harmony.data = data;
    fprintf(stderr, "HarmonyOS picker request %d begins: kind=%s\n", pick->id, kind);
    napi_status status = napi_call_threadsafe_function(harmony.picker, pick, napi_tsfn_nonblocking);
    if (status != napi_ok) {
        harmony.pending = 0;
        harmony.callback = NULL;
        harmony.data = NULL;
        snprintf(error, size, "%s", snx_tr("The system file picker is unavailable"));
        free(pick);
    }
    pthread_mutex_unlock(&harmony.lock);
    return status == napi_ok;
}
void gui_harmony_picker_stop(void) {
    pthread_mutex_lock(&harmony.lock);
    harmony.callback = NULL;
    harmony.data = NULL;
    if (harmony.importing) atomic_store_explicit(&harmony.importing->canceled, 1, memory_order_release);
    else harmony.pending = 0;
    /* A completion may already own a copy of callback/data. Do not let App die until that call has returned. */
    while (harmony.callbacks) pthread_cond_wait(&harmony.idle, &harmony.lock);
    pthread_mutex_unlock(&harmony.lock);
}
/* Weak default hooks overridden by process_posix.c so parallel driver stdout/stderr pipe borrowing
   and session log redirection serialize cleanly without linker failure in standalone targets. */
__attribute__((weak)) void gui_driver_stdio_lock(void);
__attribute__((weak)) void gui_driver_stdio_unlock(void);
__attribute__((weak)) void gui_driver_stdio_lock(void) {}
__attribute__((weak)) void gui_driver_stdio_unlock(void) {}

const char* gui_harmony_libraries(void) { return *harmony.libraries ? harmony.libraries : NULL; }
const char* gui_harmony_log_folder(void) { return *harmony.logs ? harmony.logs : NULL; }
int gui_harmony_log_start(void) {
    static pthread_mutex_t log_start_lock = PTHREAD_MUTEX_INITIALIZER;
    static bool log_started = false;
    pthread_mutex_lock(&log_start_lock);
    if (log_started) {
        pthread_mutex_unlock(&log_start_lock);
        return 0;
    }
    int root = -1, directory = -1, log = -1, saved[2] = {-1, -1}, result = -1;
    const char* operation = "open application root for logs";
    if (!*harmony.root) {
        pthread_mutex_unlock(&log_start_lock);
        errno = EINVAL;
        return -1;
    }
    root = open(harmony.root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0) goto done;
    operation = "mkdirat logs";
    if (mkdirat(root, "logs", 0700) && errno != EEXIST) goto done;
    operation = "openat logs directory";
    directory = openat(root, "logs", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0) goto done;
    operation = "duplicate log setup descriptors";
    /* Keep setup descriptors away from stdio, which an app host may have closed. */
    if (root < 3) { int copy = fcntl(root, F_DUPFD_CLOEXEC, 3); close(root); root = copy; if (root < 0) goto done; }
    if (directory < 3) {
        int copy = fcntl(directory, F_DUPFD_CLOEXEC, 3);
        close(directory); directory = copy; if (directory < 0) goto done;
    }
    char why[512];
    operation = "rotate previous session logs";
    if (gui_harmony_logs_prepare(harmony.root, harmony.logs, why, sizeof why)) goto done;
    operation = "openat session-current.log";
    log = openat(directory, "session-current.log", O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (log < 0) goto done;
    operation = "duplicate session log descriptors";
    if (log < 3) { int copy = fcntl(log, F_DUPFD_CLOEXEC, 3); close(log); log = copy; if (log < 0) goto done; }
    gui_driver_stdio_lock();
    for (int i = 0; i < 2; ++i) {
        saved[i] = fcntl(i + 1, F_DUPFD_CLOEXEC, 3);
        if (saved[i] < 0 && errno != EBADF) {
            int err_save = errno;
            gui_driver_stdio_unlock();
            errno = err_save;
            goto done;
        }
    }
    fflush(NULL);
    operation = "dup2 session stdout/stderr";
    if (dup2(log, STDOUT_FILENO) < 0 || dup2(log, STDERR_FILENO) < 0) {
        int error = errno;
        for (int i = 0; i < 2; ++i) { if (saved[i] >= 0) dup2(saved[i], i + 1); else close(i + 1); }
        gui_driver_stdio_unlock();
        errno = error;
        goto done;
    }
    gui_driver_stdio_unlock();
    gui_log_folder(harmony.logs);
    fprintf(stderr, "\nScarletNX HarmonyOS session starts, pid %ld; %s\n", (long)getpid(), snx_build_info());
    fprintf(stderr, "%s\n", gui_harmony_execution_startup_snapshot());
    char system_events[768];
    gui_harmony_system_events_snapshot(system_events, sizeof system_events);
    fprintf(stderr, "%s\n", system_events);
    const char* paths[] = {"HOME", "TMPDIR", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME"};
    for (size_t i = 0; i < sizeof paths / sizeof paths[0]; ++i)
        fprintf(stderr, "HarmonyOS storage: %s=%s\n", paths[i], getenv(paths[i]) ? getenv(paths[i]) : "(unset)");
    result = 0;
    log_started = true;
done:;
    int error = errno;
    if (result) gui_harmony_log_io_error(operation, harmony.logs, error);
    for (int i = 0; i < 2; ++i) if (saved[i] >= 0) close(saved[i]);
    if (log >= 0) close(log);
    if (directory >= 0) close(directory);
    if (root >= 0) close(root);
    pthread_mutex_unlock(&log_start_lock);
    errno = error;
    return result;
}
const char* gui_harmony_own_folder(void) {
    if (!*harmony.root) return NULL;
    /* Keep the process cwd at "/" on HarmonyOS: vendor GraphicsAccelerate/GAME_AWARE libraries open
       system/etc/graphics_game/*.json via relative paths and fail GameAwareInit if chdir() moves cwd. */
    (void)chdir("/");
    return harmony.root;
}
static napi_value configure(napi_env env, napi_callback_info info) {
    napi_value args[2];
    size_t argc = 2;
    char files[4096], libraries[4096], root[4096], why[512];
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc != 2 ||
        !string_arg(env, args[0], files, sizeof files) || !string_arg(env, args[1], libraries, sizeof libraries) ||
        files[0] != '/' || strlen(files) + sizeof "/.scarletnx/logs" > sizeof harmony.root)
        return throw_error(env, snx_tr("configure needs an absolute private files directory and a native library directory"));
    if (!*libraries) {
        Dl_info own = {0};
        if (!dladdr((const void*)gui_harmony_libraries, &own) || !own.dli_fname || strlen(own.dli_fname) >= sizeof libraries)
            return throw_error(env, snx_tr("Cannot find libmain.so's native library directory"));
        snprintf(libraries, sizeof libraries, "%s", own.dli_fname);
        char* leaf = strrchr(libraries, '/');
        if (!leaf) return throw_error(env, snx_tr("libmain.so has no absolute library path"));
        *leaf = 0;
    }
    if (*libraries != '/') return throw_error(env, snx_tr("The native library directory must be absolute"));
    pthread_mutex_lock(&harmony.lock);
    if (*harmony.root) {
        pthread_mutex_unlock(&harmony.lock);
        return throw_error(env, snx_tr("ScarletNX is already configured for this process"));
    }
    if (gui_harmony_prepare_storage(files, root, sizeof root, why, sizeof why)) {
        pthread_mutex_unlock(&harmony.lock);
        return throw_error(env, why);
    }
    /* Legacy keys, temporary native images, and XDG data/cache paths all stay
       inside app-private storage. Run before SDL creates application threads. */
    if (gui_harmony_configure_environment(files, root, why, sizeof why)) {
        pthread_mutex_unlock(&harmony.lock);
        return throw_error(env, why);
    }
    snprintf(harmony.root, sizeof harmony.root, "%s", root);
    snprintf(harmony.logs, sizeof harmony.logs, "%s/logs", root);
    snprintf(harmony.libraries, sizeof harmony.libraries, "%s", libraries);
    pthread_mutex_unlock(&harmony.lock);
    gui_harmony_logs_bind(harmony.root, harmony.logs);
    gui_harmony_system_events_start(harmony.root);
    gui_harmony_execution_startup();
    return undefined(env);
}
static napi_value set_picker(napi_env env, napi_callback_info info) {
    napi_value callback, name;
    size_t argc = 1;
    napi_valuetype type;
    if (napi_get_cb_info(env, info, &argc, &callback, NULL, NULL) != napi_ok || argc != 1 ||
        napi_typeof(env, callback, &type) != napi_ok || type != napi_function)
        return throw_error(env, "setFilePicker needs a function");
    napi_threadsafe_function picker;
    napi_create_string_utf8(env, "ScarletNX FilePicker", NAPI_AUTO_LENGTH, &name);
    if (napi_create_threadsafe_function(env, callback, NULL, name, 1, 1, NULL, NULL, NULL, call_picker, &picker) != napi_ok)
        return throw_error(env, snx_tr("Cannot connect the system file picker"));
    napi_unref_threadsafe_function(env, picker);
    pthread_mutex_lock(&harmony.lock);
    if (harmony.pending) {
        pthread_mutex_unlock(&harmony.lock);
        napi_release_threadsafe_function(picker, napi_tsfn_abort);
        return throw_error(env, snx_tr("A file import is already open"));
    }
    napi_threadsafe_function previous = harmony.picker;
    harmony.picker = picker;
    pthread_mutex_unlock(&harmony.lock);
    if (previous) napi_release_threadsafe_function(previous, napi_tsfn_abort);
    return undefined(env);
}
static int import_canceled(void* data) { return atomic_load_explicit(&((Import*)data)->canceled, memory_order_acquire); }
static void import_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    Import* job = data;
    job->closing = true;
    atomic_store_explicit(&job->canceled, 1, memory_order_release);
    gui_harmony_picker_stop();
    /* Keep the environment alive until this work's completion releases the async cleanup handle. */
}
static void import_execute(napi_env env, void* data) {
    (void)env;
    Import* job = data;
    fprintf(stderr, "HarmonyOS import begins: kind=%s, bytes=%lld\n", job->kind, (long long)job->expected);
    job->result = gui_harmony_import_fd(job->root, job->fd, job->name, job->expected, job->kind,
                                        import_canceled, job, job->path, sizeof job->path, job->error, sizeof job->error);
    close(job->fd);
    job->fd = -1;
    fprintf(stderr, "HarmonyOS import %s: %s\n", job->result ? "failed" : "finished",
            job->result ? job->error : job->kind);
}
static void import_complete(napi_env env, napi_status status, void* data) {
    Import* job = data;
    if (job->fd >= 0) close(job->fd);
    if (status != napi_ok && !job->error[0]) snprintf(job->error, sizeof job->error, "%s", snx_tr("The import worker stopped"));
    bool ok = status == napi_ok && !job->result && !job->error[0];
    SDL_DialogFileCallback callback = NULL;
    void* userdata = NULL;
    pthread_mutex_lock(&harmony.lock);
    if (harmony.pending == job->id && harmony.importing == job) {
        callback = harmony.callback;
        userdata = harmony.data;
        harmony.callback = NULL;
        harmony.data = NULL;
        harmony.importing = NULL;
        harmony.pending = 0;
        if (callback) ++harmony.callbacks;
    }
    pthread_mutex_unlock(&harmony.lock);
    answer(callback, userdata, ok ? job->path : NULL, ok ? NULL : job->error);
    answer_done(callback);
    if (!job->closing) {
        napi_value value;
        if (ok) {
            napi_create_string_utf8(env, job->path, NAPI_AUTO_LENGTH, &value);
            napi_resolve_deferred(env, job->promise, value);
        } else {
            napi_value message;
            napi_create_string_utf8(env, *job->error ? job->error : snx_tr("File import failed"), NAPI_AUTO_LENGTH, &message);
            napi_create_error(env, NULL, message, &value);
            napi_reject_deferred(env, job->promise, value);
        }
    }
    napi_delete_async_work(env, job->work);
    napi_remove_async_cleanup_hook(job->cleanup);
    free(job);
}
static napi_value import_fd(napi_env env, napi_callback_info info) {
    napi_value args[5], promise = NULL, name;
    size_t argc = 5;
    int id = 0, source = -1;
    double size = 0;
    Import* job = calloc(1, sizeof *job);
    if (!job) return throw_error(env, snx_tr("Cannot import: out of memory"));
    job->fd = -1;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc != 5 ||
        !integer_arg(env, args[0], &id) || !id || !integer_arg(env, args[1], &source) ||
        !string_arg(env, args[2], job->name, sizeof job->name) ||
        napi_get_value_double(env, args[3], &size) != napi_ok || !(size >= -1 && size <= 9007199254740991.0) ||
        size != (int64_t)size || !string_arg(env, args[4], job->kind, sizeof job->kind)) {
        free(job);
        return throw_error(env, "Invalid importFd arguments");
    }
    job->id = id;
    job->expected = (int64_t)size;
    job->result = -1;
    pthread_mutex_lock(&harmony.lock);
    if (harmony.pending != id || harmony.importing || strcmp(harmony.kind, job->kind) || !*harmony.root) {
        pthread_mutex_unlock(&harmony.lock);
        free(job);
        return throw_error(env, snx_tr("This file picker request is no longer pending"));
    }
    /* Own a descriptor before returning to ArkTS. Its File may be closed after the promise settles. */
    job->fd = fcntl(source, F_DUPFD_CLOEXEC, 3);
    if (job->fd < 0) {
        pthread_mutex_unlock(&harmony.lock);
        free(job);
        cancel_pending(id, snx_tr("Cannot duplicate the selected file descriptor"));
        return throw_error(env, snx_tr("Cannot duplicate the selected file descriptor"));
    }
    snprintf(job->root, sizeof job->root, "%s", harmony.root);
    napi_status status = napi_create_promise(env, &job->promise, &promise);
    if (status == napi_ok) status = napi_create_string_utf8(env, "ScarletNX file import", NAPI_AUTO_LENGTH, &name);
    if (status == napi_ok)
        status = napi_create_async_work(env, NULL, name, import_execute, import_complete, job, &job->work);
    if (status == napi_ok) status = napi_add_async_cleanup_hook(env, import_teardown, job, &job->cleanup);
    if (status == napi_ok) {
        harmony.importing = job;
        status = napi_queue_async_work(env, job->work);
        if (status != napi_ok) harmony.importing = NULL;
    }
    pthread_mutex_unlock(&harmony.lock);
    if (status != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        close(job->fd);
        free(job);
        cancel_pending(id, snx_tr("Cannot start the file import worker"));
        return throw_error(env, snx_tr("Cannot start the file import worker"));
    }
    return promise;
}
static void export_execute(napi_env env, void* data) {
    (void)env;
    Export* job = data;
    job->result = gui_harmony_logs_export(job->fd, job->diagnostic, &job->written, job->error, sizeof job->error);
    close(job->fd);
    job->fd = -1;
}
static void export_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((Export*)data)->closing = true;
    /* Export is bounded; completion closes its descriptor and releases this environment's cleanup hold. */
}
static void export_complete(napi_env env, napi_status status, void* data) {
    Export* job = data;
    if (job->fd >= 0) close(job->fd);
    if (!job->closing) {
        napi_value value;
        if (status == napi_ok && !job->result) {
            napi_create_double(env, (double)job->written, &value);
            napi_resolve_deferred(env, job->promise, value);
        } else {
            napi_value message;
            napi_create_string_utf8(env, *job->error ? job->error : snx_tr("Log export failed"), NAPI_AUTO_LENGTH, &message);
            napi_create_error(env, NULL, message, &value);
            napi_reject_deferred(env, job->promise, value);
        }
    }
    napi_delete_async_work(env, job->work);
    napi_remove_async_cleanup_hook(job->cleanup);
    free(job);
}
static napi_value export_logs(napi_env env, napi_callback_info info) {
    napi_value args[2], promise, name;
    size_t argc = 2;
    int source;
    char diagnostic[4096];
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc != 2 ||
        !integer_arg(env, args[0], &source) || !string_arg(env, args[1], diagnostic, sizeof diagnostic))
        return throw_error(env, "exportLogs needs a writable descriptor and at most 4095 UTF-8 diagnostic bytes");
    Export* job = calloc(1, sizeof *job);
    if (!job) return throw_error(env, snx_tr("Cannot export logs: out of memory"));
    job->fd = fcntl(source, F_DUPFD_CLOEXEC, 3);
    job->result = -1;
    if (job->fd < 0) { free(job); return throw_error(env, snx_tr("Cannot duplicate the export file descriptor")); }
    char execution[GUI_HARMONY_EXECUTION_SIZE], system_events[768];
    gui_harmony_execution_snapshot(GUI_HARMONY_EXECUTION_EXPORT, execution, sizeof execution);
    gui_harmony_system_events_snapshot(system_events, sizeof system_events);
    int diagnostic_size = snprintf(job->diagnostic, sizeof job->diagnostic, "Build: %s\n%s\n%s\n%s\n%s", snx_build_info(),
                                   gui_harmony_execution_startup_snapshot(), execution, system_events, diagnostic);
    if (diagnostic_size < 0) snprintf(job->diagnostic, sizeof job->diagnostic, "[NATIVE DIAGNOSTIC FORMAT FAILED]\n");
    else if ((size_t)diagnostic_size >= sizeof job->diagnostic) {
        const size_t tail = sizeof job->diagnostic - 128;
        snprintf(job->diagnostic + tail, sizeof job->diagnostic - tail,
                 "\n[NATIVE DIAGNOSTIC INCOMPLETE: required=%d; capacity=%zu]\n", diagnostic_size, sizeof job->diagnostic);
    }
    napi_status status = napi_create_promise(env, &job->promise, &promise);
    if (status == napi_ok) status = napi_create_string_utf8(env, "ScarletNX log export", NAPI_AUTO_LENGTH, &name);
    if (status == napi_ok)
        status = napi_create_async_work(env, NULL, name, export_execute, export_complete, job, &job->work);
    if (status == napi_ok) status = napi_add_async_cleanup_hook(env, export_teardown, job, &job->cleanup);
    if (status == napi_ok) status = napi_queue_async_work(env, job->work);
    if (status != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        close(job->fd);
        free(job);
        return throw_error(env, snx_tr("Cannot start the log export worker"));
    }
    return promise;
}
static napi_value cancel_picker(napi_env env, napi_callback_info info) {
    napi_value args[2];
    size_t argc = 2;
    int id = 0;
    char error[512];
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc != 2 ||
        !integer_arg(env, args[0], &id) || !string_arg(env, args[1], error, sizeof error))
        return throw_error(env, "Invalid cancelPicker arguments");
    cancel_pending(id, error);
    return undefined(env);
}
extern void snx_ohos_motion_set_display_rotation(int rotation);
extern void snx_ohos_runtime_set_pause(int paused);
extern void snx_ohos_runtime_reload_ini(void);
extern void snx_ohos_runtime_state_action(int op, int slot);
extern int snx_ohos_runtime_state_submit(int op, int slot);
extern void snx_ohos_runtime_quit(void);
extern int snx_ohos_runtime_is_running(void);
extern void snx_ohos_runtime_request_screenshot(void);
extern char* snx_ohos_runtime_set_tv_mode_json(int choice);
extern char* snx_ohos_runtime_get_tv_mode_json(void);
extern char* snx_ohos_runtime_step_effect_json(int anti_aliasing);
extern char* snx_ohos_runtime_geek_action_json(const char* action, int slot);
extern char* snx_ohos_runtime_hud_snapshot_json(void);
extern char* snx_ohos_runtime_vpad_edit_json(const char* action, int control_idx, int value);
extern int snx_ohos_runtime_submit_swkbd(uint32_t ticket, int cancelled, const char* text);
extern int snx_ohos_runtime_resolve_controller_applet(uint32_t ticket, int cancelled);

/* Save-state completion receipt carrying optional exact failure reason from state.c. */
static pthread_mutex_t g_ohos_state_res_lk = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint32_t g_ohos_state_result = 0;
static char g_ohos_state_why[256] = {0};

int snx_ohos_runtime_pop_state_result(int* op, int* slot, int* ok, char* why_out, size_t why_size);

void snx_ohos_on_state_result_why(int op, int slot, int ok, const char* why) {
    pthread_mutex_lock(&g_ohos_state_res_lk);
    snprintf(g_ohos_state_why, sizeof g_ohos_state_why, "%s", (why && *why) ? why : "");
    uint32_t packed = (1u << 24) | (((uint32_t)(ok ? 1 : 0) & 0xffu) << 16) |
                      (((uint32_t)op & 0xffu) << 8) | ((uint32_t)slot & 0xffu);
    atomic_store_explicit(&g_ohos_state_result, packed, memory_order_release);
    pthread_mutex_unlock(&g_ohos_state_res_lk);
}

void snx_ohos_on_state_result(int op, int slot, int ok) {
    snx_ohos_on_state_result_why(op, slot, ok, "");
}

int snx_ohos_runtime_pop_state_result(int* op, int* slot, int* ok, char* why_out, size_t why_size) {
    if (why_out && why_size) why_out[0] = '\0';
    if (!(atomic_load_explicit(&g_ohos_state_result, memory_order_acquire) & (1u << 24))) return 0;
    pthread_mutex_lock(&g_ohos_state_res_lk);
    uint32_t packed = atomic_exchange_explicit(&g_ohos_state_result, 0, memory_order_acq_rel);
    if (packed & (1u << 24)) {
        if (why_out && why_size) snprintf(why_out, why_size, "%s", g_ohos_state_why);
        g_ohos_state_why[0] = '\0';
    }
    pthread_mutex_unlock(&g_ohos_state_res_lk);
    if (!(packed & (1u << 24))) return 0;
    if (op) *op = (int)((packed >> 8) & 0xffu);
    if (slot) *slot = (int)(packed & 0xffu);
    if (ok) *ok = (int)((packed >> 16) & 0xffu);
    return 1;
}

static napi_value set_display_rotation(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    int32_t rot = 0;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc < 1 ||
        napi_get_value_int32(env, args[0], &rot) != napi_ok)
        return undefined(env);
    snx_ohos_motion_set_display_rotation((int)rot);
    return undefined(env);
}
static napi_value set_game_paused(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1], result = NULL;
    bool paused = false;
    bool ok = false;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) == napi_ok && argc >= 1 &&
        napi_get_value_bool(env, args[0], &paused) == napi_ok && snx_ohos_runtime_is_running()) {
        snx_ohos_runtime_set_pause(paused ? 1 : 0);
        ok = true;
    }
    napi_get_boolean(env, ok, &result);
    return result;
}
static napi_value reload_game_settings(napi_env env, napi_callback_info info) {
    (void)info;
    napi_value result = NULL;
    bool ok = snx_ohos_runtime_is_running() != 0;
    if (ok) snx_ohos_runtime_reload_ini();
    napi_get_boolean(env, ok, &result);
    return result;
}
static napi_value game_state_action(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2], result = NULL;
    char op_str[32] = "";
    int slot = 0;
    int op = 0;
    bool ok = false;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) == napi_ok && argc >= 2 &&
        string_arg(env, args[0], op_str, sizeof op_str) && integer_arg(env, args[1], &slot) &&
        snx_ohos_runtime_is_running()) {
        if (!strcmp(op_str, "save")) op = 1;
        else if (!strcmp(op_str, "load")) op = 2;
        else if (!strcmp(op_str, "delete")) op = 3;
        if (op != 0 && slot >= 0 && slot <= 99) {
            pthread_mutex_lock(&g_ohos_state_res_lk);
            g_ohos_state_why[0] = '\0';
            atomic_store_explicit(&g_ohos_state_result, 0, memory_order_release);
            pthread_mutex_unlock(&g_ohos_state_res_lk);
            ok = snx_ohos_runtime_state_submit(op, slot) != 0;
        }
    }
    napi_get_boolean(env, ok, &result);
    return result;
}
static napi_value pop_game_state_result(napi_env env, napi_callback_info info) {
    (void)info;
    int op = 0, slot = 0, ok = 0;
    char why[256] = {0};
    if (!snx_ohos_runtime_pop_state_result(&op, &slot, &ok, why, sizeof why)) return undefined(env);
    napi_value obj = NULL, v_op = NULL, v_slot = NULL, v_ok = NULL, v_why = NULL;
    const char* op_name = op == 1 ? "save" : op == 2 ? "load" : op == 3 ? "delete" : "unknown";
    if (napi_create_object(env, &obj) != napi_ok) return undefined(env);
    napi_create_string_utf8(env, op_name, NAPI_AUTO_LENGTH, &v_op);
    napi_create_int32(env, slot, &v_slot);
    napi_get_boolean(env, ok != 0, &v_ok);
    napi_create_string_utf8(env, why, NAPI_AUTO_LENGTH, &v_why);
    napi_set_named_property(env, obj, "op", v_op);
    napi_set_named_property(env, obj, "slot", v_slot);
    napi_set_named_property(env, obj, "ok", v_ok);
    napi_set_named_property(env, obj, "why", v_why);
    return obj;
}

static napi_value quit_running_game(napi_env env, napi_callback_info info) {
    (void)info;
    napi_value result = NULL;
    snx_ohos_runtime_quit();
    SDL_Event q = {0};
    q.type = SDL_EVENT_QUIT;
    (void)SDL_PushEvent(&q);
    napi_get_boolean(env, true, &result);
    return result;
}

static napi_value napi_owned_json(napi_env env, char* json, const char* fallback) {
    napi_value out = NULL;
    const char* s = json ? json : fallback;
    napi_create_string_utf8(env, s, NAPI_AUTO_LENGTH, &out);
    free(json);
    return out ? out : undefined(env);
}

static napi_value set_game_tv_mode(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1] = {NULL};
    int32_t choice = -1;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) == napi_ok && argc >= 1) {
        (void)napi_get_value_int32(env, args[0], &choice);
    }
    return napi_owned_json(env, snx_ohos_runtime_set_tv_mode_json((int)choice),
                           "{\"ok\":false,\"error\":\"notRunning\"}");
}

static napi_value get_game_tv_mode(napi_env env, napi_callback_info info) {
    (void)info;
    return napi_owned_json(env, snx_ohos_runtime_get_tv_mode_json(),
                           "{\"ok\":false,\"running\":false,\"choice\":0,\"tvMode\":0}");
}

static napi_value request_game_screenshot(napi_env env, napi_callback_info info) {
    (void)info;
    napi_value result = NULL;
    bool ok = snx_ohos_runtime_is_running() != 0;
    if (ok) snx_ohos_runtime_request_screenshot();
    napi_get_boolean(env, ok, &result);
    return result;
}

static napi_value step_game_effect(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1] = {NULL};
    bool aa = true;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) == napi_ok && argc >= 1) {
        (void)napi_get_value_bool(env, args[0], &aa);
    }
    return napi_owned_json(env, snx_ohos_runtime_step_effect_json(aa ? 1 : 0),
                           "{\"ok\":false,\"value\":\"\"}");
}

static napi_value game_runtime_geek_action(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2] = {NULL, NULL};
    char action[32] = "status";
    int32_t slot = 1;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) == napi_ok) {
        if (argc >= 1) (void)string_arg(env, args[0], action, sizeof action);
        if (argc >= 2) (void)napi_get_value_int32(env, args[1], &slot);
    }
    return napi_owned_json(env, snx_ohos_runtime_geek_action_json(action, (int)slot),
                           "{\"ok\":false,\"recordingSlot\":0,\"replayingSlot\":0,\"renderDocAvailable\":false,\"message\":\"游戏未运行\"}");
}

static napi_value poll_runtime_hud_snapshot(napi_env env, napi_callback_info info) {
    (void)info;
    return napi_owned_json(env, snx_ohos_runtime_hud_snapshot_json(),
                           "{\"ok\":false,\"running\":false}");
}

static napi_value vpad_edit_control(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value args[3] = {NULL, NULL, NULL};
    char action[32] = "state";
    int32_t ctrl_idx = -1;
    int32_t val = 0;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) == napi_ok) {
        if (argc >= 1) (void)string_arg(env, args[0], action, sizeof action);
        if (argc >= 2) (void)napi_get_value_int32(env, args[1], &ctrl_idx);
        if (argc >= 3) (void)napi_get_value_int32(env, args[2], &val);
    }
    return napi_owned_json(env, snx_ohos_runtime_vpad_edit_json(action, (int)ctrl_idx, (int)val),
                           "{\"ok\":false,\"active\":false}");
}

static napi_value submit_swkbd_result(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value args[3] = {NULL, NULL, NULL}, result = NULL;
    uint32_t ticket = 0;
    bool cancelled = false;
    char text[3076] = {0};
    bool ok = false;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) == napi_ok && argc >= 3 &&
        napi_get_value_uint32(env, args[0], &ticket) == napi_ok &&
        napi_get_value_bool(env, args[1], &cancelled) == napi_ok &&
        string_arg(env, args[2], text, sizeof text)) {
        ok = snx_ohos_runtime_submit_swkbd(ticket, cancelled ? 1 : 0, text) != 0;
    }
    napi_get_boolean(env, ok, &result);
    return result;
}

static napi_value resolve_controller_applet(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2] = {NULL, NULL}, result = NULL;
    uint32_t ticket = 0;
    bool cancelled = false;
    bool ok = false;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) == napi_ok && argc >= 2 &&
        napi_get_value_uint32(env, args[0], &ticket) == napi_ok &&
        napi_get_value_bool(env, args[1], &cancelled) == napi_ok) {
        ok = snx_ohos_runtime_resolve_controller_applet(ticket, cancelled ? 1 : 0) != 0;
    }
    napi_get_boolean(env, ok, &result);
    return result;
}
static napi_value send_back_key(napi_env env, napi_callback_info info) {
    (void)info;
    SDL_Event down = {0};
    down.type = SDL_EVENT_KEY_DOWN;
    down.key.scancode = SDL_SCANCODE_AC_BACK;
    down.key.key = SDLK_AC_BACK;
    down.key.down = true;
    down.key.repeat = false;
    bool ok = SDL_PushEvent(&down);
    SDL_Event up = down;
    up.type = SDL_EVENT_KEY_UP;
    up.key.down = false;
    SDL_PushEvent(&up);
    napi_value result;
    napi_get_boolean(env, ok, &result);
    return result;
}
static void cleanup(void* data) {
    (void)data;
    hf_jobs_shutdown();
    gui_harmony_picker_stop();
    pthread_mutex_lock(&harmony.lock);
    napi_threadsafe_function picker = harmony.picker;
    harmony.picker = NULL;
    pthread_mutex_unlock(&harmony.lock);
    if (picker) napi_release_threadsafe_function(picker, napi_tsfn_abort);
}
static napi_value initialize(napi_env env, napi_value exports) {
    napi_property_descriptor properties[] = {
        {.utf8name = "configure", .method = configure},
        {.utf8name = "setFilePicker", .method = set_picker},
        {.utf8name = "importFd", .method = import_fd},
        {.utf8name = "cancelPicker", .method = cancel_picker},
        {.utf8name = "exportLogs", .method = export_logs},
        {.utf8name = "sendBackKey", .method = send_back_key},
        {.utf8name = "setDisplayRotation", .method = set_display_rotation},
        {.utf8name = "setGamePaused", .method = set_game_paused},
        {.utf8name = "reloadGameSettings", .method = reload_game_settings},
        {.utf8name = "gameStateAction", .method = game_state_action},
        {.utf8name = "popGameStateResult", .method = pop_game_state_result},
        {.utf8name = "quitRunningGame", .method = quit_running_game},
        {.utf8name = "frontendInit", .method = gui_harmony_frontend_init},
        {.utf8name = "storageStatus", .method = gui_harmony_storage_status},
        {.utf8name = "listGames", .method = gui_harmony_list_games},
        {.utf8name = "prepareLaunch", .method = gui_harmony_prepare_launch},
        {.utf8name = "prepareLegacyUi", .method = gui_harmony_prepare_legacy_ui},
        {.utf8name = "onFrontendEvent", .method = gui_harmony_on_frontend_event},
        {.utf8name = "jobsSnapshot", .method = gui_harmony_jobs_snapshot},
        {.utf8name = "enqueueRecompile", .method = gui_harmony_enqueue_recompile},
        {.utf8name = "enqueueAotPack", .method = gui_harmony_enqueue_aot_pack},
        {.utf8name = "cancelJob", .method = gui_harmony_cancel_job},
        {.utf8name = "removeJob", .method = gui_harmony_remove_job},
        {.utf8name = "jobLog", .method = gui_harmony_job_log},
        {.utf8name = "requestDumpIcons", .method = gui_harmony_request_dump_icons},
        {.utf8name = "launchCheck", .method = gui_harmony_launch_check},
        {.utf8name = "gameDetails", .method = gui_harmony_game_details},
        {.utf8name = "setAddonEnabled", .method = gui_harmony_set_addon_enabled},
        {.utf8name = "setModEnabled", .method = gui_harmony_set_mod_enabled},
        {.utf8name = "setCheatEnabled", .method = gui_harmony_set_cheat_enabled},
        {.utf8name = "deleteSaveState", .method = gui_harmony_delete_save_state},
        {.utf8name = "cleanCache", .method = gui_harmony_clean_cache},
        {.utf8name = "hideGame", .method = gui_harmony_hide_game},
        {.utf8name = "restoreGame", .method = gui_harmony_restore_game},
        {.utf8name = "listHiddenGames", .method = gui_harmony_list_hidden_games},
        {.utf8name = "removeGame", .method = gui_harmony_remove_game},
        {.utf8name = "importFile", .method = gui_harmony_import_file},
        {.utf8name = "exportFile", .method = gui_harmony_export_file},
        {.utf8name = "settingsSchema", .method = gui_harmony_settings_schema},
        {.utf8name = "readSettings", .method = gui_harmony_read_settings},
        {.utf8name = "writeSetting", .method = gui_harmony_write_setting},
        {.utf8name = "resetSettings", .method = gui_harmony_reset_settings},
        {.utf8name = "cleanOldSettings", .method = gui_harmony_clean_old_settings},
        {.utf8name = "moveOldFiles", .method = gui_harmony_move_old_files},
        {.utf8name = "storageDetails", .method = gui_harmony_storage_details},
        {.utf8name = "cleanLlvmCaches", .method = gui_harmony_clean_llvm_caches},
        {.utf8name = "listUsers", .method = gui_harmony_list_users},
        {.utf8name = "createUser", .method = gui_harmony_create_user},
        {.utf8name = "renameUser", .method = gui_harmony_rename_user},
        {.utf8name = "deleteUser", .method = gui_harmony_delete_user},
        {.utf8name = "selectUser", .method = gui_harmony_select_user},
        {.utf8name = "setUserMii", .method = gui_harmony_set_user_mii},
        {.utf8name = "listSaves", .method = gui_harmony_list_saves},
        {.utf8name = "packNcaFiles", .method = gui_harmony_pack_nca_files},
        {.utf8name = "runDeviceDiagnostics", .method = gui_harmony_run_device_diagnostics},
        {.utf8name = "checkRenderAdmission", .method = gui_harmony_check_render_admission},
        {.utf8name = "setGameTvMode", .method = set_game_tv_mode},
        {.utf8name = "getGameTvMode", .method = get_game_tv_mode},
        {.utf8name = "requestGameScreenshot", .method = request_game_screenshot},
        {.utf8name = "stepGameEffect", .method = step_game_effect},
        {.utf8name = "gameRuntimeGeekAction", .method = game_runtime_geek_action},
        {.utf8name = "pollRuntimeHudSnapshot", .method = poll_runtime_hud_snapshot},
        {.utf8name = "vpadEditControl", .method = vpad_edit_control},
        {.utf8name = "vpadLayoutConfig", .method = gui_harmony_vpad_layout_config},
        {.utf8name = "listConnectedGamepads", .method = gui_harmony_list_connected_gamepads},
        {.utf8name = "pollGamepadMappingPress", .method = gui_harmony_poll_gamepad_mapping_press},
        {.utf8name = "submitSwkbdResult", .method = submit_swkbd_result},
        {.utf8name = "resolveControllerApplet", .method = resolve_controller_applet}
    };
    if (napi_define_properties(env, exports, sizeof properties / sizeof properties[0], properties) != napi_ok)
        return NULL;
    napi_add_env_cleanup_hook(env, cleanup, NULL);
    return exports;
}
__attribute__((constructor)) static void register_module(void) {
    harmony.module = (napi_module){.nm_version = 1, .nm_register_func = initialize, .nm_modname = "main"};
    napi_module_register(&harmony.module);
}
