// SPDX-License-Identifier: Apache-2.0
#ifndef PDX217_DVS_H
#define PDX217_DVS_H

/* The caller holds adev->lock for all state and routing changes. */
static struct {
    bool enabled;
    bool paused;
    bool faulted;
    bool routed[AUDIO_USECASE_MAX];
    bool suspended[AUDIO_USECASE_MAX];
    int index;
    int bt_delay;
    bool bt_delay_loaded;
    int sync_delay;
    bool sync_delay_loaded;
    int volume_route;
    float volume;
    int active;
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
#define DVS_SYNC_DELAY "pdx217.dvs.sync_delay"
#define DVS_SYNC_DELAY_PROPERTY "persist.vendor.pdx217.dvs.sync_delay"
#define DVS_BT_DELAY_PROPERTY "persist.vendor.pdx217.dvs.bt_delay"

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
        if (uc->type != PCM_PLAYBACK || !pdx_dvs_supported_id(uc->id))
            continue;
        if (!candidate) {
            pdx_dvs_candidate_id = (int)uc->id;
            pdx_dvs_candidate_device = (int)uc->out_snd_device;
        }
        if (!pdx_dvs.routed[uc->id]) {
            if (!candidate) pdx_dvs_candidate_reason = "route_not_applied";
            continue;
        }
        if (pdx_dvs.suspended[uc->id] || !uc->stream.out || !uc->stream.out->started) {
            if (!candidate) pdx_dvs_candidate_reason = "stream_not_started";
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

static void pdx_dvs_stop(struct audio_device *adev)
{
    char path[96];
    if (pdx_dvs.active >= 0) {
        pdx_dvs_ctl(adev, "A2H Mute Switch", 1);
        if (pdx_dvs_route_name((audio_usecase_t)pdx_dvs.active, path, sizeof(path)) &&
            audio_route_reset_and_update_path(adev->audio_route, path) != 0) {
            pdx_dvs.faulted = true;
            ALOGW("Pdx217Dvs: route reset failed; DVS disabled until HAL restart");
        }
        ALOGI("Pdx217Dvs: route stopped");
    }
    pdx_dvs.active = -1;
    pdx_dvs.applied_index = pdx_dvs.applied_delay = pdx_dvs.applied_volume = -1;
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

static void pdx_dvs_refresh(struct audio_device *adev)
{
    struct audio_usecase *uc = pdx_dvs_candidate(adev);
    int volume = pdx_dvs_gain();
    int requested = uc && pdx_dvs.enabled && !pdx_dvs.paused &&
                    pdx_dvs.index > 0 && volume > 0 &&
                    pdx_dvs.volume_route == pdx_dvs_device_class(uc->out_snd_device)
                    ? (int)uc->id : -1;
    if (requested != pdx_dvs.active)
        pdx_dvs_stop(adev);
    if (requested < 0 || pdx_dvs.faulted) {
        pdx_dvs_reason = pdx_dvs.faulted ? "faulted" :
                         !pdx_dvs.enabled ? "disabled" :
                         pdx_dvs.paused ? "paused" :
                         pdx_dvs.index <= 0 ? "intensity_zero" :
                         volume <= 0 ? "gain_zero" :
                         !uc ? pdx_dvs_candidate_reason : "gain_route_mismatch";
        return;
    }
    pdx_dvs_reason = "ready";
    int delay = pdx_dvs_delay_for(uc->out_snd_device);
    if (pdx_dvs.active >= 0 && pdx_dvs.applied_index == pdx_dvs.index &&
        pdx_dvs.applied_delay == delay) {
        if (pdx_dvs.applied_volume == volume)
            return;
        if (pdx_dvs_ctl(adev, "A2H Volume Level", volume)) {
            pdx_dvs.applied_volume = volume;
            ALOGI("Pdx217Dvs: gain=%d routeClass=%d", volume, pdx_dvs.volume_route);
            return;
        }
        pdx_dvs_stop(adev);
        pdx_dvs_reason = "gain_control_failed";
        return;
    }
    if (pdx_dvs.active >= 0)
        pdx_dvs_stop(adev);
    if (pdx_dvs.faulted) {
        pdx_dvs_reason = "faulted";
        return;
    }

    char path[96];
    if (!pdx_dvs_route_name(uc->id, path, sizeof(path)))
        return;

    /* Use the original HAL controls and profiles; never write DSP/boost registers. */
    if (!pdx_dvs_ctl(adev, "A2H Mute Switch", 1) ||
        !pdx_dvs_ctl(adev, "A2H Tuning", pdx_dvs.index) ||
        !pdx_dvs_ctl(adev, "A2H Delay", delay) ||
        !pdx_dvs_ctl(adev, "A2H Volume Level", volume))
        goto failed;
    if (audio_route_apply_and_update_path(adev->audio_route, path) != 0)
        goto failed;
    if (!pdx_dvs_route_is_active(adev, uc->id))
        goto failed;
    pdx_dvs.active = requested;
    /* The codec may reload coefficients when the route powers on. */
    if (!pdx_dvs_ctl(adev, "A2H Delay", delay) ||
        !pdx_dvs_ctl(adev, "A2H Volume Level", volume) ||
        !pdx_dvs_ctl(adev, "A2H Mute Switch", 0))
        goto failed;
    pdx_dvs.applied_index = pdx_dvs.index;
    pdx_dvs.applied_delay = delay;
    pdx_dvs.applied_volume = volume;
    ALOGI("Pdx217Dvs: route=%s profile=%d gain=%d routeClass=%d delay=%d",
          path, pdx_dvs.index, volume, pdx_dvs.volume_route, delay);
    return;
failed:
    pdx_dvs_reason = "mixer_route_failed";
    pdx_dvs_ctl(adev, "A2H Mute Switch", 1);
    if (audio_route_reset_and_update_path(adev->audio_route, path) != 0)
        pdx_dvs.faulted = true;
    pdx_dvs.active = -1;
    pdx_dvs.applied_index = pdx_dvs.applied_delay = pdx_dvs.applied_volume = -1;
    ALOGW("Pdx217Dvs: unavailable, route rolled back");
}

static void pdx_dvs_route_event(struct audio_device *adev, struct audio_usecase *uc, bool on)
{
    if ((unsigned int)uc->id < AUDIO_USECASE_MAX) {
        pdx_dvs.routed[uc->id] = on;
        if (!on && pdx_dvs.active == (int)uc->id)
            pdx_dvs_stop(adev);
    }
    pdx_dvs_refresh(adev);
}

static void pdx_dvs_pause_stream(struct audio_device *adev, audio_usecase_t id, bool pause)
{
    if (!pdx_dvs_supported_id(id))
        return;
    pdx_dvs.suspended[id] = pause;
    pdx_dvs_refresh(adev);
}

static void pdx_dvs_set_parameters(struct audio_device *adev, struct str_parms *p)
{
    int n, route;
    char v[64], *end;
    bool changed = false;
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
    bool has_route = str_parms_get_int(p, DVS_GAIN_ROUTE, &route) >= 0;
    bool has_gain = str_parms_get_str(p, DVS_VOLUME, v, sizeof(v)) >= 0;
    if (has_route || has_gain) {
        /* Refuse gain updates without their matching route. */
        float f = has_gain ? strtof(v, &end) : 0.0f;
        bool valid = has_route && has_gain && route >= DVS_ROUTE_SPEAKER &&
                     route <= DVS_ROUTE_A2DP && end != v && *end == '\0' &&
                     isfinite(f) && f >= 0.0f && f <= 1.0f;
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
    if (str_parms_has_key(q, DVS_ON))
        str_parms_add_int(r, DVS_ON, pdx_dvs.enabled);
    if (str_parms_has_key(q, DVS_PATH))
        str_parms_add_int(r, DVS_PATH, pdx_dvs_candidate(adev) != NULL);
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
    if (str_parms_has_key(q, DVS_GAIN_ROUTE))
        str_parms_add_int(r, DVS_GAIN_ROUTE, pdx_dvs.volume_route);
    if (str_parms_has_key(q, "pdx217.dvs.gain_level"))
        str_parms_add_int(r, "pdx217.dvs.gain_level", pdx_dvs_gain());
    if (str_parms_has_key(q, "stream_media_vibration_num"))
        str_parms_add_int(r, "stream_media_vibration_num", 12);
    if (str_parms_has_key(q, "pdx217.dvs.active"))
        str_parms_add_int(r, "pdx217.dvs.active", pdx_dvs.active >= 0);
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
