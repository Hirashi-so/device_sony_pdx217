// SPDX-License-Identifier: Apache-2.0
package org.pdx217.display;

import android.content.Context;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Slog;

import com.android.server.SystemService;

import java.lang.reflect.Method;

import vendor.semc.hardware.display.V2_0.IDisplay;
import vendor.semc.hardware.display.V2_0.IDisplayCallback;
import vendor.semc.hardware.display.V2_0.PccMatrix;

public final class Pdx217DisplayService extends SystemService {
    private static final String TAG = "Pdx217Display";
    private static final int MATRIX_LEVEL = 126;
    private static final long RETRY_MS = 5000;

    private Handler handler;
    private IDisplay display;
    private IDisplayCallback callback;
    private long generation;
    private Object transforms;
    private Method setColorMatrix;

    public Pdx217DisplayService(Context context) {
        super(context);
    }

    @Override
    public void onStart() {
        HandlerThread thread = new HandlerThread(TAG);
        thread.start();
        handler = new Handler(thread.getLooper());
    }

    @Override
    public void onBootPhase(int phase) {
        if (phase == PHASE_BOOT_COMPLETED) {
            handler.post(this::connect);
        }
    }

    private void connect() {
        if (display != null) return;
        try {
            if (transforms == null) {
                Class<?> local = Class.forName("com.android.server.LocalServices");
                Class<?> manager = Class.forName(
                        "com.android.server.display.color.DisplayTransformManager");
                transforms = local.getMethod("getService", Class.class).invoke(null, manager);
                if (transforms == null) throw new IllegalStateException("DisplayTransformManager unavailable");
                setColorMatrix = manager.getDeclaredMethod("setColorMatrix", int.class, float[].class);
                setColorMatrix.setAccessible(true);
            }
            IDisplay candidate = IDisplay.getService(false);
            if (candidate == null) throw new IllegalStateException("Sony display HAL unavailable");
            final long cookie = ++generation;
            IDisplayCallback cb = new IDisplayCallback.Stub() {
                @Override
                public void onWhiteBalanceMatrixChanged(PccMatrix matrix) {
                    final float red = matrix.red;
                    final float green = matrix.green;
                    final float blue = matrix.blue;
                    handler.post(() -> {
                        if (cookie == generation && display != null) apply(red, green, blue);
                    });
                }
            };
            if (!candidate.linkToDeath(dead -> handler.post(() -> {
                if (dead != generation) return;
                display = null;
                callback = null;
                ++generation;
                handler.postDelayed(this::connect, RETRY_MS);
            }), cookie)) {
                throw new IllegalStateException("linkToDeath failed");
            }
            display = candidate;
            callback = cb;
            candidate.registerCallback(cb);
            int status = candidate.setup();
            Slog.i(TAG, "Sony display callback registered; setup status=" + status);
        } catch (Exception e) {
            display = null;
            callback = null;
            ++generation;
            Slog.w(TAG, "Display callback unavailable; retrying", e);
            handler.postDelayed(this::connect, RETRY_MS);
        }
    }

    private static boolean valid(float value) {
        return Float.isFinite(value) && value >= 0f && value <= 4f;
    }

    private void apply(float red, float green, float blue) {
        if (!valid(red) || !valid(green) || !valid(blue)
                || (red == 0f && green == 0f && blue == 0f)) {
            Slog.w(TAG, "Ignoring invalid Sony PCC matrix");
            return;
        }
        float[] matrix = {
            red, 0f, 0f, 0f,
            0f, green, 0f, 0f,
            0f, 0f, blue, 0f,
            0f, 0f, 0f, 1f,
        };
        try {
            // A separate matrix level preserves the platform's other transforms.
            setColorMatrix.invoke(transforms, MATRIX_LEVEL, matrix);
            Slog.i(TAG, "Applied Sony PCC RGB=" + red + "," + green + "," + blue);
        } catch (Exception e) {
            Slog.e(TAG, "Could not apply Sony PCC matrix", e);
        }
    }
}
