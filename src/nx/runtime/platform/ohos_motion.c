/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* HarmonyOS built-in gyroscope & accelerometer bridge (libohsensor.so, API 11+).
   Uses a process-lifetime dlopen handle (never dlclose) to subscribe on demand while a game runs. */
#include "nx/runtime/platform/ohos_motion.h"
#include "nx/runtime/platform/log.h"

#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#if defined(__OHOS__)
#include <dlfcn.h>
#include <pthread.h>

enum {
    OHOS_SENSOR_TYPE_ACCELEROMETER = 1,
    OHOS_SENSOR_TYPE_GYROSCOPE = 2,
    OHOS_SENSOR_SUCCESS = 0,
};

typedef struct OhosSensorSubscriptionId OhosSensorSubscriptionId;
typedef struct OhosSensorSubscriptionAttribute OhosSensorSubscriptionAttribute;
typedef struct OhosSensorSubscriber OhosSensorSubscriber;
typedef struct OhosSensorEvent OhosSensorEvent;
typedef void (*OhosSensorEventCallback)(OhosSensorEvent* event);

typedef int32_t (*FnSensorSubscribe)(const OhosSensorSubscriptionId*, const OhosSensorSubscriptionAttribute*,
                                     const OhosSensorSubscriber*);
typedef int32_t (*FnSensorUnsubscribe)(const OhosSensorSubscriptionId*, const OhosSensorSubscriber*);
typedef OhosSensorSubscriptionId* (*FnCreateSubId)(void);
typedef int32_t (*FnDestroySubId)(OhosSensorSubscriptionId*);
typedef int32_t (*FnSubIdSetType)(OhosSensorSubscriptionId*, int32_t);
typedef OhosSensorSubscriptionAttribute* (*FnCreateSubAttr)(void);
typedef int32_t (*FnDestroySubAttr)(OhosSensorSubscriptionAttribute*);
typedef int32_t (*FnSubAttrSetInterval)(OhosSensorSubscriptionAttribute*, int64_t);
typedef OhosSensorSubscriber* (*FnCreateSubscriber)(void);
typedef int32_t (*FnDestroySubscriber)(OhosSensorSubscriber*);
typedef int32_t (*FnSubscriberSetCb)(OhosSensorSubscriber*, OhosSensorEventCallback);
typedef int32_t (*FnEventGetType)(OhosSensorEvent*, int32_t*);
typedef int32_t (*FnEventGetData)(OhosSensorEvent*, float**, uint32_t*);

static struct {
    int loaded;
    int available;
    void* lib; /* process-lifetime handle; never dlclose */
    FnSensorSubscribe subscribe;
    FnSensorUnsubscribe unsubscribe;
    FnCreateSubId create_id;
    FnDestroySubId destroy_id;
    FnSubIdSetType id_set_type;
    FnCreateSubAttr create_attr;
    FnDestroySubAttr destroy_attr;
    FnSubAttrSetInterval attr_set_interval;
    FnCreateSubscriber create_sub;
    FnDestroySubscriber destroy_sub;
    FnSubscriberSetCb sub_set_cb;
    FnEventGetType event_get_type;
    FnEventGetData event_get_data;
} g_api;

static pthread_mutex_t g_ctl_lk = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_data_lk = PTHREAD_MUTEX_INITIALIZER;
/* HarmonyOS display.rotation (0=0deg, 1=90deg CW, 2=180deg, 3=270deg CW); -1 = not yet pushed by ArkTS. */
static _Atomic int g_display_rotation = -1;

void snx_ohos_motion_set_display_rotation(int rotation) {
    int norm = rotation & 3;
    int prev = atomic_exchange_explicit(&g_display_rotation, norm, memory_order_acq_rel);
    if (prev != norm) LOG("ohos-motion: display rotation=%d (prev=%d)\n", norm, prev);
}

static struct {
    int active;
    int gyro_ok;
    int accel_ok;
    int logged_once;
    int logged_sample;
    OhosSensorSubscriptionId* gyro_id;
    OhosSensorSubscriptionAttribute* gyro_attr;
    OhosSensorSubscriber* gyro_sub;
    OhosSensorSubscriptionId* accel_id;
    OhosSensorSubscriptionAttribute* accel_attr;
    OhosSensorSubscriber* accel_sub;
    float gyro[3];
    float accel[3];
    int has_gyro;
    int has_accel;
} g_m;

