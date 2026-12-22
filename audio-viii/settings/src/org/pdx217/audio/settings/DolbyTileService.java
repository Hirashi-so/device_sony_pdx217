// SPDX-License-Identifier: Apache-2.0
package org.pdx217.audio.settings;

import android.media.audiofx.AudioEffect;
import android.os.Handler;
import android.os.Looper;
import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;
import android.util.Log;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.UUID;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public final class DolbyTileService extends TileService {
    private static final String TAG = "Pdx217DolbyTile";
    private static final UUID DAP = UUID.fromString("9d4921da-8225-4f29-aefa-39537a04bcaa");
    private static final int DS_ON = 0;
    private static final int BOOL_COMMAND = 5;
    private final ExecutorService jobs = Executors.newSingleThreadExecutor();
    private final Handler main = new Handler(Looper.getMainLooper());
    private boolean listening;
    private boolean busy;
    private int generation;

    private static final class DapEffect extends AudioEffect {
        DapEffect(int priority) {
            super(AudioEffect.EFFECT_TYPE_NULL, DAP, priority, 0);
        }
        int readState(byte[] data) { return getParameter(BOOL_COMMAND, data); }
        int writeState(byte[] data) { return setParameter(BOOL_COMMAND, data); }
    }

    private static byte[] payload(boolean enabled) {
        // DAX3 encodes the boolean parameter as an ID, count, and value.
        return ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN)
                .putInt(DS_ON).putInt(1).putInt(enabled ? 1 : 0).array();
    }

    private static boolean read(DapEffect effect) {
        byte[] data = new byte[12];
        int size = effect.readState(data);
        if (size < 4) throw new IllegalStateException("DAP read: " + size);
        int value = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN).getInt();
        if (value != 0 && value != 1) throw new IllegalStateException("DAP state: " + value);
        return value != 0;
    }

    private static int state(boolean toggle) {
        DapEffect effect = null;
        try {
            AudioEffect.Descriptor[] descriptors = AudioEffect.queryEffects();
            boolean registered = false;
            if (descriptors != null) {
                for (AudioEffect.Descriptor descriptor : descriptors) {
                    if (DAP.equals(descriptor.uuid)) registered = true;
                }
            }
            if (!registered) return Tile.STATE_UNAVAILABLE;
            // Use the global DAP session, not a second playback effect.
            effect = new DapEffect(toggle ? 0 : -1000);
            boolean enabled = read(effect) && effect.getEnabled();
            if (toggle) {
                if (!effect.hasControl()) throw new IllegalStateException("DAP control unavailable");
                boolean next = !enabled;
                int result = effect.writeState(payload(next));
                if (result != AudioEffect.SUCCESS) throw new IllegalStateException("DAP parameter: " + result);
                result = effect.setEnabled(next);
                if (result != AudioEffect.SUCCESS) throw new IllegalStateException("DAP enable: " + result);
                enabled = read(effect);
                if (enabled != next || effect.getEnabled() != next) {
                    throw new IllegalStateException("DAP state did not change");
                }
            }
            return enabled && effect.getEnabled() ? Tile.STATE_ACTIVE : Tile.STATE_INACTIVE;
        } catch (RuntimeException e) {
            Log.w(TAG, "Cannot read or change the real DAP session", e);
            return Tile.STATE_UNAVAILABLE;
        } finally {
            if (effect != null) {
                try { effect.release(); } catch (RuntimeException e) {
                    Log.w(TAG, "Cannot release the DAP client", e);
                }
            }
        }
    }

    @Override public void onStartListening() {
        super.onStartListening();
        listening = true;
        generation++;
        update(false);
    }

    @Override public void onStopListening() {
        listening = false;
        generation++;
        super.onStopListening();
    }

    @Override public void onClick() {
        super.onClick();
        if (!isLocked()) update(true);
        else unlockAndRun(() -> update(true));
    }

    private void update(boolean toggle) {
        if (!listening || busy || jobs.isShutdown()) return;
        busy = true;
        final int ticket = generation;
        jobs.execute(() -> {
            int value = state(toggle);
            main.post(() -> {
                busy = false;
                if (!listening) return;
                if (ticket != generation) {
                    update(false);
                    return;
                }
                Tile tile = getQsTile();
                if (tile != null) {
                    tile.setState(value);
                    tile.updateTile();
                }
            });
        });
    }

    @Override public void onDestroy() {
        listening = false;
        jobs.shutdown();
        super.onDestroy();
    }
}
