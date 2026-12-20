#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Restore the shared SystemUI sources and route the shutter inside PDX217."""
import argparse
import runpy
import shutil
from pathlib import Path

UI = Path("frameworks/base/packages/SystemUI/src/com/android/systemui")
DEV = Path("device/sony/pdx217/camera")
HELPER = UI / "camera/CameraGestureHelper.kt"
LAUNCHER = UI / "shade/CameraLauncher.java"
CALLBACKS = UI / "statusbar/phone/CentralSurfacesCommandQueueCallbacks.java"
RELEASE = DEV / "compat/patch-camera-release.py"
FIX = DEV / "compat/patch-camera-key-systemui.py"
HANDLER = DEV / "keyhandler/src/org/pdx217/camera/keyhandler/CameraKeyHandler.java"
README = DEV / "keyhandler/README.md"
INSTALLER = DEV / "compat/patch-camera-key-device-only.py"


def once(s, old, new):
    if s.count(old) != 1:
        raise RuntimeError("Unexpected source anchor: " + old[:120])
    return s.replace(old, new, 1)


DIRECT = r'''    private boolean requiresSecureCamera(KeyguardManager keyguard) {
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

'''


def patch_handler(s):
    if "private boolean startSelectedCamera(int user)" in s:
        if "mLaunchCamera" in s or "mStatusBarClass" in s:
            raise RuntimeError("Mixed old and new camera launch paths")
        return s
    if "LOCKSCREEN_SHUTTER_TIMEOUT_MS" not in s:
        raise RuntimeError("Expected installed release key handler is missing")
    s = once(s, "import android.app.ActivityManager;",
             "import android.app.ActivityManager;\nimport android.app.KeyguardManager;\n"
             "import android.app.admin.DevicePolicyManager;")
    s = once(s, "import android.content.pm.PackageManager;",
             "import android.content.pm.PackageManager;\nimport android.content.pm.ResolveInfo;")
    s = once(s, "import android.os.PowerManager;",
             "import android.os.PowerManager;\nimport android.os.SystemClock;\nimport android.os.UserHandle;")
    s = once(s, "import android.provider.Settings;",
             "import android.provider.Settings;\nimport android.telephony.TelephonyManager;")
    for line in (
        "    private final Class<?> mStatusBarClass;\n",
        "    private final Method mLaunchCamera;\n",
        '            mStatusBarClass = Class.forName("com.android.server.statusbar.StatusBarManagerInternal");\n',
        '            mLaunchCamera = mStatusBarClass.getMethod("onCameraLaunchGestureDetected", int.class);\n',
    ):
        s = once(s, line, "")
    s = once(s, 'if (!enabled(user) || service(mStatusBarClass) == null) return false;',
             'if (!enabled(user)) return false;')
    s = once(s, """            Object bar = service(mStatusBarClass);
            if (bar == null) {
                releaseWakeLock();
                return;
            }
            // SystemUI selects the secure intent and checks device administrator restrictions.
            mLaunchCamera.invoke(bar, CAMERA_LONG_PRESS);
            mLaunched = true;
            Log.i(TAG, "Dispatched native camera long press");""",
             """            if (!startSelectedCamera(mUserId)) {
                releaseWakeLock();
                return;
            }
            mLaunched = true;""")
    return once(s, "    private synchronized void onLongPress() {",
                DIRECT + "    private synchronized void onLongPress() {")


def clean_release_script(s):
    if "def patch_systemui(" not in s:
        if "modify(entry, patch_systemui)" in s:
            raise RuntimeError("Unexpected release installer")
        return s
    start = s.index("def patch_systemui(")
    end = s.index("def patch_handler(", start)
    s = s[:start] + s[end:]
    s = once(s, '    entry = root/"frameworks/base/packages/SystemUI/src/com/android/systemui/camera/CameraGestureHelper.kt"\n', "")
    return once(s, "    modify(entry, patch_systemui)\n", "")


