// SPDX-License-Identifier: Apache-2.0
#ifndef PDX217_DVS_H
#define PDX217_DVS_H

/* The caller holds adev->lock for all state and routing changes. */
static struct {
    bool enabled;
    bool paused;
    bool faulted;
    struct stream_out *owner[AUDIO_USECASE_MAX];
    bool routed[AUDIO_USECASE_MAX];
    bool started[AUDIO_USECASE_MAX];
    bool suspended[AUDIO_USECASE_MAX];
    int index;
    int bt_delay;
    bool bt_delay_loaded;
    int sync_delay;
    bool sync_delay_loaded;
    audio_io_handle_t policy_io;
    int volume_route;
    float volume;
    int active;
    struct stream_out *bound_owner;
    audio_io_handle_t bound_io;
    snd_device_t bound_device;
    bool ready;
    int applied_index;
    int applied_delay;
    int applied_volume;
} pdx_dvs = { .active = -1, .applied_index = -1, .applied_delay = -1,
              .applied_volume = -1 };

#define DVS_ON "somc.media_vibration"
#define DVS_PATH "somc.media_vibration_path"
#define DVS_INDEX "somc.media_vibration_vol_idx"
#define DVS_PAUSE "somc.media_vibration_paused"
#define DVS_VOLUME "somc.media_vibration_audio_volume"
#define DVS_DELAY "somc.media_vibration_bt_delay"
#define DVS_GAIN_ROUTE "pdx217.dvs.gain_route"
#define DVS_POLICY_IO "pdx217.dvs.policy_io"
#define DVS_SYNC_DELAY "pdx217.dvs.sync_delay"
#define DVS_SYNC_DELAY_PROPERTY "persist.vendor.pdx217.dvs.sync_delay"
#define DVS_BT_DELAY_PROPERTY "persist.vendor.pdx217.dvs.bt_delay"
#define DVS_LOW_LATENCY "pdx217.dvs.low_latency"
#define DVS_LOW_LATENCY_PROPERTY "persist.vendor.pdx217.dvs.low_latency"
#define DVS_LOW_LATENCY_DEFAULT true

enum { DVS_ROUTE_NONE, DVS_ROUTE_SPEAKER, DVS_ROUTE_WIRED, DVS_ROUTE_A2DP };

static void pdx_dvs_load_delay(void)
{
    if (!pdx_dvs.bt_delay_loaded) {
        int n = property_get_int32(DVS_BT_DELAY_PROPERTY, 250);
        pdx_dvs.bt_delay = n >= 0 && n <= 500 ? n : 250;
        pdx_dvs.bt_delay_loaded = true;
    }
    if (!pdx_dvs.sync_delay_loaded) {
        int n = property_get_int32(DVS_SYNC_DELAY_PROPERTY, 0);
        pdx_dvs.sync_delay = n >= 0 && n <= 500 ? n : 0;
        pdx_dvs.sync_delay_loaded = true;
    }
}

static bool pdx_dvs_supported_id(audio_usecase_t id)
{
    return id == USECASE_AUDIO_PLAYBACK_DEEP_BUFFER ||
           id == USECASE_AUDIO_PLAYBACK_LOW_LATENCY ||
           (id >= USECASE_AUDIO_PLAYBACK_OFFLOAD && id <= USECASE_AUDIO_PLAYBACK_OFFLOAD9);
}

static const char *pdx_dvs_route_name(audio_usecase_t id, char *path, size_t size)
{
    if (!pdx_dvs_supported_id(id))
        return NULL;
    snprintf(path, size, "%s media-vibrator", use_case_table[id]);
    return path;
}

static bool pdx_dvs_ctl(struct audio_device *adev, const char *name, int value)
{
    struct mixer_ctl *ctl = mixer_get_ctl_by_name(adev->mixer, name);
    if (!ctl) {
        ALOGW("Pdx217Dvs: missing mixer control %s", name);
        return false;
    }
    for (unsigned int i = 0; i < mixer_ctl_get_num_values(ctl); ++i) {
        if (mixer_ctl_set_value(ctl, i, value) < 0) {
            ALOGW("Pdx217Dvs: rejected mixer control %s channel=%u value=%d", name, i, value);
            return false;
        }
    }
    return true;
}

extern int pdx217_dvs_prepare_backend(struct audio_device *adev,
                                      const struct audio_usecase *uc, bool a2dp);

