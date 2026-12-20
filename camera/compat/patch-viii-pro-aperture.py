#!/usr/bin/env python3
"""Bind PRO-I main-lens iris controls to the existing VIII camera UI."""
# SPDX-License-Identifier: Apache-2.0
import argparse
import os
import re
import shutil
import subprocess
import tempfile
import zipfile
from pathlib import Path

BASE = "jp/co/sony/mc/camera"
SENSOR = f"{BASE}/util/capability/CameraSensorInfo.smali"
APERTURE = f"{BASE}/configuration/parameters/Aperture.smali"
MARK = ":pdx217_aperture_original"

def edit_method(text, name, fn):
    pattern = r"(?ms)^\.method [^\n]*\b" + re.escape(name) + r"\([^\n]*\n.*?^\.end method$"
    matches = list(re.finditer(pattern, text))
    if len(matches) != 1:
        raise RuntimeError(f"Unrecognized VIII method: {name}")
    m = matches[0]
    return text[:m.start()] + fn(m.group()) + text[m.end():]

def replace_once(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError("Unexpected VIII aperture ABI; no output was installed")
    return text.replace(old, new, 1)

def sensor_patch(text):
    def transform(m):
        if MARK in m or ("SMC12BX1" in m and "->getSupportedApertures(" in m):
            return m
        if ".registers 16" not in m:
            raise RuntimeError("CameraSensorInfo register layout changed")
        anchor = f"""    invoke-static {{p1}}, L{BASE}/util/capability/PlatformCapability;->getSensorName(L{BASE}/device/CameraInfo$CameraId;)Ljava/lang/String;

    move-result-object v0
"""
        insert = f"""
    # The PRO-I logical rear advertises three optical positions but its legacy table has one.
    const-string v1, "SMC12BX1"
    invoke-virtual {{v1, v0}}, Ljava/lang/String;->equals(Ljava/lang/Object;)Z
    move-result v1
    if-eqz v1, {MARK}
    const/high16 v1, 0x3f800000
    invoke-static {{p2, v1}}, Ljava/lang/Float;->compare(FF)I
    move-result v1
    if-nez v1, {MARK}
    invoke-static {{p1}}, L{BASE}/util/capability/PlatformCapability;->getSupportedApertures(L{BASE}/device/CameraInfo$CameraId;)Ljava/util/List;
    move-result-object v1
    if-eqz v1, {MARK}
    invoke-interface {{v1}}, Ljava/util/List;->size()I
    move-result v2
    const/4 v3, 0x2
    if-lt v2, v3, {MARK}
    return-object v1
    {MARK}
"""
        return replace_once(m, anchor, anchor + insert)
    return edit_method(text, "getFValueList", transform)

def aperture_patch(text):
    def transform(m):
        if ":pdx217_aperture_nonempty" in m or "->isEmpty()Z" in m:
            return m
        if ".registers 15" not in m:
            raise RuntimeError("Aperture register layout changed")
        anchor = """    invoke-static {p0}, Ljava/util/Arrays;->asList([Ljava/lang/Object;)Ljava/util/List;

    move-result-object p0
"""
        insert = """
    # A fixed or unavailable lens must not index an empty aperture list.
    invoke-interface {p0}, Ljava/util/List;->isEmpty()Z
    move-result p1
    if-eqz p1, :pdx217_aperture_nonempty
    return-object p3
    :pdx217_aperture_nonempty
"""
        return replace_once(m, anchor, anchor + insert)
    return edit_method(text, "getNextAperture", transform)

STATE = f"{BASE}/view/uistate/ApertureUiState.smali"
BINDER = f"{BASE}/view/viewbinder/ProModeCameraStatusBarViewBinder.smali"
FRAGMENT = f"{BASE}/view/fragment/ViewFinderFragment.smali"
SUBMENU = f"{BASE}/databinding/FragmentBasicModeSubmenuBindingImpl.smali"
ACCESS = f"{BASE}/view/viewbinder/ProModeCameraStatusBarViewBinder$onCreate$16$1.smali"
HELPER = f"{BASE}/view/viewbinder/Pdx217ApertureClickBinding.smali"
S = f"L{STATE[:-6]};"
B = f"L{BINDER[:-6]};"
H = f"L{HELPER[:-6]};"
MODEL = f"L{BASE}/view/viewmodel/CameraSettingsModel;"
BINDING = f"L{BASE}/databinding/FragmentProModeCameraStatusBarBinding;"
ROTATION = f"L{BASE}/view/orientation/LayoutOrientation;"
OUTLINE = f"L{BASE}/view/widget/OutlineTextView;"

def state_patch(text):
    def visibility(m):
        if ":pdx217_fixed_lens" in m or ("SIP12BG0" in m and "->getSecond()" in m):
            return m
        head = m.split("\n", 1)[0]
        if ".registers 2" not in m:
            raise RuntimeError("Unexpected aperture visibility ABI")
        return head + f"""
    .registers 5

    # Only the PRO-I main sensor supports a physical iris. The logical camera shares its capabilities.
    if-eqz p0, :pdx217_fixed_lens
    invoke-virtual {{p0}}, Lkotlin/Pair;->getFirst()Ljava/lang/Object;
    move-result-object v0
    check-cast v0, L{BASE}/device/CameraInfo$CameraId;
    if-eqz v0, :pdx217_fixed_lens
    invoke-static {{v0}}, L{BASE}/util/capability/PlatformCapability;->getSensorName(L{BASE}/device/CameraInfo$CameraId;)Ljava/lang/String;
    move-result-object v1
    const-string v2, "SMC12BX1"
    invoke-virtual {{v2, v1}}, Ljava/lang/String;->equals(Ljava/lang/Object;)Z
    move-result v2
    if-eqz v2, :pdx217_physical
    invoke-virtual {{p0}}, Lkotlin/Pair;->getSecond()Ljava/lang/Object;
    move-result-object v2
    check-cast v2, Ljava/lang/Number;
    if-eqz v2, :pdx217_fixed_lens
    invoke-virtual {{v2}}, Ljava/lang/Number;->floatValue()F
    move-result v2
    const/high16 v3, 0x3f800000
    invoke-static {{v2, v3}}, Ljava/lang/Float;->compare(FF)I
    move-result v2
    if-nez v2, :pdx217_fixed_lens
    goto :pdx217_check_apertures
    :pdx217_physical
    const-string v2, "SIP12BG0"
    invoke-virtual {{v2, v1}}, Ljava/lang/String;->equals(Ljava/lang/Object;)Z
    move-result v2
    if-eqz v2, :pdx217_fixed_lens
    :pdx217_check_apertures
    invoke-static {{v0}}, L{BASE}/util/capability/PlatformCapability;->getSupportedApertures(L{BASE}/device/CameraInfo$CameraId;)Ljava/util/List;
    move-result-object v0
    if-eqz v0, :pdx217_fixed_lens
    invoke-interface {{v0}}, Ljava/util/List;->size()I
    move-result v0
    const/4 v1, 0x1
    if-le v0, v1, :pdx217_fixed_lens
    return v1
    :pdx217_fixed_lens
    const/4 v0, 0x0
    return v0
.end method"""
    text = edit_method(text, "apertureSwitchable$lambda$2", visibility)
    def guard(m):
        if ":pdx217_aperture_ready" in m or "->apertureSwitchable$lambda$2(" in m:
            return m
        anchor = "    .registers 10\n"
        insert = f"""
    # Recheck the current lens and readiness at click time.
    iget-object v0, p0, {S}->cameraSettingsModel:{MODEL}
    invoke-virtual {{v0}}, {MODEL}->getLens()Landroidx/lifecycle/LiveData;
    move-result-object v0
    invoke-virtual {{v0}}, Landroidx/lifecycle/LiveData;->getValue()Ljava/lang/Object;
    move-result-object v0
    check-cast v0, Lkotlin/Pair;
    invoke-static {{v0}}, {S}->apertureSwitchable$lambda$2(Lkotlin/Pair;)Z
    move-result v0
    if-eqz v0, :pdx217_aperture_block
    invoke-virtual {{p0}}, {S}->isApertureClickable()Landroidx/lifecycle/LiveData;
    move-result-object v0
    invoke-virtual {{v0}}, Landroidx/lifecycle/LiveData;->getValue()Ljava/lang/Object;
    move-result-object v0
    sget-object v1, Ljava/lang/Boolean;->TRUE:Ljava/lang/Boolean;
    invoke-virtual {{v1, v0}}, Ljava/lang/Boolean;->equals(Ljava/lang/Object;)Z
    move-result v0
    if-nez v0, :pdx217_aperture_ready
    :pdx217_aperture_block
    return-void
    :pdx217_aperture_ready
"""
        return replace_once(m, anchor, anchor + insert)
    return edit_method(text, "switchAperture", guard)

def binder_patch(text):
    if "->pdx217ApertureState:" in text:
        return text
    anchor = "# instance fields\n"
    text = replace_once(text, anchor, anchor + f".field private pdx217ApertureState:{S}\n\n")
    anchor = f"    invoke-virtual {{p1, v0}}, {OUTLINE}->setAccessibilityDelegate(Landroid/view/View$AccessibilityDelegate;)V\n"
    insert = f"""
    # Use the existing F-number view in both orientations and Pro modes.
    iget-object v0, p0, {B}->pdx217ApertureState:{S}
    iget-object v1, p0, {B}->lifecycleOwner:Landroidx/lifecycle/LifecycleOwner;
    invoke-static {{p1, v0, v1}}, {H}->attach(Landroid/widget/TextView;{S}Landroidx/lifecycle/LifecycleOwner;)V
"""
    text = edit_method(text, "onCreate", lambda m: replace_once(m, anchor, anchor + insert))
    return text + f"""
.method public final pdx217SetApertureState({S})V
    .registers 2
    iput-object p1, p0, {B}->pdx217ApertureState:{S}
    return-void
.end method
"""

def fragment_patch(text):
    if "->pdx217SetApertureState(" in text:
        return text
    pattern = r"(?m)^    invoke-direct/range \{v12 \.\. v20\}, " + re.escape(B) + r"-><init>\([^\n]+\)V$"
    matches = list(re.finditer(pattern, text))
    if len(matches) != 1:
        raise RuntimeError("Unexpected Pro status binder call")
    pos = matches[0].end()
    if "\n\n    const v6, 0x7f0904b2" not in text[pos:pos+80]:
        raise RuntimeError("Pro status binder register layout changed")
    return text[:pos] + f"""
    invoke-virtual {{v2}}, L{BASE}/view/viewmodel/CameraViewModel;->getApertureUiState(){S}
    move-result-object v6
    invoke-virtual {{v12, v6}}, {B}->pdx217SetApertureState({S})V
""" + text[pos:]

def submenu_patch(text):
    if "# Rotate the existing aperture button" in text or "->apertureButton:Landroid/widget/Button;" in text:
        return text
    anchor = f"""    iget-object v2, v1, L{BASE}/databinding/FragmentBasicModeSubmenuBindingImpl;->quickSettingButton:Landroid/widget/ImageButton;

    invoke-static {{v2, v12}}, L{BASE}/view/viewbinder/BindingAdapters;->setOrientation(Landroid/view/View;{ROTATION})V
"""
    insert = f"""
    # Rotate the existing aperture button with the other submenu controls.
    iget-object v2, v1, L{BASE}/databinding/FragmentBasicModeSubmenuBindingImpl;->aperture:L{BASE}/databinding/FragmentBasicModeViewApertureBinding;
    iget-object v2, v2, L{BASE}/databinding/FragmentBasicModeViewApertureBinding;->apertureButton:Landroid/widget/Button;
    invoke-static {{v2, v12}}, L{BASE}/view/viewbinder/BindingAdapters;->setOrientation(Landroid/view/View;{ROTATION})V
"""
    return edit_method(text, "executeBindings", lambda m: replace_once(m, anchor, anchor + insert))

def access_patch(text):
    if ":pdx217_aperture_readonly" in text or "->isClickable()Z" in text:
        return text
    anchor = "    invoke-super {p0, p1, p2}, Landroid/view/View$AccessibilityDelegate;->onInitializeAccessibilityNodeInfo(Landroid/view/View;Landroid/view/accessibility/AccessibilityNodeInfo;)V\n"
    insert = """
    invoke-virtual {p1}, Landroid/view/View;->isClickable()Z
    move-result v0
    if-eqz v0, :pdx217_aperture_readonly
    const-string v0, "android.widget.Button"
    invoke-virtual {p2, v0}, Landroid/view/accessibility/AccessibilityNodeInfo;->setClassName(Ljava/lang/CharSequence;)V
    return-void
    :pdx217_aperture_readonly
"""
    return edit_method(text, "onInitializeAccessibilityNodeInfo", lambda m: replace_once(m, anchor, anchor + insert))

HELPER_CODE = f"""# SPDX-License-Identifier: Apache-2.0
.class public final {H}
.super Ljava/lang/Object;
.implements Landroid/view/View$OnClickListener;
.implements Landroidx/lifecycle/Observer;

.field private final view:Landroid/widget/TextView;
.field private final state:{S}

.method private constructor <init>(Landroid/widget/TextView;{S})V
    .registers 3
    invoke-direct {{p0}}, Ljava/lang/Object;-><init>()V
    iput-object p1, p0, {H}->view:Landroid/widget/TextView;
    iput-object p2, p0, {H}->state:{S}
    return-void
.end method

.method public static attach(Landroid/widget/TextView;{S}Landroidx/lifecycle/LifecycleOwner;)V
    .registers 5
    if-eqz p1, :done
    if-eqz p2, :done
    new-instance v0, {H}
    invoke-direct {{v0, p0, p1}}, {H}-><init>(Landroid/widget/TextView;{S})V
    invoke-virtual {{p0, v0}}, Landroid/view/View;->setOnClickListener(Landroid/view/View$OnClickListener;)V
    invoke-virtual {{p1}}, {S}->getApertureSwitchable()Landroidx/lifecycle/LiveData;
    move-result-object v1
    invoke-virtual {{v1, p2, v0}}, Landroidx/lifecycle/LiveData;->observe(Landroidx/lifecycle/LifecycleOwner;Landroidx/lifecycle/Observer;)V
    invoke-virtual {{p1}}, {S}->isApertureClickable()Landroidx/lifecycle/LiveData;
    move-result-object v1
    invoke-virtual {{v1, p2, v0}}, Landroidx/lifecycle/LiveData;->observe(Landroidx/lifecycle/LifecycleOwner;Landroidx/lifecycle/Observer;)V
    invoke-direct {{v0}}, {H}->refresh()V
    :done
    return-void
.end method

.method private refresh()V
    .registers 6
    iget-object v0, p0, {H}->state:{S}
    invoke-virtual {{v0}}, {S}->getApertureSwitchable()Landroidx/lifecycle/LiveData;
    move-result-object v1
    invoke-virtual {{v1}}, Landroidx/lifecycle/LiveData;->getValue()Ljava/lang/Object;
    move-result-object v1
    sget-object v2, Ljava/lang/Boolean;->TRUE:Ljava/lang/Boolean;
    invoke-virtual {{v2, v1}}, Ljava/lang/Boolean;->equals(Ljava/lang/Object;)Z
    move-result v1
    invoke-virtual {{v0}}, {S}->isApertureClickable()Landroidx/lifecycle/LiveData;
    move-result-object v0
    invoke-virtual {{v0}}, Landroidx/lifecycle/LiveData;->getValue()Ljava/lang/Object;
    move-result-object v0
    invoke-virtual {{v2, v0}}, Ljava/lang/Boolean;->equals(Ljava/lang/Object;)Z
    move-result v0
    and-int v0, v0, v1
    iget-object v2, p0, {H}->view:Landroid/widget/TextView;
    invoke-virtual {{v2, v0}}, Landroid/view/View;->setClickable(Z)V
    invoke-virtual {{v2, v0}}, Landroid/view/View;->setFocusable(Z)V
    invoke-virtual {{v2}}, Landroid/widget/TextView;->getPaintFlags()I
    move-result v3
    if-eqz v1, :readonly
    or-int/lit8 v3, v3, 0x8
    goto :apply
    :readonly
    and-int/lit8 v3, v3, -0x9
    :apply
    invoke-virtual {{v2, v3}}, Landroid/widget/TextView;->setPaintFlags(I)V
    return-void
.end method

.method public onChanged(Ljava/lang/Object;)V
    .registers 2
    invoke-direct {{p0}}, {H}->refresh()V
    return-void
.end method

.method public onClick(Landroid/view/View;)V
    .registers 3
    iget-object v0, p0, {H}->view:Landroid/widget/TextView;
    invoke-virtual {{v0}}, Landroid/view/View;->isClickable()Z
    move-result v0
    if-eqz v0, :done
    iget-object v0, p0, {H}->state:{S}
    invoke-virtual {{v0}}, {S}->switchAperture()V
    :done
    return-void
.end method
"""

TARGETS = [(SENSOR, sensor_patch), (APERTURE, aperture_patch), (STATE, state_patch),
           (BINDER, binder_patch), (FRAGMENT, fragment_patch), (SUBMENU, submenu_patch),
           (ACCESS, access_patch)]

def patch_tree(root, targets):
    edits = {}
    found = set()
    for path, transform in targets:
        f = root / path
        if not f.is_file():
            continue
        found.add(path)
        old = f.read_text()
        new = transform(old)
        if new != old:
            edits[f] = new
    if BINDER in found:
        f = root / HELPER
        if f.exists():
            if f.read_text() != HELPER_CODE:
                # Baksmali canonicalizes the generated source; check its required ABI instead.
                old = f.read_text()
                if not all(x in old for x in (".class public final " + H, "->switchAperture()V", "->refresh()V", "->getApertureSwitchable()")):
                    raise RuntimeError("Unexpected aperture helper class")
        else:
            edits[f] = HELPER_CODE
    for f, contents in edits.items():
        f.write_text(contents)
    return found, bool(edits)

def run(tool, *args):
    subprocess.run(["java", "-cp", "/usr/share/java/*", f"org.jf.{tool}.Main",
                    *map(str, args)], check=True)

def patch_apk(apk, backup_dir):
    if not apk.is_file():
        raise FileNotFoundError(apk)
    backup_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=apk.parent) as temp:
        temp = Path(temp)
        with zipfile.ZipFile(apk) as src:
            changed = {}
            found = set()
            for name in src.namelist():
                if not re.fullmatch(r"classes(?:\d+)?\.dex", name):
                    continue
                data = src.read(name)
                targets = TARGETS
                targets = [(path, fn) for path, fn in targets
                           if ("L" + path[:-6] + ";").encode() in data]
                if not targets:
                    continue
                dex = temp / name
                dex.write_bytes(data)
                smali = temp / (name + "-smali")
                run("baksmali", "disassemble", dex, "-o", smali)
                present, modified = patch_tree(smali, targets)
                if present & found:
                    raise RuntimeError("Duplicate target class")
                found.update(present)
                if modified:
                    rebuilt = temp / (name + ".new")
                    run("smali", "assemble", smali, "-o", rebuilt)
                    changed[name] = rebuilt.read_bytes()
            if found != {path for path, _ in TARGETS}:
                raise RuntimeError("Required VIII classes absent; APK unchanged")
            if not changed:
                print("Already patched; no changes")
                return
            output = temp / apk.name
            with zipfile.ZipFile(output, "w") as dst:
                for item in src.infolist():
                    if re.fullmatch(r"META-INF/(MANIFEST\.MF|.*\.(SF|RSA|DSA|EC))", item.filename, re.I):
                        continue
                    dst.writestr(item, changed.get(item.filename, src.read(item)))
        with zipfile.ZipFile(output) as check:
            if check.testzip() is not None:
                raise RuntimeError("Invalid rebuilt APK")
        backup = backup_dir / (apk.name + ".before-pro-aperture")
        if backup.exists():
            raise RuntimeError(f"Backup already exists: {backup}; APK unchanged")
        shutil.copy2(apk, backup)
        os.replace(output, apk)
        print(f"Patched {apk}; backup: {backup}")

def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--apk", type=Path, default=Path("vendor/sony/pdx217/camera/Pdx217SonyCamera.compat.apk"))
    cli.add_argument("--backup-dir", type=Path)
    cli.add_argument("--smali-dir", type=Path, help="Patch an extracted dex tree for development")
    args = cli.parse_args()
    if args.smali_dir:
        root = args.smali_dir.resolve()
        if not all((root / p).is_file() for p, _ in TARGETS):
            raise RuntimeError("Required VIII classes absent; source unchanged")
        found, changed = patch_tree(root, TARGETS)
        print("Source patched" if changed else "Source already patched", len(found), "classes")
        return
    if args.backup_dir is None:
        cli.error("--backup-dir is required for APK patching")
    patch_apk(args.apk.resolve(), args.backup_dir.resolve())

if __name__ == "__main__":
    main()