static int load_api(void) {
    if (g_api.loaded) return g_api.available;
    g_api.loaded = 1;
    g_api.lib = dlopen("libohsensor.so", RTLD_LAZY | RTLD_LOCAL);
    if (!g_api.lib) {
        LOG("ohos-motion: libohsensor.so unavailable (%s)\n", dlerror() ? dlerror() : "unknown");
        return 0;
    }
    g_api.subscribe = (FnSensorSubscribe)dlsym(g_api.lib, "OH_Sensor_Subscribe");
    g_api.unsubscribe = (FnSensorUnsubscribe)dlsym(g_api.lib, "OH_Sensor_Unsubscribe");
    g_api.create_id = (FnCreateSubId)dlsym(g_api.lib, "OH_Sensor_CreateSubscriptionId");
    g_api.destroy_id = (FnDestroySubId)dlsym(g_api.lib, "OH_Sensor_DestroySubscriptionId");
    g_api.id_set_type = (FnSubIdSetType)dlsym(g_api.lib, "OH_SensorSubscriptionId_SetType");
    g_api.create_attr = (FnCreateSubAttr)dlsym(g_api.lib, "OH_Sensor_CreateSubscriptionAttribute");
    g_api.destroy_attr = (FnDestroySubAttr)dlsym(g_api.lib, "OH_Sensor_DestroySubscriptionAttribute");
    g_api.attr_set_interval = (FnSubAttrSetInterval)dlsym(g_api.lib, "OH_SensorSubscriptionAttribute_SetSamplingInterval");
    g_api.create_sub = (FnCreateSubscriber)dlsym(g_api.lib, "OH_Sensor_CreateSubscriber");
    g_api.destroy_sub = (FnDestroySubscriber)dlsym(g_api.lib, "OH_Sensor_DestroySubscriber");
    g_api.sub_set_cb = (FnSubscriberSetCb)dlsym(g_api.lib, "OH_SensorSubscriber_SetCallback");
    g_api.event_get_type = (FnEventGetType)dlsym(g_api.lib, "OH_SensorEvent_GetType");
    g_api.event_get_data = (FnEventGetData)dlsym(g_api.lib, "OH_SensorEvent_GetData");

    g_api.available = g_api.subscribe && g_api.unsubscribe && g_api.create_id && g_api.destroy_id &&
                      g_api.id_set_type && g_api.create_attr && g_api.destroy_attr && g_api.attr_set_interval &&
                      g_api.create_sub && g_api.destroy_sub && g_api.sub_set_cb && g_api.event_get_type &&
                      g_api.event_get_data;
    if (!g_api.available) LOG("ohos-motion: libohsensor.so missing required symbols\n");
    return g_api.available;
}

static void on_sensor_event(OhosSensorEvent* event) {
    if (!event || !g_api.available) return;
    int32_t type = 0;
    float* data = NULL;
    uint32_t len = 0;
    if (g_api.event_get_type(event, &type) != OHOS_SENSOR_SUCCESS) return;
    if (g_api.event_get_data(event, &data, &len) != OHOS_SENSOR_SUCCESS || !data || len < 3) return;
    if (!isfinite(data[0]) || !isfinite(data[1]) || !isfinite(data[2])) return;

    pthread_mutex_lock(&g_data_lk);
    if (type == OHOS_SENSOR_TYPE_GYROSCOPE) {
        g_m.gyro[0] = data[0];
        g_m.gyro[1] = data[1];
        g_m.gyro[2] = data[2];
        g_m.has_gyro = 1;
    } else if (type == OHOS_SENSOR_TYPE_ACCELEROMETER) {
        g_m.accel[0] = data[0];
        g_m.accel[1] = data[1];
        g_m.accel[2] = data[2];
        g_m.has_accel = 1;
    }
    pthread_mutex_unlock(&g_data_lk);
}