/* A delay write restarts the Cirrus DSP, even if the value is unchanged. */
static bool pdx_dvs_set_delay(struct audio_device *adev, int delay)
{
    struct mixer_ctl *ctl = mixer_get_ctl_by_name(adev->mixer, "A2H Delay");
    if (!ctl || !mixer_ctl_get_num_values(ctl))
        return false;
    int current = mixer_ctl_get_value(ctl, 0);
    if (current < 0)
        return false;
    if (current == delay)
        return true;
    if (mixer_ctl_set_value(ctl, 0, delay) < 0)
        return false;
    return mixer_ctl_get_value(ctl, 0) == delay;
}

static int pdx_dvs_delay_for(snd_device_t device)
{
    pdx_dvs_load_delay();
    if (device == SND_DEVICE_OUT_BT_A2DP)
        return pdx_dvs.bt_delay;
    return pdx_dvs.sync_delay;
}

static int pdx_dvs_device_class(snd_device_t d)
{
    switch (d) {
    case SND_DEVICE_OUT_SPEAKER:
    case SND_DEVICE_OUT_SPEAKER_VBAT:
    case SND_DEVICE_OUT_SPEAKER_WSA:
    case SND_DEVICE_OUT_SPEAKER_SAFE:
    case SND_DEVICE_OUT_SPEAKER_REVERSE:
    case SND_DEVICE_OUT_SPEAKER_PROTECTED:
    case SND_DEVICE_OUT_SPEAKER_PROTECTED_VBAT:
    case SND_DEVICE_OUT_SPEAKER_PROTECTED_RAS:
    case SND_DEVICE_OUT_SPEAKER_PROTECTED_VBAT_RAS:
        return DVS_ROUTE_SPEAKER;
    case SND_DEVICE_OUT_HEADPHONES:
    case SND_DEVICE_OUT_HEADPHONES_HIFI_FILTER:
    case SND_DEVICE_OUT_HEADPHONES_44_1:
    case SND_DEVICE_OUT_LINE:
        return DVS_ROUTE_WIRED;
    case SND_DEVICE_OUT_BT_A2DP:
        return DVS_ROUTE_A2DP;
    default:
        return DVS_ROUTE_NONE;
    }
}

/* Low-latency PCM is an optional legacy transport extension, not an IV PAL stream. */
static bool pdx_dvs_low_latency_allowed(const struct audio_usecase *uc)
{
    const struct stream_out *out = uc->stream.out;
    const int route = pdx_dvs_device_class(uc->out_snd_device);
    const unsigned flags = (unsigned)out->flags;
    return property_get_bool(DVS_LOW_LATENCY_PROPERTY, DVS_LOW_LATENCY_DEFAULT) &&
           (flags & AUDIO_OUTPUT_FLAG_FAST) &&
           !(flags & ~(AUDIO_OUTPUT_FLAG_FAST | AUDIO_OUTPUT_FLAG_PRIMARY)) &&
           out->config.rate == 48000 && out->config.channels == 2 &&
           out->config.format == PCM_FORMAT_S16_LE &&
           (route == DVS_ROUTE_SPEAKER || route == DVS_ROUTE_WIRED);
}

static const char *pdx_dvs_reason = "uninitialized";
static const char *pdx_dvs_candidate_reason = "no_playback";
static int pdx_dvs_candidate_id = -1;
static int pdx_dvs_candidate_device = -1;

static struct audio_usecase *pdx_dvs_candidate(struct audio_device *adev)
{
    struct audio_usecase *candidate = NULL;
    struct listnode *node;
    pdx_dvs_candidate_reason = "no_playback";
    pdx_dvs_candidate_id = pdx_dvs_candidate_device = -1;
    if (pdx_dvs.faulted || !adev->audio_route || !adev->mixer ||
        adev->card_status != CARD_STATUS_ONLINE || adev->mode != AUDIO_MODE_NORMAL) {
        pdx_dvs_candidate_reason = "hal_unavailable_or_call";
        return NULL;
    }

