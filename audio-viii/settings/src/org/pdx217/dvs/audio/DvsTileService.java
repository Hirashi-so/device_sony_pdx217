// SPDX-License-Identifier: Apache-2.0
package org.pdx217.dvs.audio;

import android.database.ContentObserver;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;
import android.util.Log;

public final class DvsTileService extends TileService {
    private boolean observing;
    private final ContentObserver observer = new ContentObserver(new Handler(Looper.getMainLooper())) {
        @Override public void onChange(boolean selfChange) { refresh(); }
    };


    private void refresh() {
        Tile tile = getQsTile();
        if (tile == null) return;
        int level = VolumeBridge.effectiveLevel(this);
        tile.setState(level > 0 ? Tile.STATE_ACTIVE : Tile.STATE_INACTIVE);
        tile.setSubtitle(level == 0 ? getString(org.pdx217.audio.settings.R.string.pdx_dvs_off)
                : getString(org.pdx217.audio.settings.R.string.pdx_dvs_tile_level, level));
        tile.updateTile();
    }

    @Override public void onStartListening() {
        super.onStartListening();
        if (!observing) {
            getContentResolver().registerContentObserver(
                    Settings.System.getUriFor(VolumeBridge.ENABLE), false, observer);
            getContentResolver().registerContentObserver(
                    Settings.System.getUriFor(VolumeBridge.LEVEL), false, observer);
            observing = true;
        }
        refresh();
    }

    @Override public void onStopListening() {
        if (observing) {
            getContentResolver().unregisterContentObserver(observer);
            observing = false;
        }
        super.onStopListening();
    }

    @Override public void onClick() {
        super.onClick();
        if (isLocked()) {
            unlockAndRun(this::toggle);
        } else {
            toggle();
        }
    }

    private void toggle() {
        try {
            if (!VolumeBridge.setIntensity(this, (VolumeBridge.effectiveLevel(this) + 1) % 4)) {
                Log.w("Pdx217DvsTile", "DVS setting rejected");
            }
        } catch (RuntimeException e) {
            Log.w("Pdx217DvsTile", "DVS setting unavailable", e);
        }
        refresh();
    }

    @Override public void onDestroy() {
        if (observing) getContentResolver().unregisterContentObserver(observer);
        super.onDestroy();
    }
}
