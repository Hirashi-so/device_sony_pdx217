/* SPDX-License-Identifier: Apache-2.0 */
#define LOG_TAG "Pdx217Cirrus"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <log/log.h>
#include <tinyalsa/asoundlib.h>
#include "audio_hw.h"
#include "audio_amplifier.h"

struct calibration {
    uint8_t r[4], status[4], checksum[4];
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t worker;
static bool pending;
static int init_status = -ENODEV;
static unsigned int card;
static const char *const channels[] = {"L", "R"};

typedef int (*ta_size_fn)(uint32_t, uint32_t *);
typedef int (*ta_read_fn)(uint32_t, void *, uint32_t *);

static uint32_t be32(const uint8_t b[4]) {
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | b[3];
}

static int read_ta(ta_size_fn size, ta_read_fn read, uint32_t unit, uint8_t b[4]) {
    uint32_t n = 0;
    uint8_t raw[4];
    if (size(unit, &n) || n != sizeof(raw) ||
        read(unit, raw, &n) || n != sizeof(raw))
        return -EIO;
    for (unsigned int i = 0; i < sizeof(raw); ++i)
        b[i] = raw[sizeof(raw) - i - 1];
    return 0;
}

static int factory_calibration(struct calibration cal[2]) {
    void *lib = dlopen("libMiscTaWrapper.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        ALOGE("Cannot load factory TA reader: %s", dlerror());
        return -ENODEV;
    }
    ta_size_fn size = (ta_size_fn)dlsym(lib, "miscta_get_unit_size");
    ta_read_fn read = (ta_read_fn)dlsym(lib, "miscta_read_unit");
    int ret = 0;
    if (!size || !read) {
        ret = -ENOSYS;
        goto end;
    }
    for (unsigned int i = 0; i < 2; ++i) {
        uint32_t unit = i == 0 ? 4703 : 4709;
        if (read_ta(size, read, unit, cal[i].r) ||
            read_ta(size, read, unit + 1, cal[i].status) ||
            read_ta(size, read, unit + 2, cal[i].checksum)) {
            ALOGE("%s factory TA read failed", channels[i]);
            ret = -EIO;
            continue;
        }
        const uint32_t r = be32(cal[i].r);
        const uint32_t status = be32(cal[i].status);
        const uint32_t checksum = be32(cal[i].checksum);
        if (r == 0 || r == UINT32_MAX || status != 1 || checksum != r + status) {
            ALOGE("%s factory calibration is invalid", channels[i]);
            ret = -EINVAL;
        }
    }
end:
    dlclose(lib);
    return ret;
}

/* Reopen the mixer because firmware loading can register DSP controls dynamically. */
static int ctl(const char *ch, const char *name, int op, int value,
               const char *choice, uint8_t bytes[4]) {
    char full[128];
    int n = ch ? snprintf(full, sizeof(full), "%s %s", ch, name)
               : snprintf(full, sizeof(full), "%s", name);
    if (n < 0 || (size_t)n >= sizeof(full))
        return -EINVAL;
    struct mixer *m = mixer_open(card);
    if (!m)
        return -ENODEV;
    struct mixer_ctl *c = mixer_get_ctl_by_name(m, full);
    int ret = -ENOENT;
    if (c) {
        switch (op) {
        case 0: ret = mixer_ctl_get_value(c, 0); break;
        case 1: ret = mixer_ctl_set_value(c, 0, value); break;
        case 2: ret = mixer_ctl_set_enum_by_string(c, choice); break;
        case 3: ret = mixer_ctl_get_array(c, bytes, 4); break;
        case 4: ret = mixer_ctl_set_array(c, bytes, 4); break;
        }
    }
    mixer_close(m);
    return ret;
}

static int get(const char *ch, const char *name) {
    return ctl(ch, name, 0, 0, NULL, NULL);
}

static int set(const char *ch, const char *name, int value) {
    return ctl(ch, name, 1, value, NULL, NULL);
}

static int select_enum(const char *ch, const char *name, const char *value) {
    return ctl(ch, name, 2, 0, value, NULL);
}

static int get_bytes(const char *ch, const char *name, uint8_t bytes[4]) {
    return ctl(ch, name, 3, 0, NULL, bytes);
}

static int set_bytes(const char *ch, const char *name, uint8_t bytes[4]) {
    return ctl(ch, name, 4, 0, NULL, bytes);
}

static int set_wait(const char *ch, const char *name, int value) {
    int ret = set(ch, name, value);
    if (ret)
        return ret;
    for (unsigned int i = 0; i < 10; ++i) {
        ret = get(ch, name);
        if (ret == value)
            return 0;
        if (ret < 0)
            return ret;
        usleep(10000);
    }
    return -ETIMEDOUT;
}

static int protection_boot(const char *ch) {
    int ret;
    if ((ret = set_wait(ch, "DSP Booted", 0)) ||
        (ret = set_wait(ch, "DSP1 Preload Switch", 0)) ||
        (ret = select_enum(ch, "DSP1 Firmware", "Protection")) ||
        (ret = select_enum(ch, "PCM Source", "DSP")) ||
        (ret = set(ch, "DSP1 Preload Switch", 1)))
        return ret;
    for (unsigned int i = 0; i < 100; ++i) {
        uint8_t enable[4] = {0};
        usleep(10000);
        if (!get_bytes(ch, "DSP1 Protection cd CSPL_ENABLE", enable) &&
            be32(enable) == 1) {
            usleep(100000);
            return 0;
        }
    }
    return -ETIMEDOUT;
}

static int program_channel(const char *ch, struct calibration *cal) {
    int ret = protection_boot(ch);
    if (ret)
        return ret;
    ret = set(ch, "Hibernate Force Wake", 1);
    if (!ret) {
        ret = set_bytes(ch, "DSP1 Protection cd CAL_R", cal->r);
        if (!ret)
            ret = set_bytes(ch, "DSP1 Protection cd CAL_STATUS", cal->status);
        if (!ret)
            ret = set_bytes(ch, "DSP1 Protection cd CAL_CHECKSUM", cal->checksum);
    }
    /* Wake is scoped to the transaction, not held for the playback lifetime. */
    int cleanup = set(ch, "Hibernate Force Wake", 0);
    return ret ? ret : cleanup;
}

/* The stock PRO-I boots its protected speakers through the native MM1 endpoint. */
static int prime_pcm(void) {
    const char *route = "SEN_MI2S_RX Audio Mixer MultiMedia1";
    int previous = get(NULL, route);
    if (previous < 0)
        return previous;
    int ret = set(NULL, route, 1);
    if (ret) {
        (void)set(NULL, route, previous);
        return ret;
    }
    struct pcm_config cfg = {
        .channels = 2, .rate = 48000, .period_size = 1024,
        .period_count = 4, .format = PCM_FORMAT_S16_LE,
    };
    struct pcm *pcm = pcm_open(card, 0, PCM_OUT, &cfg);
    if (!pcm || !pcm_is_ready(pcm)) {
        ret = -EIO;
    } else {
        unsigned int bytes = pcm_frames_to_bytes(pcm, pcm_get_buffer_size(pcm));
        void *silence = bytes ? calloc(1, bytes) : NULL;
        if (!silence) {
            ret = -ENOMEM;
        } else {
            ret = pcm_write(pcm, silence, bytes);
            if (!ret)
                ret = pcm_write(pcm, silence, bytes);
            free(silence);
        }
    }
    if (pcm)
        pcm_close(pcm);
    int cleanup = set(NULL, route, previous);
    return ret ? ret : cleanup;
}

static int channel_error(const char *ch, uint32_t *fault) {
    uint8_t raw[4] = {0};
    int ret = set(ch, "Hibernate Force Wake", 1);
    if (!ret)
        ret = get_bytes(ch, "DSP1 Protection cd CSPL_ERRORNO", raw);
    int cleanup = set(ch, "Hibernate Force Wake", 0);
    if (ret || cleanup)
        return ret ? ret : cleanup;
    *fault = be32(raw);
    return 0;
}

static int verify_calibration(const char *ch, const struct calibration *cal) {
    const char *const names[] = {"DSP1 Protection cd CAL_R",
        "DSP1 Protection cd CAL_STATUS", "DSP1 Protection cd CAL_CHECKSUM"};
    const uint8_t *const expected[] = {cal->r, cal->status, cal->checksum};
    int ret = set(ch, "Hibernate Force Wake", 1);
    if (!ret) {
        for (unsigned int i = 0; i < 3; ++i) {
            uint8_t raw[4];
            ret = get_bytes(ch, names[i], raw);
            if (!ret && memcmp(raw, expected[i], sizeof(raw)))
                ret = -EIO;
            if (ret)
                break;
        }
    }
    int cleanup = set(ch, "Hibernate Force Wake", 0);
    if (!ret && !cleanup)
        ALOGI("%s factory calibration verified in DSP", ch);
    return ret ? ret : cleanup;
}

static void *initialize(void *unused __attribute__((unused))) {
    struct calibration cal[2] = {0};
    int ret = factory_calibration(cal);
    if (!ret) {
        if (card != 0 || get("L", "DSP Booted") < 0 ||
            get("R", "DSP Booted") < 0) {
            ret = -ENODEV;
        } else {
            int left = program_channel("L", &cal[0]);
            int right = program_channel("R", &cal[1]);
            ret = left ? left : right;
            if (ret)
                ALOGE("Protection firmware initialization L=%d R=%d", left, right);
            if (!ret)
                ret = prime_pcm();
            if (!ret) {
                left = verify_calibration("L", &cal[0]);
                right = verify_calibration("R", &cal[1]);
                ret = left ? left : right;
            }
        }
    }
    init_status = ret;
    if (ret)
        ALOGE("Speaker protection not initialized: %d", ret);
    else
        ALOGI("PRO-I speaker protection ready");
    return NULL;
}

/* The worker never acquires the primary HAL lock; init_check is the playback barrier. */
int pdx217_cirrus_init_check(void) {
    pthread_mutex_lock(&lock);
    if (pending) {
        int ret = pthread_join(worker, NULL);
        if (ret) {
            pthread_mutex_unlock(&lock);
            return -ret;
        }
        pending = false;
    }
    int ret = init_status;
    pthread_mutex_unlock(&lock);
    return ret;
}

int pdx217_cirrus_before_output(void) {
    int ret = pdx217_cirrus_init_check();
    if (ret)
        return ret;
    pthread_mutex_lock(&lock);
    if (init_status != 0) {
        ret = init_status;
        pthread_mutex_unlock(&lock);
        return ret;
    }
    for (unsigned int i = 0; i < 2; ++i) {
        uint32_t first = 0, second = 0;
        ret = channel_error(channels[i], &first);
        if (ret) {
            ALOGW("%s protection status read failed: %d", channels[i], ret);
            continue;
        }
        if (!first)
            continue;
        usleep(250000);
        ret = channel_error(channels[i], &second);
        if (ret) {
            ALOGW("%s protection status confirmation failed: %d", channels[i], ret);
            continue;
        }
        if (second) {
            /* Only a confirmed DSP fault triggers the stock reset/restart path. */
            ALOGE("%s confirmed protection fault: %#x -> %#x", channels[i], first, second);
            int left = set("L", "CCM Reset", 1);
            int right = set("R", "CCM Reset", 1);
            if (!left && !right)
                abort();
            init_status = -EREMOTEIO;
            pthread_mutex_unlock(&lock);
            return -EREMOTEIO;
        }
    }
    pthread_mutex_unlock(&lock);
    return 0;
}

int amplifier_open(void *adev) {
    struct audio_device *dev = adev;
    if (!dev || dev->snd_card < 0)
        return -EINVAL;
    pthread_mutex_lock(&lock);
    if (pending) {
        pthread_mutex_unlock(&lock);
        return -EBUSY;
    }
    card = (unsigned int)dev->snd_card;
    init_status = -EAGAIN;
    int ret = pthread_create(&worker, NULL, initialize, NULL);
    if (!ret)
        pending = true;
    else
        init_status = -ret;
    pthread_mutex_unlock(&lock);
    return -ret;
}

int amplifier_close(void) {
    int ret = pdx217_cirrus_init_check();
    return ret;
}

/* Initialization and health checks now own the amplifier lifecycle directly. */
#define PDX_UNUSED __attribute__((unused))
int amplifier_set_input_devices(uint32_t devices PDX_UNUSED) { return 0; }
int amplifier_set_output_devices(uint32_t devices PDX_UNUSED) { return 0; }
int amplifier_enable_devices(uint32_t devices PDX_UNUSED, bool enable PDX_UNUSED) { return 0; }
int amplifier_set_mode(audio_mode_t mode PDX_UNUSED) { return 0; }
int amplifier_output_stream_start(struct audio_stream_out *stream PDX_UNUSED, bool offload PDX_UNUSED) { return 0; }
int amplifier_input_stream_start(struct audio_stream_in *stream PDX_UNUSED) { return 0; }
int amplifier_output_stream_standby(struct audio_stream_out *stream PDX_UNUSED) { return 0; }
int amplifier_input_stream_standby(struct audio_stream_in *stream PDX_UNUSED) { return 0; }
int amplifier_set_parameters(struct str_parms *parms PDX_UNUSED) { return 0; }
int amplifier_out_set_parameters(struct str_parms *parms PDX_UNUSED) { return 0; }
int amplifier_in_set_parameters(struct str_parms *parms PDX_UNUSED) { return 0; }
int amplifier_set_feedback(void *adev PDX_UNUSED, uint32_t devices PDX_UNUSED, bool enable PDX_UNUSED) { return 0; }