    list_for_each(node, &adev->usecase_list) {
        struct audio_usecase *uc = node_to_item(node, struct audio_usecase, list);
        if (uc->id == USECASE_AUDIO_PLAYBACK_WITH_HAPTICS || uc->type == VOICE_CALL ||
            uc->type == PCM_HFP_CALL) {
            pdx_dvs_candidate_reason = "call_or_haptic_conflict";
            return NULL;
        }
        if (uc->type != PCM_PLAYBACK || !uc->stream.out || pdx_dvs.policy_io <= 0 ||
            uc->stream.out->handle != pdx_dvs.policy_io)
            continue;
        if (!pdx_dvs_supported_id(uc->id) ||
            (uc->stream.out->flags & (AUDIO_OUTPUT_FLAG_RAW | AUDIO_OUTPUT_FLAG_MMAP_NOIRQ))) {
            pdx_dvs_candidate_id = (int)uc->id;
            pdx_dvs_candidate_device = (int)uc->out_snd_device;
            pdx_dvs_candidate_reason = "unsupported_stream_type";
            continue;
        }
        if (!candidate) {
            pdx_dvs_candidate_id = (int)uc->id;
            pdx_dvs_candidate_device = (int)uc->out_snd_device;
        }
        if (uc->id == USECASE_AUDIO_PLAYBACK_LOW_LATENCY &&
            !pdx_dvs_low_latency_allowed(uc)) {
            if (!candidate) pdx_dvs_candidate_reason = "low_latency_not_eligible";
            continue;
        }
        if (!pdx_dvs.routed[uc->id] || pdx_dvs.owner[uc->id] != uc->stream.out) {
            if (!candidate) pdx_dvs_candidate_reason = "route_not_applied";
            continue;
        }
        if (!pdx_dvs_device_class(uc->out_snd_device)) {
            if (!candidate) pdx_dvs_candidate_reason = "unsupported_sound_device";
            continue;
        }
        if (audio_extn_passthru_is_passthrough_stream(uc->stream.out)) {
            if (!candidate) pdx_dvs_candidate_reason = "passthrough";
            continue;
        }
        /* Refuse ambiguous concurrent streams rather than mixing motor routes. */
        if (candidate) {
            pdx_dvs_candidate_reason = "multiple_streams";
            return NULL;
        }
        candidate = uc;
        pdx_dvs_candidate_id = (int)uc->id;
        pdx_dvs_candidate_device = (int)uc->out_snd_device;
        pdx_dvs_candidate_reason = "ready";
    }
    return candidate;
}

/* Read the same switches used by the PRO-I media-vibrator mixer paths. */
static bool pdx_dvs_route_is_active(struct audio_device *adev, audio_usecase_t id)
{
    static const int offload_fe[] = {4, 7, 10, 11, 12, 13, 14, 15, 16};
    int fe;
    char name[64];
    if (id == USECASE_AUDIO_PLAYBACK_DEEP_BUFFER)
        fe = 1;
    else if (id == USECASE_AUDIO_PLAYBACK_LOW_LATENCY)
        fe = 5;
    else if (id >= USECASE_AUDIO_PLAYBACK_OFFLOAD && id <= USECASE_AUDIO_PLAYBACK_OFFLOAD9)
        fe = offload_fe[id - USECASE_AUDIO_PLAYBACK_OFFLOAD];
    else
        return false;
    snprintf(name, sizeof(name), "PRI_MI2S_RX Audio Mixer MultiMedia%d", fe);
    struct mixer_ctl *route = mixer_get_ctl_by_name(adev->mixer, name);
    struct mixer_ctl *a2h = mixer_get_ctl_by_name(adev->mixer, "A2H Switch");
    if (!route || !a2h || !mixer_ctl_get_num_values(route) || !mixer_ctl_get_num_values(a2h))
        return false;
    int route_value = mixer_ctl_get_value(route, 0);
    int a2h_value = mixer_ctl_get_value(a2h, 0);
    if (route_value != 1 || a2h_value != 1) {
        ALOGW("Pdx217Dvs: mixer readback %s=%d A2H Switch=%d", name, route_value, a2h_value);
        return false;
    }
    return true;
}

static int pdx_dvs_gain(void)
{
    int gain = (int)(pdx_dvs.volume * 10000.0f);
    if (pdx_dvs.index == 1)
        gain = gain * 110 / 100;
    else if (pdx_dvs.index == 2)
        gain = gain * 483 / 400;
    else if (pdx_dvs.index == 3)
        gain = gain * 120 / 100;
    return gain > 10000 ? 10000 : gain;
}

