// SPDX-License-Identifier: Apache-2.0
#ifndef PDX217_DVS_PLATFORM_H
#define PDX217_DVS_PLATFORM_H

/* Register the associated motor endpoint using the PRO-I ACDB calibration. */
int pdx217_dvs_prepare_backend(struct audio_device *adev,
                              const struct audio_usecase *uc, bool a2dp)
{
    struct platform_data *data = adev->platform;
    struct mixer_ctl *ctl;
    int backend = -1;
    int pcm_id;
    char name[64];

    if (!data || !uc || uc->type != PCM_PLAYBACK || !uc->stream.out ||
        !be_dai_name_table ||
        (!data->acdb_send_audio_cal_v4 && !data->acdb_send_audio_cal_v3))
        return -ENODEV;

    for (int i = 0; i < max_be_dai_names; ++i) {
        if (!strcmp(be_dai_name_table[i].be_name, "PRI_MI2S_RX")) {
            backend = be_dai_name_table[i].be_id;
            break;
        }
    }
    if (backend < 0)
        return -ENODEV;

    pcm_id = platform_get_pcm_device_id(uc->id, PCM_PLAYBACK);
    if (pcm_id < 0)
        return -EINVAL;
    snprintf(name, sizeof(name), "Audio Stream %d App Type Cfg", pcm_id);
    ctl = mixer_get_ctl_by_name(adev->mixer, name);
    if (!ctl || mixer_ctl_get_num_values(ctl) < 4)
        return -ENODEV;

    /* These IDs and the default playback app type are from the PRO-I platform. */
    const int acdb = a2dp ? 901 : 900;
    const int app_type = platform_get_default_app_type_v2(adev->platform,
                                                          PCM_PLAYBACK);
    const int rate = 48000;
    size_t cfg[] = { app_type, acdb, rate, backend };

    /* Use the second calibration buffer as in Qualcomm's split-device path. */
    if (data->acdb_send_audio_cal_v4)
        data->acdb_send_audio_cal_v4(acdb, ACDB_DEV_TYPE_OUT, app_type, rate, 1, rate);
    else
        data->acdb_send_audio_cal_v3(acdb, ACDB_DEV_TYPE_OUT, app_type, rate, 1);
    int rc = mixer_ctl_set_array(ctl, cfg, ARRAY_SIZE(cfg));
    if (rc < 0)
        return rc;
    /* The kernel returns the most recently configured backend for this FE. */
    for (unsigned int i = 0; i < ARRAY_SIZE(cfg); ++i) {
        int current = mixer_ctl_get_value(ctl, i);
        if (current != (int)cfg[i]) {
            ALOGW("Pdx217Dvs: app type readback mismatch pcm=%d field=%u value=%d expected=%d",
                  pcm_id, i, current, (int)cfg[i]);
            return -EIO;
        }
    }
    ALOGI("Pdx217Dvs: backend PRI_MI2S_RX id=%d pcm=%d acdb=%d app=%d rate=%d",
          backend, pcm_id, acdb, app_type, rate);
    return 0;
}

#endif