static int subscribe_one(int32_t sensor_type, OhosSensorSubscriptionId** out_id,
                         OhosSensorSubscriptionAttribute** out_attr, OhosSensorSubscriber** out_sub,
                         int32_t* out_rc) {
    static const int64_t intervals_ns[3] = {5000000ll, 10000000ll, 20000000ll};
    OhosSensorSubscriptionId* id = g_api.create_id();
    OhosSensorSubscriptionAttribute* attr = g_api.create_attr();
    OhosSensorSubscriber* sub = g_api.create_sub();
    int32_t rc = -1;
    if (!id || !attr || !sub) {
        if (id) g_api.destroy_id(id);
        if (attr) g_api.destroy_attr(attr);
        if (sub) g_api.destroy_sub(sub);
        if (out_rc) *out_rc = -1;
        return 0;
    }
    g_api.id_set_type(id, sensor_type);
    g_api.sub_set_cb(sub, on_sensor_event);
    for (int i = 0; i < 3; i++) {
        g_api.attr_set_interval(attr, intervals_ns[i]);
        rc = g_api.subscribe(id, attr, sub);
        if (rc == OHOS_SENSOR_SUCCESS) {
            *out_id = id;
            *out_attr = attr;
            *out_sub = sub;
            if (out_rc) *out_rc = 0;
            return 1;
        }
    }
    g_api.destroy_id(id);
    g_api.destroy_attr(attr);
    g_api.destroy_sub(sub);
    if (out_rc) *out_rc = rc;
    return 0;
}

static void unsubscribe_one(int* ok, OhosSensorSubscriptionId** id, OhosSensorSubscriptionAttribute** attr,
                            OhosSensorSubscriber** sub) {
    if (*ok && *id && *sub && g_api.available) g_api.unsubscribe(*id, *sub);
    if (*id && g_api.available) g_api.destroy_id(*id);
    if (*attr && g_api.available) g_api.destroy_attr(*attr);
    if (*sub && g_api.available) g_api.destroy_sub(*sub);
    *ok = 0;
    *id = NULL;
    *attr = NULL;
    *sub = NULL;
}

static void stop_locked(void) {
    if (!g_m.active) return;
    unsubscribe_one(&g_m.gyro_ok, &g_m.gyro_id, &g_m.gyro_attr, &g_m.gyro_sub);
    unsubscribe_one(&g_m.accel_ok, &g_m.accel_id, &g_m.accel_attr, &g_m.accel_sub);
    g_m.active = 0;
    pthread_mutex_lock(&g_data_lk);
    memset(g_m.gyro, 0, sizeof g_m.gyro);
    memset(g_m.accel, 0, sizeof g_m.accel);
    g_m.has_gyro = 0;
    g_m.has_accel = 0;
    pthread_mutex_unlock(&g_data_lk);
}

void snx_ohos_motion_set_enabled(int enabled) {
    pthread_mutex_lock(&g_ctl_lk);
    if (!enabled) {
        stop_locked();
        pthread_mutex_unlock(&g_ctl_lk);
        return;
    }
    if (g_m.active) {
        pthread_mutex_unlock(&g_ctl_lk);
        return;
    }
    if (!load_api()) {
        pthread_mutex_unlock(&g_ctl_lk);
        return;
    }
    int32_t rc_gyro = -1, rc_accel = -1;
    g_m.gyro_ok = subscribe_one(OHOS_SENSOR_TYPE_GYROSCOPE, &g_m.gyro_id, &g_m.gyro_attr, &g_m.gyro_sub, &rc_gyro);
    g_m.accel_ok =
        subscribe_one(OHOS_SENSOR_TYPE_ACCELEROMETER, &g_m.accel_id, &g_m.accel_attr, &g_m.accel_sub, &rc_accel);
    g_m.active = g_m.gyro_ok || g_m.accel_ok;
    if (!g_m.logged_once) {
        g_m.logged_once = 1;
        LOG("ohos-motion: subscribe gyro=%d(rc=%d) accel=%d(rc=%d)\n", g_m.gyro_ok, rc_gyro, g_m.accel_ok, rc_accel);
    }
    pthread_mutex_unlock(&g_ctl_lk);
}

void snx_ohos_motion_shutdown(void) {
    pthread_mutex_lock(&g_ctl_lk);
    stop_locked();
    g_m.logged_once = 0;
    g_m.logged_sample = 0;
    pthread_mutex_unlock(&g_ctl_lk);
}