/* The motor is an associated endpoint of one routed playback stream. */
static void pdx_dvs_stop(struct audio_device *adev)
{
    char path[96];
    if (pdx_dvs.active >= 0) {
        pdx_dvs_ctl(adev, "A2H Mute Switch", 1);
        if (!pdx_dvs_route_name((audio_usecase_t)pdx_dvs.active, path, sizeof(path)) ||
            !adev->audio_route ||
            audio_route_reset_and_update_path(adev->audio_route, path) != 0) {
            pdx_dvs.faulted = true;
            ALOGW("Pdx217Dvs: endpoint reset failed");
        }
        ALOGI("Pdx217Dvs: endpoint detached io=%d usecase=%d",
              pdx_dvs.bound_io, pdx_dvs.active);
    }
    pdx_dvs.active = -1;
    pdx_dvs.bound_owner = NULL;
    pdx_dvs.bound_io = 0;
    pdx_dvs.bound_device = SND_DEVICE_NONE;
    pdx_dvs.ready = false;
    pdx_dvs.applied_index = pdx_dvs.applied_delay = pdx_dvs.applied_volume = -1;
}

static bool pdx_dvs_matches_control(struct audio_device *adev, const char *name, int value)
{
    struct mixer_ctl *ctl = mixer_get_ctl_by_name(adev->mixer, name);
    if (!ctl || !mixer_ctl_get_num_values(ctl))
        return false;
    for (unsigned int i = 0; i < mixer_ctl_get_num_values(ctl); ++i) {
        if (mixer_ctl_get_value(ctl, i) != value)
            return false;
    }
    return true;
}

static bool pdx_dvs_write_control(struct audio_device *adev, const char *name, int value)
{
    return pdx_dvs_ctl(adev, name, value) && pdx_dvs_matches_control(adev, name, value);
}

static bool pdx_dvs_attach(struct audio_device *adev, struct audio_usecase *uc)
{
    char path[96];
    if (!pdx_dvs_route_name(uc->id, path, sizeof(path)))
        return false;
    /* Register the motor COPP before applying the associated endpoint. */
    if (pdx217_dvs_prepare_backend(adev, uc,
            pdx_dvs_device_class(uc->out_snd_device) == DVS_ROUTE_A2DP) < 0) {
        pdx_dvs_reason = "backend_calibration_unavailable";
        return false;
    }
    /* Select the profile before DAPM starts the device. */
    if (!pdx_dvs_ctl(adev, "A2H Mute Switch", 1) ||
        !pdx_dvs_ctl(adev, "A2H Tuning", pdx_dvs.index)) {
        pdx_dvs_reason = "endpoint_prepare_failed";
        return false;
    }
    pdx_dvs.active = (int)uc->id;
    pdx_dvs.bound_owner = uc->stream.out;
    pdx_dvs.bound_io = uc->stream.out->handle;
    pdx_dvs.bound_device = uc->out_snd_device;
    if (audio_route_apply_and_update_path(adev->audio_route, path) != 0 ||
        !pdx_dvs_route_is_active(adev, uc->id)) {
        pdx_dvs_stop(adev);
        pdx_dvs_reason = "endpoint_route_failed";
        return false;
    }
    ALOGI("Pdx217Dvs: endpoint attached io=%d usecase=%d device=%d",
          pdx_dvs.bound_io, pdx_dvs.active, pdx_dvs.bound_device);
    return true;
}

