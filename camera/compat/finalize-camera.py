#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Prepare the PDX217 camera release without building or changing the phone."""
import argparse
import re
import runpy
import shutil
from pathlib import Path

ACTIVITY = "jp/co/sony/mc/camera/CameraActivity.smali"
TESTS = r"(?:pdx217_(?:hlg|hdr|tp10)_probe|Pdx217(?:HlgRecord|JpegR)Test)"


def quiet_zoom_popup(text):
    pattern = r"(?ms)^\.method private validateZoomCapability\(\)V\n.*?^\.end method$"
    matches = list(re.finditer(pattern, text))
    if len(matches) != 1:
        raise RuntimeError("VIII zoom validation method not found")
    m = matches[0]
    body = m.group()
    if '"Pdx217ZoomValidation"' in body and "Landroid/app/AlertDialog;->show()V" not in body:
        return text
    if '"[DEBUG]Zoom capability validation"' not in body:
        raise RuntimeError("Unknown VIII debug popup")
    block = r"(?ms)^    new-instance v3, Landroid/app/AlertDialog\$Builder;\n.*?^    invoke-virtual \{p0\}, Landroid/app/AlertDialog;->show\(\)V$"
    replacement = """    invoke-virtual {v2}, Ljava/lang/StringBuilder;->toString()Ljava/lang/String;
    move-result-object v2
    const-string v3, "Pdx217ZoomValidation"
    invoke-static {v3, v2}, Landroid/util/Log;->w(Ljava/lang/String;Ljava/lang/String;)I"""
    body, count = re.subn(block, replacement, body)
    if count != 1:
        raise RuntimeError("Unknown VIII popup register layout")
    return text[:m.start()] + body + text[m.end():]


def make_cleanup(text):
    # Leave the test modules available only for explicit development builds.
    return re.sub(r"(?m)^PRODUCT_PACKAGES(?:_DEBUG|_ENG)?[ \t]*\+=[ \t]*" + TESTS + r"[ \t]*\n", "", text)


def bp_cleanup(text):
    # The converter does not execute the standalone probe.
    return re.sub(r'(?m)^[ \t]*required:[ \t]*\["pdx217_tp10_probe"\],[ \t]*\n', "", text)


def aperture_override(text):
    modules = list(re.finditer(r'(?ms)^android_app_import\s*\{.*?^\}', text))
    selected = [m for m in modules if re.search(r'\bname:\s*"Pdx217SonyCamera"\s*,', m.group())]
    if not selected:
        return None
    if len(selected) != 1:
        raise RuntimeError("Duplicate VIII import")
    m = selected[0]
    module = m.group()
    overrides = re.search(r'(?s)\boverrides\s*:\s*\[(.*?)\]', module)
    if overrides:
        if re.search(r'"Aperture"', overrides.group(1)):
            return text
        inner = overrides.group(1).rstrip()
        sep = "" if not inner or inner.endswith(",") else ","
        module = module[:overrides.start(1)] + inner + sep + ' "Aperture",' + module[overrides.end(1):]
    else:
        module = re.sub(r'(?m)^([ \t]*)name:\s*"Pdx217SonyCamera"\s*,[ \t]*$', r'\g<0>\n\1overrides: ["Aperture"],', module, count=1)
        if '"Aperture"' not in module:
            raise RuntimeError("Cannot insert app override")
    return text[:m.start()] + module + text[m.end():]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--root", type=Path, default=Path.cwd())
    p.add_argument("--backup-dir", type=Path, required=True)
    args = p.parse_args()
    root = args.root.resolve()
    backup = args.backup_dir.resolve()
    device = root / "device/sony/pdx217/camera"
    vendor = root / "vendor/sony/pdx217"
    apk = vendor / "camera/Pdx217SonyCamera.compat.apk"
    previous = device / "compat/patch-viii-pro-aperture.py"
    if not apk.is_file() or not previous.is_file():
        raise RuntimeError("Current VIII APK or aperture patch script missing")
    mk, bp = device/"camera.mk", device/"compat/Android.bp"
    changes = {mk: make_cleanup(mk.read_text()), bp: bp_cleanup(bp.read_text())}
    hits = []
    for path in vendor.rglob("Android.bp"):
        original = path.read_text()
        result = aperture_override(original)
        if result is not None:
            hits.append(path)
            changes[path] = result
    if len(hits) != 1:
        raise RuntimeError(f"Expected one VIII import; got {hits}")
    # Inspect the actual tree before assuming a Soong property is supported.
    app_import_go = root/"build/soong/java/app_import.go"
    if not app_import_go.is_file() or not re.search(r"\bOverrides\s+\[\]string", app_import_go.read_text()):
        raise RuntimeError("Cannot verify app-import overrides in the local Soong source")
    for path, content in list(changes.items()):
        if path.read_text() == content:
            del changes[path]
        else:
            b = backup/"tree"/path.relative_to(root)
            if b.exists() and b.read_bytes() != path.read_bytes():
                raise RuntimeError(f"Existing backup differs: {b}")
    # Reuse the previous validated DEX edit and atomic replacement routine.
    ns = runpy.run_path(str(previous))
    patch_apk = ns["patch_apk"]
    patch_apk.__globals__["TARGETS"] = [(ACTIVITY, quiet_zoom_popup)]
    patch_apk(apk, backup/"viii-debug")
    for path, content in changes.items():
        b = backup/"tree"/path.relative_to(root)
        b.parent.mkdir(parents=True, exist_ok=True)
        if not b.exists():
            shutil.copy2(path,b)
        path.write_text(content)
        print("Updated", path.relative_to(root))
    print("No build or ADB changes performed.")


if __name__ == "__main__":
    main()
