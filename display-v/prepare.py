#!/usr/bin/env python3
import argparse
import contextlib
import copy
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET
import zipfile

from audit_support import mounted, properties, PROI, V
from dex_report import inspect

HERE = Path(__file__).resolve().parent
DONOR = json.loads((HERE / "donor.json").read_text())
BOOST = "com/sonymobile/displaybooster/"
GAMUT = "com/sonymobile/colorgamut/settings/SettingsAvailability"
BLOCK = re.compile(r"(?ms)^\.method ([^\n]+)\n.*?^\.end method")
SIGNATURE = re.compile(r"META-INF/(MANIFEST\.MF|.*\.(SF|RSA|DSA|EC))", re.I)

def sha(data):
    return hashlib.sha256(data).hexdigest()

def run(*args):
    subprocess.run(list(map(str, args)), check=True)

def smali(tool, *args):
    if shutil.which(tool):
        run(tool, *args)
    else:
        run("java", "-cp", "/usr/share/java/*", f"org.jf.{tool}.Main", *args)

def get(mounts, name):
    part, rel = name.split("/", 1)
    path = mounts[part] / rel
    if not path.is_file() or path.is_symlink():
        raise RuntimeError(f"Missing regular stock file: {name}")
    return path

def checked_apk(src, out, hashes):
    shutil.copyfile(src, out)
    with zipfile.ZipFile(out) as z:
        for name, expected in hashes.items():
            if sha(z.read(name)) != expected:
                raise RuntimeError(f"Unexpected donor {src.name}: {name}")
        bad = z.testzip()
        if bad:
            raise RuntimeError(f"Invalid {src.name}: {bad}")

class LinkageFilter:
    def __init__(self, stream):
        self.stream = stream
        self.pending = ""
        self.owner = ""
        self.method = ""
        self.emitted = None

    def write(self, text):
        self.pending += text
        while "\n" in self.pending:
            line, self.pending = self.pending.split("\n", 1)
            if line.startswith("CLASS "):
                self.owner, self.method = line, ""
            elif line.startswith("METHOD "):
                self.method = line
            elif re.search(r"(?i)white.?balance|whitepoint|colorbalance|pccmatrix|swiqi|xrfm|set_wb|set_color_mode|set_sspp", line):
                key = (self.owner, self.method)
                if key != self.emitted:
                    self.stream.write("\n".join(key) + "\n")
                    self.emitted = key
                self.stream.write(line + "\n")
        return len(text)

def report_dex(path, out):
    with zipfile.ZipFile(path) as z, out.open("w") as f, contextlib.redirect_stdout(f):
        for name in z.namelist():
            if re.fullmatch(r"classes\d*\.dex", name):
                print("DEX", name)
                if "Settings.apk" in path.name:
                    pattern = r"(?i)(white.?balance|whitepoint|colorbalance|pccmatrix|swiqi|xrfm)"
                else:
                    pattern = r"."
                data = z.read(name)
                inspect(data, pattern, ".", 1)
                if "Settings.apk" in path.name:
                    print("ADDITIONAL SONY DISPLAY CALL SITES")
                    with contextlib.redirect_stdout(LinkageFilter(f)):
                        inspect(data, r"(?i)^L(?:com/sonymobile/|com/sonyericsson/|jp/co/sony/|com/android/settings/display/)", ".", 1)