static void pdx_dvs_refresh(struct audio_device *adev)
{
    struct audio_usecase *uc = pdx_dvs_candidate(adev);
    if (pdx_dvs.active >= 0 &&
        (!uc || !pdx_dvs.enabled || pdx_dvs.index <= 0 ||
         pdx_dvs.active != (int)uc->id ||
         pdx_dvs.bound_owner != uc->stream.out ||
         pdx_dvs.bound_io != uc->stream.out->handle ||
         pdx_dvs.bound_device != uc->out_snd_device ||
         pdx_dvs.volume_route != pdx_dvs_device_class(uc->out_snd_device))) {
        pdx_dvs_stop(adev);
    }
    if (pdx_dvs.faulted || !pdx_dvs.enabled || pdx_dvs.index <= 0 ||
        !uc || pdx_dvs.volume_route != pdx_dvs_device_class(uc->out_snd_device)) {
        pdx_dvs_reason = pdx_dvs.faulted ? "faulted" :
            !pdx_dvs.enabled ? "disabled" : pdx_dvs.index <= 0 ? "intensity_zero" :
            !uc ? pdx_dvs_candidate_reason : "gain_route_mismatch";
        return;
    }

    const int volume = pdx_dvs_gain();
    const int delay = pdx_dvs_delay_for(uc->out_snd_device);
    /* A selected route is not an opened transport. Attach only after device start. */
    if (!pdx_dvs.started[uc->id]) {
        if (pdx_dvs.active >= 0)
            pdx_dvs_stop(adev);
        pdx_dvs_reason = "endpoint_waiting_for_start";
        return;
    }
    const bool audible = !pdx_dvs.suspended[uc->id] && !pdx_dvs.paused && volume > 0;
    if (pdx_dvs.active < 0 && !audible) {
        pdx_dvs_reason = "muted";
        return;
    }
    if (pdx_dvs.active < 0 && !pdx_dvs_attach(adev, uc))
        return;
    bool profile_changed;
    bool delay_changed;
    if (!pdx_dvs_route_is_active(adev, uc->id))
        goto failed;
    if (!audible) {
        if (!pdx_dvs_write_control(adev, "A2H Mute Switch", 1))
            goto failed;
        pdx_dvs.ready = false;
        pdx_dvs_reason = "muted";
        return;
    }

    /* Check the live controls at lifecycle events rather than trusting cached writes. */
    profile_changed = !pdx_dvs.ready ||
        pdx_dvs.applied_index != pdx_dvs.index ||
        !pdx_dvs_matches_control(adev, "A2H Tuning", pdx_dvs.index);
    delay_changed = !pdx_dvs_matches_control(adev, "A2H Delay", delay);
    if (profile_changed || delay_changed) {
        if (!pdx_dvs_write_control(adev, "A2H Mute Switch", 1) ||
            !pdx_dvs_write_control(adev, "A2H Tuning", pdx_dvs.index) ||
            !pdx_dvs_set_delay(adev, delay) ||
            !pdx_dvs_write_control(adev, "A2H Volume Level", volume) ||
            !pdx_dvs_write_control(adev, "A2H Mute Switch", 0))
            goto failed;
        ALOGI("Pdx217Dvs: start/profile io=%d profile=%d gain=%d delay=%d",
              pdx_dvs.bound_io, pdx_dvs.index, volume, delay);
    } else {
        if (!pdx_dvs_matches_control(adev, "A2H Volume Level", volume) &&
            !pdx_dvs_write_control(adev, "A2H Volume Level", volume))
            goto failed;
        if (!pdx_dvs_matches_control(adev, "A2H Mute Switch", 0) &&
            !pdx_dvs_write_control(adev, "A2H Mute Switch", 0))
            goto failed;
    }
    pdx_dvs.ready = true;
    pdx_dvs.applied_index = pdx_dvs.index;
    pdx_dvs.applied_delay = delay;
    pdx_dvs.applied_volume = volume;
    pdx_dvs_reason = "ready";
    return;
failed:
    pdx_dvs_stop(adev);
    pdx_dvs_reason = "endpoint_control_failed";
    ALOGW("Pdx217Dvs: endpoint configuration failed");
}

/* Keep the stream identity through a device change, but not through closure. */
static void pdx_dvs_route_prepare(struct audio_device *adev, struct audio_usecase *uc)
{
    if ((unsigned int)uc->id >= AUDIO_USECASE_MAX)
        return;
    if (uc->type == PCM_PLAYBACK)
        pdx_dvs.routed[uc->id] = false;
    if (pdx_dvs.active == (int)uc->id ||
        uc->id == USECASE_AUDIO_PLAYBACK_WITH_HAPTICS ||
        uc->type == VOICE_CALL || uc->type == PCM_HFP_CALL)
        pdx_dvs_stop(adev);
}

static void pdx_dvs_route_event(struct audio_device *adev, struct audio_usecase *uc, bool on)
{
    if ((unsigned int)uc->id >= AUDIO_USECASE_MAX)
        return;
    if (!on) {
        pdx_dvs_route_prepare(adev, uc);
        return;
    }
    if (uc->type == PCM_PLAYBACK && uc->stream.out && pdx_dvs_supported_id(uc->id)) {
        if (pdx_dvs.owner[uc->id] != uc->stream.out) {
            pdx_dvs.owner[uc->id] = uc->stream.out;
            /* Rebinding an already opened PCM device must not lose its lifecycle state. */
            pdx_dvs.started[uc->id] = !is_offload_usecase(uc->id) &&
                uc->stream.out->started && uc->stream.out->pcm &&
                pcm_is_ready(uc->stream.out->pcm);
            pdx_dvs.suspended[uc->id] = false;
        }
        pdx_dvs.routed[uc->id] = true;
    }
    pdx_dvs_refresh(adev);
}

