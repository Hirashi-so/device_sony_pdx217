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
import android.media.AudioSystem;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.util.Log;
import java.util.ArrayList;
import java.util.List;

public final class DvsApplication extends Application {
    private static final int MUSIC = AudioManager.STREAM_MUSIC;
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
        // Policy can publish volume or route notifications before the new index is committed.
        handler.postDelayed(retry, 200);
    }

    private static int routeClass(int type) {
        switch (type) {
            case AudioDeviceInfo.TYPE_BUILTIN_SPEAKER:
            case AudioDeviceInfo.TYPE_BUILTIN_SPEAKER_SAFE:
                return 1;
            case AudioDeviceInfo.TYPE_WIRED_HEADSET:
            case AudioDeviceInfo.TYPE_WIRED_HEADPHONES:
            case AudioDeviceInfo.TYPE_LINE_ANALOG:
                return 2;
            case AudioDeviceInfo.TYPE_BLUETOOTH_A2DP:
                return 3;
            default:
                return 0;
        }
    }

    private static boolean mediaUsage(AudioPlaybackConfiguration config) {
        int usage = config.getAudioAttributes().getUsage();
        return usage == AudioAttributes.USAGE_MEDIA || usage == AudioAttributes.USAGE_GAME
                || usage == AudioAttributes.USAGE_UNKNOWN;
    }

    private List<AudioDeviceInfo> mediaDevices() {
        List<AudioDeviceInfo> routed = new ArrayList<>();
        boolean unresolved = false;
        try {
            for (AudioPlaybackConfiguration config : audio.getActivePlaybackConfigurations()) {
                if (!config.isActive() || !mediaUsage(config)) continue;
                List<AudioDeviceInfo> devices = config.getAudioDeviceInfos();
                if (devices == null || devices.isEmpty()) {
                    unresolved = true;
                } else {
                    routed.addAll(devices);
                }
            }
        } catch (RuntimeException e) {
            Log.w("Pdx217Dvs", "Playback device query unavailable", e);
            routed.clear();
            unresolved = false;
        }
        // Never guess the device when active playback has conflicting destinations.
        if (!routed.isEmpty()) {
            return unresolved ? new ArrayList<>() : routed;
        }
        return audio.getAudioDevicesForAttributes(MEDIA);
    }

    private float deviceGain(AudioDeviceInfo device, int current, int max) {
        int nativeDevice = device.getInternalType();
        int index;
        try {
            index = AudioSystem.getStreamVolumeIndex(MUSIC, nativeDevice);
        } catch (RuntimeException e) {
            index = -1;
        }
        if (index < 0 || index > max) index = current;
        if (index <= 0 || index > max) return 0f;
        // Use the IV curve conversion even when the remote volume behavior is unavailable.
        float db = AudioSystem.getStreamVolumeDB(MUSIC, index, nativeDevice);
        return DvsGain.fromDecibels(db);
    }

    private void sync() {
        int route = 0;
        float gain = 0f;
        String reason = "disabled";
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
        try {
            if (enabled) {
                reason = "intensity_zero";
                if (level > 0) {
                    reason = "muted";
                    int current = audio.getStreamVolume(MUSIC);
                    int max = audio.getStreamMaxVolume(MUSIC);
                    if (!audio.isStreamMute(MUSIC) && current > 0 && current <= max) {
                        reason = "no_music";
                        boolean playing = audio.isMusicActive();
                        if (!playing) {
                            try {
                                for (AudioPlaybackConfiguration config : audio.getActivePlaybackConfigurations()) {
                                    if (config.isActive() && mediaUsage(config)) {
                                        playing = true;
                                        break;
                                    }
                                }
                            } catch (RuntimeException e) {
                                Log.w("Pdx217Dvs", "Playback activity query unavailable", e);
                            }
                        }
                        if (playing) {
                            List<AudioDeviceInfo> devices = mediaDevices();
                            reason = "no_route";
                            float candidateGain = 1f;
                            int candidateRoute = 0;
                            boolean valid = devices != null && !devices.isEmpty();
                            if (valid) {
                                for (AudioDeviceInfo device : devices) {
                                    int deviceRoute = device == null ? 0 : routeClass(device.getType());
                                    if (deviceRoute == 0 || (candidateRoute != 0 && deviceRoute != candidateRoute)) {
                                        reason = "unsupported_or_mixed_route";
                                        valid = false;
                                        break;
                                    }
                                    candidateRoute = deviceRoute;
                                    candidateGain = Math.min(candidateGain, deviceGain(device, current, max));
                                }
                            }
                            if (valid && candidateRoute != 0) {
                                reason = "invalid_or_zero_gain";
                                if (candidateGain > 0f && Float.isFinite(candidateGain)) {
                                    route = candidateRoute;
                                    gain = candidateGain;
                                    reason = "ready";
                                }
                            }
                        }
                    }
                }
            }
        } catch (RuntimeException e) {
            route = 0;
            gain = 0f;
            reason = "route_query_failed";
            Log.w("Pdx217Dvs", "Media gain unavailable", e);
        }
        String parameters = "somc.media_vibration=" + (enabled ? 1 : 0)
                + ";somc.media_vibration_vol_idx=" + level
                + ";pdx217.dvs.gain_route=" + route
                + ";somc.media_vibration_audio_volume=" + gain;
        try {
            audio.setParameters(parameters);
            String report = "enabled=" + enabled + " level=" + level
                    + " route=" + route + " gain=" + gain + " reason=" + reason;
            try {
                report += " HAL=" + audio.getParameters("pdx217.dvs.active;pdx217.dvs.gain_route;"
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
