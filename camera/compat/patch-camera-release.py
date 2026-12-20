#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Prepare camera key settings, focused UI corrections, and production packaging."""
import argparse
import re
import runpy
import shutil
import tempfile
from pathlib import Path

PKG = "org.pdx217.camera.keysettings"
KEY = "pdx217_camera_key_package"
PHOTO = "com.sonymobile.photopro"
VIII = "jp.co.sony.mc.cameraapp"

def once(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError("Required source anchor missing or ambiguous: " + old[:120])
    return text.replace(old, new, 1)

def method(text, name, transform):
    pattern = r"(?ms)^\.method [^\n]*\b" + re.escape(name) + r"\([^\n]*\n.*?^\.end method$"
    matches = list(re.finditer(pattern, text))
    if len(matches) != 1:
        raise RuntimeError("Unexpected method: " + name)
    m = matches[0]
    return text[:m.start()] + transform(m.group()) + text[m.end():]

def patch_handler(text):
    if "LOCKSCREEN_SHUTTER_TIMEOUT_MS" in text:
        return text
    text = once(text, "private static final int CAMERA_LONG_PRESS = 4;",
                "private static final int CAMERA_LONG_PRESS = 4;\n    private static final int LOCKSCREEN_SHUTTER_TIMEOUT_MS = 300;")
    text = once(text, "new Handler(Looper.getMainLooper())", "Handler.createAsync(Looper.getMainLooper())")
    text = once(text, "QUICK_LAUNCH, 0, user) == 0",
                '''QUICK_LAUNCH, 0, user) == 0
                && Settings.Global.getInt(mContext.getContentResolver(),
                        "somc.game_enhancer_camera_key_disabled", 0) != 1''')
    text = once(text, "int timeout = ViewConfiguration.getLongPressTimeout();",
                '''int timeout = ViewConfiguration.getLongPressTimeout();
                try {
                    Object wm = service(mWindowManagerClass);
                    if (!mPower.isInteractive() || (wm != null
                            && (Boolean) mKeyguardShowing.invoke(wm))) {
                        timeout = LOCKSCREEN_SHUTTER_TIMEOUT_MS;
                    }
                } catch (ReflectiveOperationException | RuntimeException ignored) {
                    // Keep the platform timeout if the lockscreen state is unavailable.
                }''')
    return text

BP = """// SPDX-License-Identifier: Apache-2.0
android_app {
    name: "Pdx217CameraKeySettings",
    srcs: ["src/**/*.java"],
    platform_apis: true,
    certificate: "platform",
    privileged: true,
    system_ext_specific: true,
    use_resource_processor: true,
    resource_dirs: ["res"],
    static_libs: [
        "SettingsLibCollapsingToolbarBaseActivity",
        "SettingsLibSettingsTheme",
        "SettingsLibMainSwitchPreference",
        "androidx.appcompat_appcompat",
        "androidx.preference_preference",
    ],
}
"""
MANIFEST = """<?xml version="1.0" encoding="utf-8"?>
<!-- SPDX-License-Identifier: Apache-2.0 -->
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="org.pdx217.camera.keysettings">
    <uses-permission android:name="android.permission.WRITE_SECURE_SETTINGS"/>
    <application android:label="@string/title" android:theme="@style/Theme.AppCompat.DayNight.NoActionBar"
        android:allowBackup="false">
        <activity android:name=".CameraKeySettingsActivity" android:exported="true"
            android:label="@string/title">
            <intent-filter>
                <action android:name="com.android.settings.action.EXTRA_SETTINGS"/>
            </intent-filter>
            <meta-data android:name="com.android.settings.category"
                android:value="com.android.settings.category.ia.gestures"/>
            <meta-data android:name="com.android.settings.title" android:resource="@string/title"/>
            <meta-data android:name="com.android.settings.summary" android:resource="@string/summary"/>
        </activity>
    </application>
</manifest>
"""
STRINGS = """<?xml version="1.0" encoding="utf-8"?>
<resources>
    <string name="title">Camera shutter button</string>
    <string name="summary">Launch and choose the camera app</string>
    <string name="enable">Launch with shutter button</string>
    <string name="enable_summary">Press and hold the shutter button to open the camera, even when the screen is off.</string>
    <string name="target">Camera app</string>
    <string name="photopro">Photography Pro (V)</string>
    <string name="camera">Camera (VIII)</string>
    <string name="write_failed">Could not save the setting</string>
</resources>
"""
KO = """<?xml version="1.0" encoding="utf-8"?>
<resources>
    <string name="title">카메라 버튼</string>
    <string name="summary">카메라 실행 및 앱 선택</string>
    <string name="enable">셔터 버튼으로 실행</string>
    <string name="enable_summary">화면이 꺼져 있을 때도 셔터 버튼을 길게 눌러 카메라를 실행할 수 있습니다.</string>
    <string name="target">실행할 카메라 앱</string>
    <string name="photopro">Photography Pro (V)</string>
    <string name="camera">카메라 (VIII)</string>
    <string name="write_failed">설정을 저장하지 못했습니다.</string>
</resources>
"""
JAVA = """// SPDX-License-Identifier: Apache-2.0
package org.pdx217.camera.keysettings;

import android.content.Context;
import android.os.Bundle;
import android.provider.Settings;
import android.widget.Toast;

import androidx.preference.ListPreference;
import androidx.preference.PreferenceScreen;

import com.android.settingslib.collapsingtoolbar.CollapsingToolbarAppCompatActivity;
import com.android.settingslib.widget.MainSwitchPreference;
import com.android.settingslib.widget.SettingsBasePreferenceFragment;

public final class CameraKeySettingsActivity extends CollapsingToolbarAppCompatActivity {
    @Override
    public void onCreate(Bundle state) {
        super.onCreate(state);
        setTitle(R.string.title);
        if (getSupportActionBar() != null) {
            getSupportActionBar().setDisplayHomeAsUpEnabled(true);
        }
        if (getSupportFragmentManager().findFragmentById(
                com.android.settingslib.collapsingtoolbar.R.id.content_frame) == null) {
            getSupportFragmentManager().beginTransaction()
                    .replace(com.android.settingslib.collapsingtoolbar.R.id.content_frame,
                            new ShutterPreferences())
                    .commit();
        }
    }

    public static final class ShutterPreferences extends SettingsBasePreferenceFragment {
        private static final String ENABLE = "camera_long_press_gesture_disabled";
        private static final String TARGET = "pdx217_camera_key_package";
        private static final String PHOTO = "com.sonymobile.photopro";
        private static final String CAMERA = "jp.co.sony.mc.cameraapp";

        private MainSwitchPreference mEnable;
        private ListPreference mTarget;

        @Override
        public void onCreatePreferences(Bundle state, String rootKey) {
            Context context = getPreferenceManager().getContext();
            PreferenceScreen screen = getPreferenceManager().createPreferenceScreen(context);

            mEnable = new MainSwitchPreference(context);
            mEnable.setKey(ENABLE);
            mEnable.setPersistent(false);
            mEnable.setIconSpaceReserved(false);
            mEnable.setTitle(R.string.enable);
            mEnable.setSummary(R.string.enable_summary);
            screen.addPreference(mEnable);

            mTarget = new ListPreference(context);
            mTarget.setKey(TARGET);
            mTarget.setPersistent(false);
            mTarget.setIconSpaceReserved(false);
            mTarget.setTitle(R.string.target);
            mTarget.setDialogTitle(R.string.target);
            mTarget.setEntries(new CharSequence[] {
                    getText(R.string.photopro), getText(R.string.camera) });
            mTarget.setEntryValues(new CharSequence[] { PHOTO, CAMERA });
            mTarget.setSummaryProvider(ListPreference.SimpleSummaryProvider.getInstance());
            screen.addPreference(mTarget);

            // Secure settings remain the only source of truth for both Sony apps.
            mEnable.setOnPreferenceChangeListener((preference, value) -> {
                boolean enabled = (Boolean) value;
                if (!Settings.Secure.putInt(requireContext().getContentResolver(),
                        ENABLE, enabled ? 0 : 1)) {
                    return failed();
                }
                mTarget.setEnabled(enabled);
                return true;
            });
            mTarget.setOnPreferenceChangeListener((preference, value) -> {
                if (!PHOTO.equals(value) && !CAMERA.equals(value)) return false;
                return Settings.Secure.putString(requireContext().getContentResolver(),
                        TARGET, (String) value) || failed();
            });

            setPreferenceScreen(screen);
            refresh();
        }

        @Override
        public void onResume() {
            super.onResume();
            refresh();
        }

        private void refresh() {
            Context context = requireContext();
            boolean enabled = Settings.Secure.getInt(
                    context.getContentResolver(), ENABLE, 0) == 0;
            mEnable.setChecked(enabled);
            mTarget.setEnabled(enabled);
            String target = Settings.Secure.getString(context.getContentResolver(), TARGET);
            mTarget.setValue(CAMERA.equals(target) ? CAMERA : PHOTO);
        }

        private boolean failed() {
            Toast.makeText(requireContext(), R.string.write_failed, Toast.LENGTH_SHORT).show();
            return false;
        }
    }
}
"""
# Platform signature grants WRITE_SECURE_SETTINGS; also declare the matching privileged allowlist.
PERMISSIONS = """<?xml version="1.0" encoding="utf-8"?>
<permissions>
    <privapp-permissions package="org.pdx217.camera.keysettings">
        <permission name="android.permission.WRITE_SECURE_SETTINGS"/>
    </privapp-permissions>
</permissions>
"""

LAND = "Lcom/sonymobile/photopro/view/fragment/ManualLandOperationFragment;"
FIELD = LAND + "->pdx217ApertureButton:Landroid/view/View;"
CL = "Landroidx/constraintlayout/widget/ConstraintLayout;"
LP = "Landroidx/constraintlayout/widget/ConstraintLayout$LayoutParams;"

def patch_land(text):
    if "pdx217PlaceLandscapeAperture(Landroid/view/View;)V" in text:
        return text
    # Keep the original button, listener and state ownership.
    text = once(text, "# instance fields", "# instance fields\n.field private pdx217ApertureButton:Landroid/view/View;")
    def lookups(m):
        pat = r"    const (v\d+|p\d+), 0x7f09005b\n\s*(?:\.line \d+\s*)?invoke-virtual \{v0, \1\}, Landroid/view/View;->findViewById\(I\)Landroid/view/View;\n\n    move-result-object \1"
        result, count = re.subn(pat, lambda match: "    iget-object "+match[1]+", p0, "+FIELD, m)
        expected = 2 if "applySettingsToViews(" in m.splitlines()[0] else 1
        if count != expected:
            raise RuntimeError("Unknown landscape aperture lookup")
        return result
    text = method(text,"applySettingsToViews",lookups)
    text = method(text,"setLeftPanelEnabled",lookups)
    anchor = f"    invoke-direct {{p0, p2}}, {LAND}->setupViewBinder(Landroid/view/View;)V"
    text = method(text,"onCreateView",lambda m:once(m,anchor,anchor+f"\n\n    invoke-direct {{p0, p2}}, {LAND}->pdx217PlaceLandscapeAperture(Landroid/view/View;)V"))
    anchor = "    invoke-super {p0}, Landroidx/fragment/app/Fragment;->onDestroyView()V"
    text = method(text,"onDestroyView",lambda m:once(m,anchor,anchor+f"\n\n    const/4 v0, 0x0\n    iput-object v0, p0, {FIELD}"))
    return text + f"""

.method private pdx217PlaceLandscapeAperture(Landroid/view/View;)V
    .locals 9
    const v0, 0x7f09018d
    invoke-virtual {{p1, v0}}, Landroid/view/View;->findViewById(I)Landroid/view/View;
    move-result-object v0
    if-eqz v0, :done
    const v1, 0x7f09005b
    invoke-virtual {{v0, v1}}, Landroid/view/View;->findViewById(I)Landroid/view/View;
    move-result-object v0
    iput-object v0, p0, {FIELD}
    if-eqz v0, :done

    # Use the existing bottom-space anchor in the landscape control pane.
    const v2, 0x7f090194
    invoke-virtual {{p1, v2}}, Landroid/view/View;->findViewById(I)Landroid/view/View;
    move-result-object v2
    if-eqz v2, :done
    const v3, 0x7f090084
    invoke-virtual {{v2, v3}}, Landroid/view/View;->findViewById(I)Landroid/view/View;
    move-result-object v3
    if-eqz v3, :done
    invoke-virtual {{v3}}, Landroid/view/View;->getParent()Landroid/view/ViewParent;
    move-result-object v2
    instance-of v4, v2, {CL}
    if-eqz v4, :done
    check-cast v2, {CL}
    invoke-virtual {{v0}}, Landroid/view/View;->getParent()Landroid/view/ViewParent;
    move-result-object v4
    instance-of v5, v4, Landroid/view/ViewGroup;
    if-eqz v5, :done
    check-cast v4, Landroid/view/ViewGroup;

    invoke-virtual {{v0}}, Landroid/view/View;->getLayoutParams()Landroid/view/ViewGroup$LayoutParams;
    move-result-object v5
    if-eqz v5, :done
    iget v6, v5, Landroid/view/ViewGroup$LayoutParams;->width:I
    iget v7, v5, Landroid/view/ViewGroup$LayoutParams;->height:I
    if-gtz v6, :width_ok
    invoke-virtual {{v0}}, Landroid/view/View;->getResources()Landroid/content/res/Resources;
    move-result-object v6
    const v8, 0x7f0702fa
    invoke-virtual {{v6, v8}}, Landroid/content/res/Resources;->getDimensionPixelSize(I)I
    move-result v6
    :width_ok
    if-gtz v7, :height_ok
    invoke-virtual {{v0}}, Landroid/view/View;->getResources()Landroid/content/res/Resources;
    move-result-object v7
    const v8, 0x7f07032d
    invoke-virtual {{v7, v8}}, Landroid/content/res/Resources;->getDimensionPixelSize(I)I
    move-result v7
    :height_ok

    # Preserve the original constraints with a non-interactive placeholder.
    invoke-virtual {{v0}}, Landroid/view/View;->getContext()Landroid/content/Context;
    move-result-object v8
    new-instance p1, Landroid/widget/Space;
    invoke-direct {{p1, v8}}, Landroid/widget/Space;-><init>(Landroid/content/Context;)V
    invoke-virtual {{p1, v1}}, Landroid/view/View;->setId(I)V
    const/4 v8, 0x4
    invoke-virtual {{p1, v8}}, Landroid/view/View;->setVisibility(I)V
    invoke-virtual {{v4, v0}}, Landroid/view/ViewGroup;->removeView(Landroid/view/View;)V
    invoke-virtual {{v4, p1, v5}}, Landroid/view/ViewGroup;->addView(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V

    invoke-static {{}}, Landroid/view/View;->generateViewId()I
    move-result v1
    invoke-virtual {{v0, v1}}, Landroid/view/View;->setId(I)V
    new-instance v5, {LP}
    invoke-direct {{v5, v6, v7}}, {LP}-><init>(II)V
    invoke-virtual {{v3}}, Landroid/view/View;->getId()I
    move-result v3
    iput v3, v5, {LP}->leftToLeft:I
    iput v3, v5, {LP}->topToTop:I
    iput v3, v5, {LP}->bottomToBottom:I
    invoke-virtual {{v2, v0, v5}}, Landroid/view/ViewGroup;->addView(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V
    invoke-virtual {{v0}}, Landroid/view/View;->bringToFront()V
    :done
    return-void
.end method
"""

def patch_port(text):
    anchor = "    invoke-virtual {v1, v3}, Landroid/view/View;->setTag(Ljava/lang/Object;)V"
    marker = "    invoke-virtual {v1, v3}, Landroid/view/View;->setBackground(Landroid/graphics/drawable/Drawable;)V"
    def transform(m):
        return m if marker in m else once(m, anchor, anchor+"\n\n"+marker)
    return method(text, "pdx217InstallAperture", transform)

def quiet_popup(text):
    def transform(body):
        if '"Pdx217ZoomValidation"' in body and "Landroid/app/AlertDialog;->show()V" not in body:
            return body
        if '"[DEBUG]Zoom capability validation"' not in body:
            raise RuntimeError("Unknown VIII debug dialog")
        pattern = r"(?ms)^    new-instance v3, Landroid/app/AlertDialog\$Builder;\n.*?^    invoke-virtual \{p0\}, Landroid/app/AlertDialog;->show\(\)V$"
        body, n = re.subn(pattern, """    invoke-virtual {v2}, Ljava/lang/StringBuilder;->toString()Ljava/lang/String;
    move-result-object v2
    const-string v3, "Pdx217ZoomValidation"
    invoke-static {v3, v2}, Landroid/util/Log;->w(Ljava/lang/String;Ljava/lang/String;)I""", body)
        if n != 1:
            raise RuntimeError("Unknown VIII debug dialog register layout")
        return body
    return method(text, "validateZoomCapability", transform)

TEST_RE = re.compile(r"^(?:pdx217_(?:hlg|hdr|tp10)_probe|Pdx217(?:HlgRecord|JpegR)Test)$")

def strip_test_packages(text):
    # Process complete Make assignments, including multi-line lists.
    pattern = r"(?m)^PRODUCT_PACKAGES(?:_DEBUG|_ENG)?[ \t]*\+=(?:[^\n]*\\\n)*[^\n]*"
    def edit(m):
        source = m.group()
        lines = source.splitlines()
        tokens = re.sub(r"\\\n", " ", source.split("+=",1)[1]).split()
        if not any(TEST_RE.fullmatch(t) for t in tokens):
            return source
        kept = [t for t in tokens if not TEST_RE.fullmatch(t)]
        if not kept:
            return ""
        lhs = source.split("+=",1)[0] + "+="
        return lhs + " " + " ".join(kept)
    return re.sub(pattern,edit,text)

def override_aperture(text):
    modules = list(re.finditer(r'(?ms)^android_app_import\s*\{.*?^\}', text))
    selected = [m for m in modules if re.search(r'\bname:\s*"Pdx217SonyCamera"\s*,',m.group())]
    if not selected:
        return None
    if len(selected) != 1:
        raise RuntimeError("Duplicate VIII app import")
    m = selected[0]
    module = m.group()
    match = re.search(r'(?s)\boverrides\s*:\s*\[(.*?)\]',module)
    if match:
        if '"Aperture"' in match.group(1):
            return text
        inner = match.group(1).rstrip()
        sep = "" if not inner or inner.endswith(",") else ","
        module = module[:match.start(1)] + inner + sep + ' "Aperture",' + module[match.end(1):]
    else:
        module = re.sub(r'(?m)^([ \t]*)name:\s*"Pdx217SonyCamera"\s*,[ \t]*$',r'\g<0>\n\1overrides: ["Aperture"],',module,count=1)
        if '"Aperture"' not in module:
            raise RuntimeError("Cannot insert Aperture override")
    return text[:m.start()] + module + text[m.end():]

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path.cwd())
    parser.add_argument("--backup-dir", type=Path, required=True)
    parser.add_argument("--check", action="store_true", help="Check sources without changing the tree")
    args = parser.parse_args()
    root = args.root.resolve()
    backup = args.backup_dir.resolve()
    dev = root/"device/sony/pdx217"
    vendor = root/"vendor/sony/pdx217"
    camera = dev/"camera"
    compat = camera/"compat"
    handler = camera/"keyhandler/src/org/pdx217/camera/keyhandler/CameraKeyHandler.java"
    settings = camera/"keysettings"
    mk = camera/"camera.mk"
    changes = {}

    def modify(path, fn):
        old = path.read_text()
        new = fn(old)
        if new != old:
            changes[path] = new.encode()

    def create(path, value):
        if path.exists() and path.read_text() != value:
            raise RuntimeError(f"Refusing to replace different existing file: {path}")
        if not path.exists():
            changes[path] = value.encode()

    modify(handler, patch_handler)
    create(compat/"patch-camera-release.py", Path(__file__).read_text())
    app_files = {
        "Android.bp": BP,
        "AndroidManifest.xml": MANIFEST,
        "res/values/strings.xml": STRINGS,
        "res/values-ko/strings.xml": KO,
        "src/org/pdx217/camera/keysettings/CameraKeySettingsActivity.java": JAVA,
        "privapp-permissions-pdx217-camera-key.xml": PERMISSIONS,
    }
    for rel, value in app_files.items():
        create(settings/rel, value)

    # The framework already hosts dynamic preferences in the Gestures dashboard.
    registry = root/"packages/apps/Settings/src/com/android/settings/dashboard/DashboardFragmentRegistry.java"
    if not registry.is_file() or not re.search(
            r"GestureSettings\.class\.getName\(\s*\)\s*,\s*(?:CategoryKey\.)?CATEGORY_GESTURES\b",
            registry.read_text()):
        raise RuntimeError("Cannot verify Settings Gestures category")
    # Preserve test source modules for explicit development builds only.
    for f in dev.rglob("*.mk"):
        modify(f, strip_test_packages)
    mk_text = changes.get(mk, mk.read_bytes()).decode()
    line = "PRODUCT_PACKAGES += Pdx217CameraKeySettings"
    copy_line = ("    device/sony/pdx217/camera/keysettings/privapp-permissions-pdx217-camera-key.xml"
                 ":$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/privapp-permissions-pdx217-camera-key.xml")
    if line not in mk_text.splitlines():
        mk_text = mk_text.rstrip() + "\n\n" + line + "\n"
    if copy_line not in mk_text.splitlines():
        mk_text = mk_text.rstrip() + "\n\nPRODUCT_COPY_FILES += \\\n" + copy_line + "\n"
    if mk_text.encode() != mk.read_bytes():
        changes[mk] = mk_text.encode()
    bp = compat/"Android.bp"
    modify(bp, lambda s: re.sub(r'(?m)^[ \t]*required:[ \t]*\["pdx217_tp10_probe"\],[ \t]*\n', "", s))

    matches = []
    for f in vendor.rglob("Android.bp"):
        old = f.read_text()
        new = override_aperture(old)
        if new is not None:
            matches.append(f)
            if old != new:
                changes[f] = new.encode()
    if len(matches) != 1:
        raise RuntimeError(f"Expected one VIII app module, got {matches}")
    go = root/"build/soong/java/app_import.go"
    if not go.is_file() or not re.search(r"\bOverrides\s+\[\]string",go.read_text()):
        raise RuntimeError("Cannot verify Soong android_app_import overrides")
    # Reuse the existing project DEX patcher without touching the current APKs until both succeed.
    patcher = compat/"patch-viii-pro-aperture.py"
    if not patcher.is_file():
        raise RuntimeError("Previous project APK patcher missing: "+str(patcher))
    ns = runpy.run_path(str(patcher))
    patch_apk = ns["patch_apk"]
    jobs = [
        (vendor/"camera/Pdx217SonyPhotoPro.compat.apk", [
            ("com/sonymobile/photopro/view/fragment/ManualLandOperationFragment.smali", patch_land),
            ("com/sonymobile/photopro/view/fragment/ManualPortOperationFragment.smali", patch_port),
        ]),
        (vendor/"camera/Pdx217SonyCamera.compat.apk", [
            ("jp/co/sony/mc/camera/CameraActivity.smali", quiet_popup),
        ]),
    ]
    for apk,_ in jobs:
        if not apk.is_file():
            raise FileNotFoundError(apk)
    if args.check:
        for path in changes:
            print("Planned:", path.relative_to(root))
        print("Source checks passed; APK assembly deferred to normal run.")
        return
    backup.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=backup, prefix="stage-") as td:
        stage = Path(td)
        for apk,targets in jobs:
            staged = stage/apk.name
            shutil.copy2(apk, staged)
            patch_apk.__globals__["TARGETS"] = targets
            patch_apk(staged, stage/(apk.stem+"-temp-backup"))
            if staged.read_bytes() != apk.read_bytes():
                changes[apk] = staged.read_bytes()

        # Back up all changed source and APK files before installation.
        for path in changes:
            temp = path.with_name(path.name+".pdx217-release-tmp")
            if temp.exists():
                raise RuntimeError("Stale temporary file: "+str(temp))
            if path.exists():
                saved = backup/"tree"/path.relative_to(root)
                if saved.exists() and saved.read_bytes() != path.read_bytes():
                    raise RuntimeError("Backup already contains different bytes: "+str(saved))
        for path in changes:
            if path.exists():
                saved = backup/"tree"/path.relative_to(root)
                saved.parent.mkdir(parents=True, exist_ok=True)
                if not saved.exists():
                    shutil.copy2(path,saved)
        for path,data in changes.items():
            path.parent.mkdir(parents=True, exist_ok=True)
            temp = path.with_name(path.name+".pdx217-release-tmp")
            if temp.exists():
                raise RuntimeError("Stale temporary file: "+str(temp))
            temp.write_bytes(data)
            if path.exists():
                shutil.copymode(path,temp)
            temp.replace(path)
            print("Updated:",path.relative_to(root))
    print("Camera release changes installed. No build or ADB changes performed.")
    print("Backups:", backup)

if __name__ == "__main__":
    main()