/* The playback device has completed its native start operation under adev->lock. */
static void pdx_dvs_transport_ready(struct audio_device *adev, struct stream_out *out)
{
    const audio_usecase_t id = out->usecase;
    if (!pdx_dvs_supported_id(id) || pdx_dvs.owner[id] != out ||
        !pdx_dvs.routed[id])
        return;
    if (pdx_dvs.started[id] && !pdx_dvs.suspended[id])
        return;
    pdx_dvs.started[id] = true;
    pdx_dvs.suspended[id] = false;
    ALOGI("Pdx217Dvs: transport ready io=%d usecase=%d", out->handle, id);
    pdx_dvs_refresh(adev);
}

/* Detach the associated device before the PCM/compress transport is stopped. */
static void pdx_dvs_stream_pre_stop(struct audio_device *adev, struct stream_out *out,
                                   bool keep_route)
{
    const audio_usecase_t id = out->usecase;
    if (!pdx_dvs_supported_id(id) || pdx_dvs.owner[id] != out)
        return;
    pdx_dvs.started[id] = false;
    pdx_dvs.suspended[id] = keep_route;
    if (!keep_route) {
        pdx_dvs.routed[id] = false;
        pdx_dvs.owner[id] = NULL;
    }
    if (pdx_dvs.active == (int)id && pdx_dvs.bound_owner == out)
        pdx_dvs_stop(adev);
}

static void pdx_dvs_stream_stopped(struct audio_device *adev, struct stream_out *out)
{
    pdx_dvs_stream_pre_stop(adev, out, false);
    pdx_dvs_refresh(adev);
}

static void pdx_dvs_pause_stream(struct audio_device *adev, struct stream_out *out, bool pause)
{
    const audio_usecase_t id = out->usecase;
    if (!pdx_dvs_supported_id(id) || pdx_dvs.owner[id] != out)
        return;
    pdx_dvs.suspended[id] = pause;
    pdx_dvs_refresh(adev);
}

static void pdx_dvs_set_parameters(struct audio_device *adev, struct str_parms *p)
{
    int n, route, policy_io;
    char v[64], *end;
    bool changed = false;
    if (str_parms_get_int(p, DVS_LOW_LATENCY, &n) >= 0 && (n == 0 || n == 1)) {
        if (property_set(DVS_LOW_LATENCY_PROPERTY, n ? "1" : "0") == 0)
            changed = true;
        else
            ALOGW("Pdx217Dvs: low-latency setting could not be persisted");
    }
    if (str_parms_get_int(p, DVS_ON, &n) >= 0) {
        pdx_dvs.enabled = n == 1;
        changed = true;
    }
    if (str_parms_get_int(p, DVS_INDEX, &n) >= 0) {
        pdx_dvs.index = n >= 0 && n <= 3 ? n : 0;
        changed = true;
    }
    if (str_parms_get_int(p, DVS_PAUSE, &n) >= 0) {
        pdx_dvs.paused = n != 0;
        changed = true;
    }
    if (str_parms_get_int(p, DVS_DELAY, &n) >= 0) {
        if (n >= 0 && n <= 500) {
            char delay[16];
            pdx_dvs.bt_delay = n;
            pdx_dvs.bt_delay_loaded = true;
            snprintf(delay, sizeof(delay), "%d", n);
            if (property_set(DVS_BT_DELAY_PROPERTY, delay) != 0)
                ALOGW("Pdx217Dvs: BT delay could not be persisted");
            changed = true;
        }
    }
    if (str_parms_get_int(p, DVS_SYNC_DELAY, &n) >= 0 && n >= 0 && n <= 500) {
        char delay[16];
        snprintf(delay, sizeof(delay), "%d", n);
        if (property_set(DVS_SYNC_DELAY_PROPERTY, delay) == 0) {
            pdx_dvs.sync_delay = n;
            pdx_dvs.sync_delay_loaded = true;
            changed = true;
        } else {
            ALOGW("Pdx217Dvs: local delay could not be persisted");
        }
    }
    if (str_parms_get_int(p, DVS_POLICY_IO, &policy_io) >= 0) {
        // Only accept the native policy's complete output, route and gain tuple.
        bool has_route = str_parms_get_int(p, DVS_GAIN_ROUTE, &route) >= 0;
        bool has_gain = str_parms_get_str(p, DVS_VOLUME, v, sizeof(v)) >= 0;
        float f = has_gain ? strtof(v, &end) : 0.0f;
        bool valid = policy_io > 0 && has_route && has_gain &&
                     route >= DVS_ROUTE_SPEAKER && route <= DVS_ROUTE_A2DP &&
                     end != v && *end == '\0' && isfinite(f) && f >= 0.0f && f <= 1.0f;
        pdx_dvs.policy_io = valid ? policy_io : 0;
        pdx_dvs.volume_route = valid ? route : DVS_ROUTE_NONE;
        pdx_dvs.volume = valid ? f : 0.0f;
        changed = true;
    }
    if (changed)
        pdx_dvs_refresh(adev);
}