def collect(stock, out):
    out.mkdir(parents=True, exist_ok=True)
    for label, spec, images in (
        ("proi", PROI, stock / "pdx217_logical"),
        ("v", V, stock / "v-67.2.A.3.178" / "logical"),
    ):
        dst = out / label
        dst.mkdir()
        with mounted(images, stock) as mounts:
            properties(mounts, dst, spec, False)
            identity = json.loads((dst / "identity.json").read_text())
            if identity["system_sdk"] != ("35" if label == "v" else "33"):
                raise RuntimeError(f"Unexpected system SDK: {identity}")
            if label == "v":
                for name, data in DONOR.items():
                    checked_apk(get(mounts, data["path"]), dst / name, data["entries"])
            paths = (
                ["system_ext/app/SwiqiSystemService/SwiqiSystemService.apk"] if label == "proi" else [
                    "product/priv-app/SwiqiSystemService/SwiqiSystemService.apk",
                    "system_ext/framework/com.sonymobile.swiqisystemlib.jar",
                    "system_ext/etc/permissions/com.sonymobile.swiqisystemlib.xml",
                    "product/etc/permissions/com.sonymobile.swiqisystemservice.xml",
                ]
            )
            paths += ["system_ext/framework/com.sonymobile.sysuiextension_impl.jar",
                      "system_ext/etc/permissions/com.sonymobile.sysuiextension.xml"]
            for name in paths:
                path = get(mounts, name)
                shutil.copyfile(path, dst / path.name)
            for name in ("system_ext/app/SemcSettings/SemcSettings.apk",
                         "system_ext/priv-app/Settings/Settings.apk"):
                path = get(mounts, name)
                report_dex(path, dst / (path.name + ".txt"))
    print("Verified stock identities; collected only selected apps and linkage data.", flush=True)

def patch_class(path, relative, expected):
    value = path.read_text()
    seen = set()
    def convert(match):
        header = match.group(1)
        signature = header.split()[-1]
        if signature not in expected:
            return match.group()
        if signature in seen:
            raise RuntimeError(f"Repeated method: {relative} {signature}")
        seen.add(signature)
        if signature.startswith("<init>"):
            if ".super Ljava/lang/Object;" not in value:
                raise RuntimeError(f"Unexpected superclass: {relative}")
            if relative.endswith("/RootTaskHelper"):
                code = (".locals 1\n"
                        "    invoke-direct {p0}, Ljava/lang/Object;-><init>()V\n"
                        "    invoke-static {}, Ljava/util/Optional;->empty()Ljava/util/Optional;\n"
                        "    move-result-object v0\n"
                        "    iput-object v0, p0, Lcom/sonymobile/displaybooster/utils/RootTaskHelper;->mSplitScreen:Ljava/util/Optional;\n"
                        "    return-void")
            else:
                code = ".locals 0\n    invoke-direct {p0}, Ljava/lang/Object;-><init>()V\n    return-void"
        elif signature.endswith(")V"):
            code = ".locals 0\n    return-void"
        elif signature.endswith((")Z", ")I")):
            code = ".locals 1\n    const/4 v0, 0x0\n    return v0"
        else:
            raise RuntimeError(f"Unreviewed return type: {relative} {signature}")
        return ".method " + header + "\n    " + code + "\n.end method"
    new = BLOCK.sub(convert, value)
    if set(expected) != seen:
        raise RuntimeError(f"{relative}: absent methods {set(expected) - seen}")
    path.write_text(new)

def patch_apk(src, dst, targets, work):
    seen = set()
    changes = {}
    with zipfile.ZipFile(src) as original:
        for name in original.namelist():
            if not re.fullmatch(r"classes\d*\.dex", name):
                continue
            data = original.read(name)
            possible = {key: methods for key, methods in targets.items()
                        if ("L" + key + ";").encode() in data}
            if not possible:
                continue
            dex = work / name
            dex.write_bytes(data)
            tree = work / (name + ".smali")
            smali("baksmali", "disassemble", dex, "-o", tree)
            count = 0
            for key, methods in possible.items():
                path = tree / (key + ".smali")
                if not path.is_file():
                    continue
                if key in seen:
                    raise RuntimeError(f"Duplicate class: {key}")
                patch_class(path, key, methods)
                seen.add(key)
                count += 1
            if count:
                rebuilt = work / (name + ".rebuilt")
                smali("smali", "assemble", tree, "-o", rebuilt)
                changes[name] = rebuilt.read_bytes()
        if seen != set(targets):
            raise RuntimeError(f"Missing classes: {set(targets) - seen}")
        with zipfile.ZipFile(dst, "w") as result:
            for item in original.infolist():
                if not SIGNATURE.fullmatch(item.filename):
                    result.writestr(copy.copy(item), changes[item.filename] if item.filename in changes else original.read(item))
        with zipfile.ZipFile(dst) as result:
            if result.testzip():
                raise RuntimeError(f"Bad output APK: {dst}")
            for name in result.namelist():
                if name not in changes and result.read(name) != original.read(name):
                    raise RuntimeError(f"Unexpected resource modification: {name}")
    print(f"Prepared {dst.name}: {len(seen)} reviewed classes; resources retained.")