def clean_readme(s):
    if "The device handler directly resolves" in s:
        return s
    return once(s, """SystemUI receives launch source 4, as recognized by VIII. Its existing camera
resolver, secure intent, user setup and device administrator policy are
preserved. This implementation does not force a camera package or add a
separate Settings UI. V's exact shared-setting behavior requires verification.

The device jar links only against the platform framework. The two existing
system_server service interfaces are resolved from the parent class loader,
avoiding a build dependency on services.core.""",
        """The device handler directly resolves the selected Sony camera package using
the current user's Settings preference. It issues the Sony launch source as
an application intent extra only, without dispatching a SystemUI gesture.
Locked or sleeping devices use only the secure camera action. Device policy,
SIM lock, user setup, pocket and foreground checks prevent unwanted launches.

The device jar links only against the platform framework. The existing
WindowManagerInternal interface is resolved from the parent class loader,
avoiding a build dependency on services.core.""")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--root", type=Path, default=Path.cwd())
    p.add_argument("--release-backup-dir", type=Path, required=True)
    p.add_argument("--backup-dir", type=Path, required=True)
    p.add_argument("--systemui-fix-backup-dir", type=Path)
    p.add_argument("--check", action="store_true")
    a = p.parse_args()
    root = a.root.resolve()
    release_backup = a.release_backup_dir.resolve()
    backup = a.backup_dir.resolve()
    changes = {}

    def read(rel):
        return (root / rel).read_text()

    def plan(rel, content):
        path = root / rel
        data = None if content is None else content.encode()
        if path.exists() and path.read_bytes() == data:
            return
        if data is None and not path.exists():
            return
        changes[rel] = data

    release = read(RELEASE)
    release_fn = (runpy.run_path(str(root / RELEASE)).get("patch_systemui")
                  if "def patch_systemui(" in release else None)
    fix_path = root / FIX
    fix = runpy.run_path(str(fix_path)) if fix_path.is_file() else None

    # Revert only byte-equivalent outputs of the previously shipped installers.
    current = read(HELPER)
    if "pdx217ShutterIntent" in current or "isPdx217ShutterSource" in current:
        original = (release_backup / "tree" / HELPER).read_text()
        if release_fn is None:
            raise RuntimeError("Missing original release transform; cannot verify rollback")
        old_patched = release_fn(original)
        variants = [old_patched]
        if fix is not None:
            variants.append(fix["helper"](old_patched))
        if current not in variants or original in variants:
            raise RuntimeError("CameraGestureHelper has other changes; refusing to overwrite")
        plan(HELPER, original)

    for rel, marker, transform in (
        (LAUNCHER, "isPdx217ShutterSource", "launcher"),
        (CALLBACKS, "pdx217KeyguardCameraSource", "callbacks"),
    ):
        if not (root / rel).is_file():
            if fix is not None:
                raise RuntimeError("Missing source for rollback: " + str(rel))
            continue
        current = read(rel)
        if marker not in current and "getPdx217ShutterIntent" not in current:
            continue
        if fix is None:
            raise RuntimeError("Missing follow-up installer; cannot verify " + str(rel))
        dirs = ([a.systemui_fix_backup_dir] if a.systemui_fix_backup_dir
                else sorted(release_backup.parent.glob("camera-key-systemui-backup-*")))
        candidates = set()
        for d in dirs:
            saved = d / rel
            if saved.is_file():
                original = saved.read_text()
                try:
                    if original != current and fix[transform](original) == current:
                        candidates.add(original)
                except RuntimeError:
                    pass
        if len(candidates) != 1:
            raise RuntimeError("No unique verified backup for " + str(rel))
        plan(rel, candidates.pop())

    if fix is not None:
        if fix.get("HOOK") != "org.pdx217.camera.keyhandler.CameraKeyHandler":
            raise RuntimeError("Unexpected SystemUI installer")
        plan(FIX, None)
    plan(HANDLER, patch_handler(read(HANDLER)))
    plan(RELEASE, clean_release_script(release))
    plan(README, clean_readme(read(README)))
    plan(INSTALLER, Path(__file__).read_text())

    for rel in changes:
        path = root / rel
        dst = backup / rel
        if dst.exists() and (not path.exists() or dst.read_bytes() != path.read_bytes()):
            raise RuntimeError("Backup conflict: " + str(dst))
        if path.with_name(path.name + ".device-only-tmp").exists():
            raise RuntimeError("Stale temporary file for " + str(path))
    if a.check:
        for rel in changes:
            print("Would update:", rel)
        return
    for rel in changes:
        path = root / rel
        dst = backup / rel
        if path.exists():
            dst.parent.mkdir(parents=True, exist_ok=True)
            if not dst.exists():
                shutil.copy2(path, dst)
    for rel, data in changes.items():
        path = root / rel
        if data is None:
            path.unlink()
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            tmp = path.with_name(path.name + ".device-only-tmp")
            tmp.write_bytes(data)
            if path.exists():
                shutil.copymode(path, tmp)
            tmp.replace(path)
        print(("Restored:" if rel.is_relative_to(UI) else "Updated:"), rel)
    print("Device-only camera shutter correction installed. No build, ADB or property changes.")
    print("Backups:", backup)


if __name__ == "__main__":
    main()
