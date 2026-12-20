#!/usr/bin/env python3
"""Apply only the PDX217 aperture compatibility fallback to an existing VIII APK."""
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
        if MARK in m:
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
        if ":pdx217_aperture_nonempty" in m:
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
                targets = [(SENSOR, sensor_patch), (APERTURE, aperture_patch)]
                targets = [(path, fn) for path, fn in targets
                           if ("L" + path[:-6] + ";").encode() in data]
                if not targets:
                    continue
                dex = temp / name
                dex.write_bytes(data)
                smali = temp / (name + "-smali")
                run("baksmali", "disassemble", dex, "-o", smali)
                modified = False
                for path, fn in targets:
                    f = smali / path
                    if not f.is_file():
                        continue
                    if path in found:
                        raise RuntimeError("Duplicate target class")
                    found.add(path)
                    old = f.read_text()
                    new = fn(old)
                    if new != old:
                        f.write_text(new)
                        modified = True
                if modified:
                    rebuilt = temp / (name + ".new")
                    run("smali", "assemble", smali, "-o", rebuilt)
                    changed[name] = rebuilt.read_bytes()
            if found != {SENSOR, APERTURE}:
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
        backup = backup_dir / (apk.name + ".before-aperture")
        if backup.exists():
            raise RuntimeError(f"Backup already exists: {backup}; APK unchanged")
        shutil.copy2(apk, backup)
        os.replace(output, apk)
        print(f"Patched {apk}; backup: {backup}")

def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--apk", type=Path, default=Path("vendor/sony/pdx217/camera/Pdx217SonyCamera.compat.apk"))
    cli.add_argument("--backup-dir", type=Path, required=True)
    args = cli.parse_args()
    patch_apk(args.apk.resolve(), args.backup_dir.resolve())

if __name__ == "__main__":
    main()