def stage(root, out, sources):
    dev = root / "device/sony/pdx217"
    vendor = root / "vendor/sony/pdx217"
    if not (dev / "device.mk").is_file() or not (vendor / "Android.bp").is_file():
        raise RuntimeError("Run against the existing YAAP pdx217 checkout")
    v = sources / "v"
    with tempfile.TemporaryDirectory(prefix="display-build-", dir=out) as temp:
        temp = Path(temp)
        vendor_stage = temp / "vendor"
        device_stage = temp / "device"
        vendor_stage.mkdir()
        shutil.copytree(HERE / "overlay", device_stage / "overlay")
        for name in ("prepare.py", "donor.json", "targets.json", "README.md", "audit_support.py", "dex_report.py", "vendor.Android.bp.pending", "display-v.mk.pending"):
            shutil.copyfile(HERE / name, device_stage / name)
        targets = json.loads((HERE / "targets.json").read_text())
        for name in ("DisplayBooster.apk", "SomcColorGamut.apk"):
            work = temp / name
            work.mkdir()
            patch_apk(v / name, vendor_stage / name.replace(".apk", ".compat.apk"), targets[name], work)
        shutil.copyfile(v / "DisplayModeProvider.apk", vendor_stage / "DisplayModeProvider.apk")
        for name in ("com.sonymobile.sysuiextension_impl.jar", "com.sonymobile.sysuiextension.xml"):
            shutil.copyfile(v / name, vendor_stage / name)
        shutil.copyfile(HERE / "vendor.Android.bp.pending", vendor_stage / "Android.bp.pending")
        shutil.copyfile(HERE / "display-v.mk.pending", device_stage / "display-v.mk.pending")
        manifest = {p.name: sha(p.read_bytes()) for p in vendor_stage.iterdir() if p.is_file()}
        (device_stage / "prepared-sha256.json").write_text(json.dumps(manifest, indent=2) + "\n")
        destinations = [(device_stage, dev / "display-v"), (vendor_stage, vendor / "display-v")]
        for src, dest in destinations:
            if dest.exists():
                raise RuntimeError(f"Will not overwrite existing directory: {dest}")
        installed = []
        try:
            for src, dest in destinations:
                shutil.copytree(src, dest)
                installed.append(dest)
        except Exception:
            for dest in installed:
                shutil.rmtree(dest)
            raise
    print("Prepared device/vendor display-v directories. Android.bp and product inclusion remain pending.")

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--stock", type=Path, required=True)
    parser.add_argument("--yaap", type=Path, default=Path.cwd())
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--collect", type=Path)
    args = parser.parse_args()
    stock = args.stock.resolve()
    out = args.out.resolve()
    if args.collect:
        collect(stock, args.collect.resolve())
        return
    root = args.yaap.resolve()
    if not (root / "device/sony/pdx217/device.mk").is_file():
        raise RuntimeError("Invalid YAAP directory")
    out.parent.mkdir(parents=True, exist_ok=True)
    stage_dest = [root / p / "sony/pdx217/display-v" for p in ("device", "vendor")]
    if any(p.exists() for p in stage_dest):
        raise RuntimeError("A display-v stage already exists; refusing to overwrite")
    with tempfile.TemporaryDirectory(prefix="pdx217-display-v-", dir=out.parent) as tmp:
        tmp = Path(tmp)
        sources = tmp / "sources"
        sources.mkdir()
        try:
            run("sudo", "python3", HERE / "prepare.py", "--stock", stock,
                "--out", out, "--collect", sources)
        finally:
            run("sudo", "chown", "-R", f"{os.getuid()}:{os.getgid()}", sources)
        with zipfile.ZipFile(out, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as z:
            for p in sorted(sources.rglob("*")):
                if p.is_file() and p.name not in DONOR:
                    z.write(p, p.relative_to(sources))
        print(f"Linkage report: {out} ({out.stat().st_size / 1024 / 1024:.2f} MiB)")
        stage(root, tmp, sources)

if __name__ == "__main__":
    main()
