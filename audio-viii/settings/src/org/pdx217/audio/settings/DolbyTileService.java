// SPDX-License-Identifier: Apache-2.0
package org.pdx217.audio.settings;

import android.database.ContentObserver;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;
import android.util.Log;

public final class DolbyTileService extends TileService {
    private static final String TAG = "Pdx217DolbyTile";
    private static final String KEY = "dolby_dap_state";
    private final Handler main = new Handler(Looper.getMainLooper());
    private boolean listening;
    private boolean registered;
    private final Runnable refreshTask = this::refresh;
    private final ContentObserver observer = new ContentObserver(main) {
        @Override public void onChange(boolean selfChange) {
            refresh();
        }
    };

    private int readState() {
        // Use the same setting and default as the stock DaxService observer.
        int state = Settings.Global.getInt(getContentResolver(), KEY, 1);
        if (state != 0 && state != 1) {
            throw new IllegalStateException("Invalid Dolby state: " + state);
        }
        return state;
    }

    private void refresh() {
        main.removeCallbacks(refreshTask);
        if (!listening) return;
        try {
            int state = readState();
            Tile tile = getQsTile();
            if (tile != null) {
                tile.setState(state == 1 ? Tile.STATE_ACTIVE : Tile.STATE_INACTIVE);
                tile.updateTile();
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "Cannot read Dolby setting; retrying", e);
            main.postDelayed(refreshTask, 1000);
        }
    }

    @Override public void onStartListening() {
        super.onStartListening();
        listening = true;
        if (!registered) {
            getContentResolver().registerContentObserver(
                    Settings.Global.getUriFor(KEY), false, observer);
            registered = true;
        }
        refresh();
    }

    private void stopListening() {
        listening = false;
        main.removeCallbacks(refreshTask);
        if (registered) {
            getContentResolver().unregisterContentObserver(observer);
            registered = false;
        }
    }

    @Override public void onStopListening() {
        stopListening();
        super.onStopListening();
    }

    @Override public void onClick() {
        super.onClick();
        if (isLocked()) unlockAndRun(this::toggle);
        else toggle();
    }

    private void toggle() {
        try {
            int next = 1 - readState();
            // DaxService owns the effect and applies this setting asynchronously.
            if (!Settings.Global.putInt(getContentResolver(), KEY, next)) {
                Log.w(TAG, "Dolby setting write rejected");
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "Cannot change Dolby setting", e);
        }
        refresh();
    }

    @Override public void onDestroy() {
        stopListening();
        super.onDestroy();
    }
}