static void pdx_dvs_get_parameters(struct audio_device *adev,
                                   struct str_parms *q, struct str_parms *r)
{
    if (str_parms_has_key(q, DVS_LOW_LATENCY))
        str_parms_add_int(r, DVS_LOW_LATENCY,
                         property_get_bool(DVS_LOW_LATENCY_PROPERTY, DVS_LOW_LATENCY_DEFAULT));
    if (str_parms_has_key(q, DVS_ON))
        str_parms_add_int(r, DVS_ON, pdx_dvs.enabled);
    if (str_parms_has_key(q, DVS_PATH)) {
        struct audio_usecase *uc = pdx_dvs_candidate(adev);
        str_parms_add_int(r, DVS_PATH, uc && pdx_dvs.started[uc->id]);
    }
    if (str_parms_has_key(q, DVS_INDEX))
        str_parms_add_int(r, DVS_INDEX, pdx_dvs.index);
    if (str_parms_has_key(q, DVS_PAUSE))
        str_parms_add_int(r, DVS_PAUSE, pdx_dvs.paused);
    if (str_parms_has_key(q, DVS_DELAY)) {
        pdx_dvs_load_delay();
        str_parms_add_int(r, DVS_DELAY, pdx_dvs.bt_delay);
    }
    if (str_parms_has_key(q, DVS_SYNC_DELAY)) {
        pdx_dvs_load_delay();
        str_parms_add_int(r, DVS_SYNC_DELAY, pdx_dvs.sync_delay);
    }
    if (str_parms_has_key(q, DVS_POLICY_IO))
        str_parms_add_int(r, DVS_POLICY_IO, pdx_dvs.policy_io);
    if (str_parms_has_key(q, DVS_GAIN_ROUTE))
        str_parms_add_int(r, DVS_GAIN_ROUTE, pdx_dvs.volume_route);
    if (str_parms_has_key(q, "pdx217.dvs.gain_level"))
        str_parms_add_int(r, "pdx217.dvs.gain_level", pdx_dvs_gain());
    if (str_parms_has_key(q, "stream_media_vibration_num"))
        str_parms_add_int(r, "stream_media_vibration_num", 12);
    if (str_parms_has_key(q, "pdx217.dvs.active"))
        str_parms_add_int(r, "pdx217.dvs.active", pdx_dvs.ready);
    if (str_parms_has_key(q, "pdx217.dvs.reason"))
        str_parms_add_str(r, "pdx217.dvs.reason", pdx_dvs_reason);
    if (str_parms_has_key(q, "pdx217.dvs.usecase") ||
        str_parms_has_key(q, "pdx217.dvs.snd_device")) {
        pdx_dvs_candidate(adev);
        if (str_parms_has_key(q, "pdx217.dvs.usecase"))
            str_parms_add_int(r, "pdx217.dvs.usecase", pdx_dvs_candidate_id);
        if (str_parms_has_key(q, "pdx217.dvs.snd_device"))
            str_parms_add_int(r, "pdx217.dvs.snd_device", pdx_dvs_candidate_device);
    }
    if (str_parms_has_key(q, "pdx217.dvs.faulted"))
        str_parms_add_int(r, "pdx217.dvs.faulted", pdx_dvs.faulted);
}

static void pdx_dvs_deinit(struct audio_device *adev)
{
    pdx_dvs_stop(adev);
    memset(&pdx_dvs, 0, sizeof(pdx_dvs));
    pdx_dvs.active = -1;
    pdx_dvs_reason = "uninitialized";
}
#endif
