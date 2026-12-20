/*
 * SPDX-License-Identifier: Apache-2.0
 */
package org.pdx217.camera.keyhandler;

import android.app.ActivityManager;
import android.app.KeyguardManager;
import android.app.admin.DevicePolicyManager;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.os.UserHandle;
import android.provider.MediaStore;
import android.provider.Settings;
import android.telephony.TelephonyManager;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.ViewConfiguration;
import com.android.internal.os.DeviceKeyHandler;
import java.lang.reflect.Method;
import java.util.List;

/** Handles only the PRO-I's physical full-press key outside camera activities. */
public final class CameraKeyHandler implements DeviceKeyHandler {
    private static final String TAG = "Pdx217CameraKey";
    private static final String QUICK_LAUNCH = "camera_long_press_gesture_disabled";
    private static final int SHUTTER_SCAN_CODE = 766;
    private static final int CAMERA_LONG_PRESS = 4;
    private static final int LOCKSCREEN_SHUTTER_TIMEOUT_MS = 300;

    private final Context mContext;
    private final PowerManager mPower;
    private final ActivityManager mActivities;
    private final Handler mHandler = Handler.createAsync(Looper.getMainLooper());
    private final PowerManager.WakeLock mWakeLock;
    private final Class<?> mWindowManagerClass;
    private final Method mGetService;
    private final Method mKeyguardShowing;

    private long mDownTime = -1;
    private int mDeviceId = -1;
    private int mUserId;
    private boolean mConsume;
    private boolean mPressed;
    private boolean mLaunched;
    private boolean mPocket;
    private final Runnable mLongPress = this::onLongPress;