static void map_device_to_screen_rot(int rotation, const float d[3], float s[3]) {
    /* Device frame (portrait natural): +X right, +Y up, +Z out of screen.
       Screen frame (right-hand): s[0]=screen right, s[1]=screen up, s[2]=out of screen.
       HarmonyOS display.rotation is clockwise display rotation (verified in zhewiiu OhosMotionSensor.cpp):
         rotation=0 (0 deg):    sx = +d0, sy = +d1
         rotation=1 (90 deg CW): sx = +d1, sy = -d0
         rotation=2 (180 deg):  sx = -d0, sy = -d1
         rotation=3 (270 deg CW):sx = -d1, sy = +d0 */
    switch (rotation & 3) {
        case 1:
            s[0] = d[1];
            s[1] = -d[0];
            s[2] = d[2];
            break;
        case 2:
            s[0] = -d[0];
            s[1] = -d[1];
            s[2] = d[2];
            break;
        case 3:
            s[0] = -d[1];
            s[1] = d[0];
            s[2] = d[2];
            break;
        case 0:
        default:
            s[0] = d[0];
            s[1] = d[1];
            s[2] = d[2];
            break;
    }
}

int snx_ohos_motion_read(int display_orient, int window_w, int window_h, PadMotion out[2]) {
    float acc_dev[3], gyro_dev[3];
    int has_acc, has_gyro;
    pthread_mutex_lock(&g_data_lk);
    has_acc = g_m.has_accel;
    has_gyro = g_m.has_gyro;
    memcpy(acc_dev, g_m.accel, sizeof acc_dev);
    memcpy(gyro_dev, g_m.gyro, sizeof gyro_dev);
    pthread_mutex_unlock(&g_data_lk);

    if (!has_gyro && !has_acc) return 0;

    int raw_rot = atomic_load_explicit(&g_display_rotation, memory_order_acquire);
    int rot = raw_rot;
    if (rot < 0) {
        /* Fallback only if ArkTS has not pushed display.rotation yet; never trust SDL portrait report on landscape. */
        if (window_w >= window_h)
            rot = display_orient == SNX_OHOS_ORIENT_LANDSCAPE_FLIPPED ? 1 : 3;
        else
            rot = display_orient == SNX_OHOS_ORIENT_PORTRAIT_FLIPPED ? 2 : 0;
    }

    float acc_s[3] = {0.0f, 0.0f, 9.80665f};
    float gyro_s[3] = {0.0f, 0.0f, 0.0f};
    if (has_acc) map_device_to_screen_rot(rot, acc_dev, acc_s);
    if (has_gyro) map_device_to_screen_rot(rot, gyro_dev, gyro_s);

    PadMotion m;
    memset(&m, 0, sizeof m);
    /* Horizon handheld/pro frame (matches gamepad.c + hid_motion.c):
       flat screen-up => acc=(0,0,-1)g; right-hand gyro around +X right, +Y up, +Z out of screen. */
    m.acceleration[0] = -acc_s[0] / 9.80665f;
    m.acceleration[1] = -acc_s[1] / 9.80665f;
    m.acceleration[2] = -acc_s[2] / 9.80665f;
    m.angular_velocity[0] = gyro_s[0];
    m.angular_velocity[1] = gyro_s[1];
    m.angular_velocity[2] = gyro_s[2];
    m.valid = 1;

    if (!g_m.logged_sample) {
        g_m.logged_sample = 1;
        LOG("ohos-motion: first sample rot=%d(raw_rot=%d sdl=%d %dx%d) dev_acc=(%.2f,%.2f,%.2f) acc=(%.2f,%.2f,%.2f)g gyro=(%.2f,%.2f,%.2f)rad/s\n",
            rot, raw_rot, display_orient, window_w, window_h, acc_dev[0], acc_dev[1], acc_dev[2], m.acceleration[0],
            m.acceleration[1], m.acceleration[2], m.angular_velocity[0], m.angular_velocity[1], m.angular_velocity[2]);
    }

    out[0] = m;
    out[1] = m;
    return 1;
}

#else
void snx_ohos_motion_set_display_rotation(int rotation) { (void)rotation; }
void snx_ohos_motion_set_enabled(int enabled) { (void)enabled; }
void snx_ohos_motion_shutdown(void) {}
int snx_ohos_motion_read(int display_orient, int window_w, int window_h, PadMotion out[2]) {
    (void)display_orient;
    (void)window_w;
    (void)window_h;
    (void)out;
    return 0;
}
#endif
