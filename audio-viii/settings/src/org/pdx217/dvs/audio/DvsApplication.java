// SPDX-License-Identifier: Apache-2.0
package org.pdx217.dvs.audio;

import android.app.Application;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.database.ContentObserver;
import android.media.AudioAttributes;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.media.AudioPlaybackConfiguration;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.util.Log;
import java.util.List;

public final class DvsApplication extends Application {
    private static final AudioAttributes MEDIA = new AudioAttributes.Builder()
            .setUsage(AudioAttributes.USAGE_MEDIA).build();
    private AudioManager audio;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Runnable retry = this::sync;
    private int lastLevel = -1;
    private boolean lastEnabled;
    private String lastReport = "";

    @Override public void onCreate() {
        super.onCreate();
        audio = getSystemService(AudioManager.class);
        lastEnabled = Settings.System.getInt(getContentResolver(), VolumeBridge.ENABLE, 0) == 1;
        ContentObserver observer = new ContentObserver(handler) {
            @Override public void onChange(boolean selfChange) { refresh(); }
        };
        getContentResolver().registerContentObserver(
                Settings.System.getUriFor(VolumeBridge.ENABLE), false, observer);
        getContentResolver().registerContentObserver(
                Settings.System.getUriFor(VolumeBridge.LEVEL), false, observer);
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context context, Intent intent) { refresh(); }
        }, new IntentFilter("android.media.VOLUME_CHANGED_ACTION"), Context.RECEIVER_EXPORTED);
        audio.registerAudioPlaybackCallback(new AudioManager.AudioPlaybackCallback() {
            @Override public void onPlaybackConfigChanged(List<AudioPlaybackConfiguration> configs) {
                refresh();
            }
        }, handler);
        try {
            audio.addOnDevicesForAttributesChangedListener(MEDIA, getMainExecutor(),
                    (attributes, devices) -> refresh());
        } catch (RuntimeException e) {
            Log.w("Pdx217Dvs", "Using device connection callbacks", e);
            audio.registerAudioDeviceCallback(new AudioDeviceCallback() {
                @Override public void onAudioDevicesAdded(AudioDeviceInfo[] devices) { refresh(); }
                @Override public void onAudioDevicesRemoved(AudioDeviceInfo[] devices) { refresh(); }
            }, handler);
        }
        try {
            audio.setAudioServerStateCallback(getMainExecutor(), new AudioManager.AudioServerStateCallback() {
                @Override public void onAudioServerUp() { refresh(); }
            });
        } catch (RuntimeException e) {
            Log.w("Pdx217Dvs", "Audio server callback unavailable", e);
        }
        refresh();
    }

    private void refresh() {
        sync();
        handler.removeCallbacks(retry);
        // Retry after asynchronous audio service and settings notifications.
        handler.postDelayed(retry, 200);
    }

    private void sync() {
        boolean enabled = Settings.System.getInt(getContentResolver(), VolumeBridge.ENABLE, 0) == 1;
        int level = VolumeBridge.level(this);
        if (enabled && !lastEnabled && level == 0) {
            // Explicitly enabling DVS restores the lowest active stock profile.
            try {
                if (Settings.System.putInt(getContentResolver(), VolumeBridge.LEVEL, 1)) {
                    level = 1;
                }
            } catch (RuntimeException e) {
                Log.w("Pdx217Dvs", "Could not restore initial intensity", e);
            }
        }
        lastEnabled = enabled;
        // AudioPolicyManager owns the applied volume and active hardware output.
        String parameters = "somc.media_vibration=" + (enabled ? 1 : 0)
                + ";somc.media_vibration_vol_idx=" + level;
        try {
            audio.setParameters(parameters);
            String report = "enabled=" + enabled + " level=" + level;
            try {
                report += " HAL=" + audio.getParameters("pdx217.dvs.active;pdx217.dvs.policy_io;pdx217.dvs.gain_route;"
                        + "pdx217.dvs.gain_level;pdx217.dvs.faulted;pdx217.dvs.reason;"
                        + "pdx217.dvs.usecase;pdx217.dvs.snd_device;somc.media_vibration_paused");
            } catch (RuntimeException e) {
                report += " HAL=query_failed";
            }
            if (!report.equals(lastReport)) {
                Log.i("Pdx217Dvs", report);
                lastReport = report;
            }
            int effectiveLevel = enabled ? level : 0;
            if (effectiveLevel != lastLevel) {
                lastLevel = effectiveLevel;
                Intent changed = new Intent(VolumeBridge.ACTION)
                        .setPackage("com.sonymobile.mediavibration")
                        .putExtra("android.media.EXTRA_VOLUME_STREAM_TYPE", 12)
                        .putExtra("android.media.EXTRA_VOLUME_STREAM_VALUE", effectiveLevel);
                sendBroadcast(changed);
            }
        } catch (RuntimeException e) {
            Log.w("Pdx217Dvs", "Could not synchronize settings", e);
        }
    }
}