    public CameraKeyHandler(Context context) {
        mContext = context;
        mPower = context.getSystemService(PowerManager.class);
        mActivities = context.getSystemService(ActivityManager.class);
        mWakeLock = mPower.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, TAG);
        mWakeLock.setReferenceCounted(false);
        try {
            // The device handler is loaded by system_server; avoid linking services.core into it.
            Class<?> localServices = Class.forName("com.android.server.LocalServices");
            mWindowManagerClass = Class.forName("com.android.server.wm.WindowManagerInternal");
            mGetService = localServices.getMethod("getService", Class.class);
            mKeyguardShowing = mWindowManagerClass.getMethod("isKeyguardShowingAndNotOccluded");
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException("Camera gesture service ABI unavailable", e);
        }
    }

    private Object service(Class<?> type) throws ReflectiveOperationException {
        return mGetService.invoke(null, type);
    }

    private boolean enabled(int user) {
        return Settings.Secure.getIntForUser(mContext.getContentResolver(),
                QUICK_LAUNCH, 0, user) == 0
                && Settings.Global.getInt(mContext.getContentResolver(),
                        "somc.game_enhancer_camera_key_disabled", 0) != 1
                && Settings.Secure.getIntForUser(mContext.getContentResolver(),
                        Settings.Secure.USER_SETUP_COMPLETE, 0, user) == 1;
    }

    private boolean cameraInForeground(int user) throws ReflectiveOperationException {
        Object wm = service(mWindowManagerClass);
        if (wm == null) return true;
        if ((Boolean) mKeyguardShowing.invoke(wm)) return false;
        List<ActivityManager.RunningTaskInfo> tasks = mActivities.getRunningTasks(1);
        if (tasks.isEmpty()) return true;
        ComponentName component = tasks.get(0).topActivity;
        if (component == null) return true;
        String pkg = component.getPackageName();
        if (pkg.equals("com.sonymobile.photopro")
                || pkg.equals("jp.co.sony.mc.cameraapp")
                || pkg.equals("com.sonymobile.cinemapro")
                || pkg.equals("jp.co.sony.mc.videopro")) return true;
        // Preserve shutter delivery to other registered camera applications.
        PackageManager pm = mContext.getPackageManager();
        for (String action : new String[] {
                MediaStore.INTENT_ACTION_STILL_IMAGE_CAMERA,
                MediaStore.ACTION_IMAGE_CAPTURE,
                MediaStore.INTENT_ACTION_VIDEO_CAMERA,
                MediaStore.ACTION_VIDEO_CAPTURE }) {
            if (pm.resolveActivityAsUser(new Intent(action).setPackage(pkg),
                    PackageManager.MATCH_DEFAULT_ONLY, user) != null) return true;
        }
        return false;
    }

    private boolean shouldConsume(int user) {
        try {
            if (!enabled(user)) return false;
            return !mPower.isInteractive() || !cameraInForeground(user);
        } catch (ReflectiveOperationException | RuntimeException e) {
            Log.w(TAG, "Cannot determine camera launch policy", e);
            return false;
        }
    }

    private void releaseWakeLock() {
        if (mWakeLock.isHeld()) mWakeLock.release();
    }

    private void cancelPress() {
        mPressed = false;
        mHandler.removeCallbacks(mLongPress);
        if (!mLaunched) releaseWakeLock();
    }

    @Override
    public synchronized KeyEvent handleKeyEvent(KeyEvent event) {
        if (event.getKeyCode() != KeyEvent.KEYCODE_CAMERA
                || event.getScanCode() != SHUTTER_SCAN_CODE) return event;
        InputDevice device = event.getDevice();
        if (device == null || !"gpio-keys".equals(device.getName())) return event;

        boolean samePress = mDownTime == event.getDownTime()
                && mDeviceId == event.getDeviceId();
        if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0
                && !samePress) {
            cancelPress();
            releaseWakeLock();
            mDownTime = event.getDownTime();
            mDeviceId = event.getDeviceId();
            mUserId = ActivityManager.getCurrentUser();
            mLaunched = false;
            mConsume = shouldConsume(mUserId);
            if (mConsume && !mPocket && !event.isCanceled()) {
                mPressed = true;
                int timeout = ViewConfiguration.getLongPressTimeout();
                try {
                    Object wm = service(mWindowManagerClass);
                    if (!mPower.isInteractive() || (wm != null
                            && (Boolean) mKeyguardShowing.invoke(wm))) {
                        timeout = LOCKSCREEN_SHUTTER_TIMEOUT_MS;
                    }
                } catch (ReflectiveOperationException | RuntimeException ignored) {
                    // Keep the platform timeout if the lockscreen state is unavailable.
                }
                // Keep the CPU awake while the screen is off and the key is held.
                mWakeLock.acquire(timeout + 1500L);
                mHandler.postDelayed(mLongPress, timeout);
            }
            return mConsume ? null : event;
        }
        if (!samePress) return event;
        if (event.getAction() == KeyEvent.ACTION_UP || event.isCanceled()) cancelPress();
        // The policy invokes device handlers in both queueing and dispatching.
        return mConsume ? null : event;
    }

    @Override
    public synchronized void onPocketStateChanged(boolean inPocket) {
        mPocket = inPocket;
        if (inPocket) cancelPress();
    }

    private boolean requiresSecureCamera(KeyguardManager keyguard) {
        // Never route a sleeping or locked device to a normal camera activity.
        return !mPower.isInteractive() || keyguard.isKeyguardLocked()
                || keyguard.isDeviceLocked();
    }

    private boolean adminAllowsCamera(int user, boolean secure) {
        DevicePolicyManager dpm = mContext.getSystemService(DevicePolicyManager.class);
        if (dpm == null || dpm.getCameraDisabled(null, user)) return false;
        return !secure || (dpm.getKeyguardDisabledFeatures(null, user)
                & DevicePolicyManager.KEYGUARD_DISABLE_SECURE_CAMERA) == 0;
    }

    private boolean simAllowsCamera(Context userContext) {
        TelephonyManager tm = userContext.getSystemService(TelephonyManager.class);
        if (tm == null) return false;
        for (int slot = 0; slot < tm.getActiveModemCount(); slot++) {
            int state = tm.getSimState(slot);
            if (state == TelephonyManager.SIM_STATE_PIN_REQUIRED
                    || state == TelephonyManager.SIM_STATE_PUK_REQUIRED
                    || state == TelephonyManager.SIM_STATE_NETWORK_LOCKED
                    || state == TelephonyManager.SIM_STATE_PERM_DISABLED) return false;
        }
        return true;
    }

    private boolean startSelectedCamera(int user) {
        UserHandle targetUser = UserHandle.of(user);
        Context userContext = mContext.createContextAsUser(targetUser, 0);
        KeyguardManager keyguard = userContext.getSystemService(KeyguardManager.class);
        if (keyguard == null) return false;
        boolean secure = requiresSecureCamera(keyguard);
        if (!adminAllowsCamera(user, secure) || !simAllowsCamera(userContext)) return false;

        String photo = "com.sonymobile.photopro";
        String camera = "jp.co.sony.mc.cameraapp";
        String pref = Settings.Secure.getStringForUser(mContext.getContentResolver(),
                "pdx217_camera_key_package", user);
        String[] packages = camera.equals(pref) ? new String[] {camera, photo}
                : new String[] {photo, camera};
        String action = secure ? MediaStore.INTENT_ACTION_STILL_IMAGE_CAMERA_SECURE
                : MediaStore.INTENT_ACTION_STILL_IMAGE_CAMERA;
        PackageManager pm = mContext.getPackageManager();
        for (String pkg : packages) {
            Intent intent = new Intent(action).setPackage(pkg)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            if (secure) intent.addFlags(Intent.FLAG_ACTIVITY_EXCLUDE_FROM_RECENTS);
            ResolveInfo resolved = pm.resolveActivityAsUser(intent,
                    PackageManager.MATCH_DEFAULT_ONLY, user);
            if (resolved == null || resolved.activityInfo == null
                    || !resolved.activityInfo.exported
                    || !pkg.equals(resolved.activityInfo.packageName)) continue;
            // Source 4 is Sony's app intent extra, not a SystemUI gesture enum.
            intent.putExtra("com.android.systemui.camera_launch_source", CAMERA_LONG_PRESS);
            intent.setComponent(new ComponentName(pkg, resolved.activityInfo.name));
            if (user != ActivityManager.getCurrentUser() || !enabled(user)
                    || (!secure && requiresSecureCamera(keyguard))
                    || !adminAllowsCamera(user, secure)) return false;
            if (!mPower.isInteractive()) {
                mPower.wakeUp(SystemClock.uptimeMillis(),
                        PowerManager.WAKE_REASON_CAMERA_LAUNCH, TAG);
            }
            mContext.startActivityAsUser(intent, targetUser);
            Log.i(TAG, "Launched shutter camera " + pkg + " secure=" + secure);
            return true;
        }
        Log.w(TAG, "No matching camera activity; secure=" + secure);
        return false;
    }

    private synchronized void onLongPress() {
        if (!mPressed || mLaunched || mPocket) return;
        mPressed = false;
        try {
            if (mUserId != ActivityManager.getCurrentUser() || !enabled(mUserId)
                    || (mPower.isInteractive() && cameraInForeground(mUserId))) {
                releaseWakeLock();
                return;
            }
            if (!startSelectedCamera(mUserId)) {
                releaseWakeLock();
                return;
            }
            mLaunched = true;
        } catch (ReflectiveOperationException | RuntimeException e) {
            releaseWakeLock();
            Log.w(TAG, "Camera launch failed", e);
        }
    }
}
