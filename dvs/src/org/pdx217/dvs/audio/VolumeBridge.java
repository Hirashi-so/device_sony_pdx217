// SPDX-License-Identifier: Apache-2.0
package org.pdx217.dvs.audio;

import android.app.ActivityThread;
import android.app.Application;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.media.AudioManager;
import android.provider.Settings;
import android.util.Log;

public final class VolumeBridge {
    public static final String ENABLE = "somc.media_vibration";
    public static final String LEVEL = "pdx217_dvs_level";
    public static final String ACTION = "org.pdx217.dvs.VOLUME_CHANGED";
    private static final int STREAM = 12;
    private static volatile int sDonorStreamLevel = -1;
    private VolumeBridge() {}

    public static int level(Context c) {
        return Math.max(0, Math.min(3, Settings.System.getInt(c.getContentResolver(), LEVEL, 1)));
    }

    public static int effectiveLevel(Context c) {
        return Settings.System.getInt(c.getContentResolver(), ENABLE, 0) == 1
                ? level(c) : 0;
    }

    public static boolean setIntensity(Context c, int value) {
        if (value < 0 || value > 3) return false;
        android.content.ContentResolver cr = c.getContentResolver();
        if (value == 0) return Settings.System.putInt(cr, ENABLE, 0);
        int previous = level(c);
        if (!Settings.System.putInt(cr, LEVEL, value)) return false;
        if (Settings.System.putInt(cr, ENABLE, 1)) return true;
        Settings.System.putInt(cr, LEVEL, previous);
        return false;
    }

    public static int getStreamVolume(AudioManager a, int stream) {
        if (stream != STREAM) return a.getStreamVolume(stream);
        Application c = ActivityThread.currentApplication();
        if (sDonorStreamLevel >= 0) return sDonorStreamLevel;
        return c != null ? level(c) : 0;
    }

    public static int getStreamMaxVolume(AudioManager a, int stream) {
        return stream == STREAM ? 3 : a.getStreamMaxVolume(stream);
    }

    public static void setStreamVolume(AudioManager a, int stream, int value, int flags) {
        if (stream != STREAM) {
            a.setStreamVolume(stream, value, flags);
            return;
        }
        Application c = ActivityThread.currentApplication();
        if (c == null) return;
        try {
            // The audio hub owns the selected intensity; donor requests are not UI edits.
            if ((flags & AudioManager.FLAG_SHOW_UI) == 0) {
                sDonorStreamLevel = Math.max(0, Math.min(3, value));
            }
            if ((flags & AudioManager.FLAG_SHOW_UI) != 0) {
                Intent intent = new Intent().setComponent(new ComponentName(
                        "org.pdx217.audio.settings",
                        "org.pdx217.audio.settings.DvsSettingsActivity"))
                        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                c.startActivity(intent);
            }
        } catch (RuntimeException e) {
            Log.w("Pdx217Dvs", "Compatibility volume request failed", e);
        }
    }

    public static int query(AudioManager a, String key) {
        try {
            String result = a.getParameters(key);
            if (result != null && result.startsWith(key + "="))
                return Integer.parseInt(result.substring(key.length() + 1));
        } catch (RuntimeException ignored) {}
        return 0;
    }
}
