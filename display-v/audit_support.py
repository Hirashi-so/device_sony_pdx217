#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Read-only comparison of PRO-I and Xperia 1 V display stacks."""
import argparse
import contextlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import zipfile

PARTS = ("vendor", "odm", "system", "system_ext", "product")
REQUIRED = ("vendor", "system", "system_ext", "product")
PROI = ("pdx217", "XQ-BE72", "61.2.F.0.256", "4BA8")
V = ("pdx234", "XQ-DQ72", "67.2.A.3.178", "25B1")
FEATURE = re.compile(
    r"display|creator.?mode|picture.?quality|image.?quality|white.?balance|"
    r"x.?reality|video.?enhanc|bravia|srem|svi|qdcm|snapdragon.?color|"
    r"colormgr|color.?mode|color.?management|color.?calib|color.?temperature|"
    r"hdr|tone.?map|refresh.?rate|high.?refresh|screen.?resolution|"
    r"screen.?mode|display.?booster|panel.?mode|sunlight.?enhanc|"
    r"livedisplay|picture.?adjust|screen.?color|display.?quality|"
    r"motion.?blur|motion.?enhanc|touch.?sampling", re.I)
SONY = re.compile(r"sony|somc|semc|xperia", re.I)
NATIVE = re.compile(
    r"display|composer|gralloc|(^|[-_.])sdm|qdcm|color|hdr|tonemap|"
    r"libpp|libdisp|pqservice|xreality|srem|svi|bravia|"
    r"libdpps|libqseed|librcmask|panel|libsurfaceflinger|libui\.so|"
    r"libgui\.so", re.I)
KEY = re.compile(
    r"creator.?mode|x.?reality|video.?image.?enhanc|image.?quality|"
    r"picture.?quality|white.?balance|com[./](?:sony|sonymobile|sonyericsson)"
    r"[^\s;]{0,100}(?:display|color|hdr|screenmode)|"
    r"(?:vendor[./](?:semc|sony)[./]hardware[./]display)|"
    r"color.?mode|display.?booster|screen.?resolution|"
    r"high.?refresh.?rate|sunlight.?enhanc|display.?quality|"
    r"screen.?color|motion.?blur|livedisplay", re.I)
GIB = 1024 ** 3


def run(args, check=True, timeout=None):
    return subprocess.run([str(x) for x in args], check=check,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, errors="replace", timeout=timeout).stdout


def write(path, content):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8")


def file_copy(source, dest):
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, dest)


def regular_files(root):
    for base, dirs, names in os.walk(root, followlinks=False):
        dirs[:] = sorted(d for d in dirs if d != "lost+found")
        for name in sorted(names):
            p = Path(base) / name
            if p.is_file() and not p.is_symlink():
                yield p


def required_images(path):
    return all((path / (p + "_a.img")).is_file()
               and (path / (p + "_a.img")).stat().st_size > 4096 for p in REQUIRED)


def known_decoder(stock, helper):
    choices = [stock / "viii-73.1.A.2.100/sinunpack/simg2img",
               helper.parent / "pdx217-oem-20261213-124613/sinunpack/simg2img"]
    choices += list(helper.parent.glob("pdx217-oem-*/sinunpack/simg2img"))
    for p in choices:
        src = p.parent / "sparse_read.c"
        if p.is_file() and os.access(p, os.X_OK) and src.is_file():
            if "CHUNK_TYPE_LZ4" in src.read_text(errors="replace"):
                return p.resolve()
    raise RuntimeError("Previously used Sony LZ4 simg2img not found; no generic decoder will be used.")


def estimate_super(sin):
    max_raw = 0
    chunks = 0
    with tarfile.open(sin, "r:*") as archive:
        for member in archive.getmembers():
            if not member.isfile() or not re.fullmatch(r"super\.\d+", Path(member.name).name):
                continue
            with archive.extractfile(member) as f:
                hdr = f.read(28)
            magic, major, minor, fhs, chs, block, total, count, crc = struct.unpack("<I4H4I", hdr)
            if magic != 0xED26FF3A or block == 0 or total == 0:
                raise RuntimeError(f"Invalid Sony sparse header: {member.name}")
            max_raw = max(max_raw, block * total)
            chunks += member.size
    if not max_raw:
        raise RuntimeError(f"No sparse super chunks in {sin}")
    return max_raw, chunks


def prepare_images(stock, spec, yaap, helper, work, explicit=None):
    device, model, version, suffix = spec
    if explicit:
        if not required_images(explicit):
            raise RuntimeError(f"Incomplete image set: {explicit}")
        return explicit.resolve(), False
    if spec == PROI:
        candidate = stock / "pdx217_logical"
        if required_images(candidate):
            return candidate.resolve(), False
    source = stock / f"{model}_Customized_HK_{version}" / f"super_X-FLASH-ALL-{suffix}.sin"
    if not source.is_file():
        raise RuntimeError(f"Exact stock SIN not found: {source}")
    cache = stock / (("proi-" if spec == PROI else "v-") + version)
    cache.mkdir(exist_ok=True)
    old = runpy.run_path(str(helper))
    raw = cache / "super.img"
    if not raw.exists() and required_images(cache / "logical"):
        # Reuse the extracted images if the raw super was removed to save space.
        return (cache / "logical").resolve(), False
    if not raw.exists():
        raw_bytes, chunk_bytes = estimate_super(source)
        need = max(raw_bytes + chunk_bytes, raw_bytes * 2) + 2 * GIB
        free = shutil.disk_usage(cache).free
        print(f"{model}: HDD free={free/GIB:.1f} GiB, conservative extraction budget={need/GIB:.1f} GiB", flush=True)
        if free < need:
            raise RuntimeError("Insufficient HDD space for safe super extraction; no SSD fallback.")
    elif not (cache / "logical").is_dir():
        if shutil.disk_usage(cache).free < raw.stat().st_size + 2 * GIB:
            raise RuntimeError("Not enough HDD space for logical partitions.")
    decoder = known_decoder(stock, helper)
    raw = old["sin_to_super"](source.resolve(), cache.resolve(), decoder)
    logical = old["extract_logical"](raw, cache.resolve(), yaap)
    return Path(logical).resolve(), True


@contextlib.contextmanager
def mounted(images, work):
    targets = {}
    temp = Path(tempfile.mkdtemp(prefix="mount-display-", dir=work))
    try:
        for p in PARTS:
            src = images / f"{p}_a.img"
            if not src.is_file() or src.stat().st_size < 4096:
                continue
            fs = run(["blkid", "-p", "-s", "TYPE", "-o", "value", src]).strip()
            if fs not in ("ext4", "erofs", "f2fs", "squashfs"):
                raise RuntimeError(f"Unsupported filesystem {fs}: {src}")
            target = temp / p
            target.mkdir()
            options = "loop,ro,noload" if fs == "ext4" else "loop,ro"
            run(["mount", "-t", fs, "-o", options, src, target])
            targets[p] = target
        yield targets
    finally:
        failed = []
        for p, target in reversed(list(targets.items())):
            try:
                run(["umount", target])
            except subprocess.CalledProcessError as exc:
                failed.append(str(target))
                print(exc.stdout, file=sys.stderr)
        if failed:
            raise RuntimeError("Could not unmount; mount folders deliberately retained: " + ", ".join(failed))
        for d in temp.iterdir():
            d.rmdir()
        temp.rmdir()


def properties(mounts, report, spec, proven):
    props = {}
    for part, root in mounts.items():
        for rp in ("build.prop", "etc/build.prop", "system/build.prop"):
            f = root / rp
            if f.is_file() and not f.is_symlink():
                data = f.read_text(errors="replace")
                write(report / "properties" / part / rp, data)
                props.update({k.strip(): v.strip() for k, v in
                              (line.split("=", 1) for line in data.splitlines()
                               if "=" in line and not line.lstrip().startswith("#"))})
    device, model, version, _ = spec
    actual = props.get("ro.product.vendor.device", "")
    if actual.lower() not in (device.lower(), model.lower()):
        raise RuntimeError(f"Wrong image: expected {device}/{model}, got {actual}")
    version_match = any(version in v for k, v in props.items() if "build" in k or "version" in k or "sw" in k)
    if not version_match and not proven:
        raise RuntimeError(f"{actual}: expected firmware {version} not found in build properties; require exact-source SIN cache.")
    write(report / "identity.json", json.dumps({
        "device": actual, "expected_firmware": version,
        "firmware_property_match": version_match, "exact_sin_cache": proven,
        "vendor_build_id": props.get("ro.vendor.build.id"),
        "system_sdk": props.get("ro.build.version.sdk"),
        "release": props.get("ro.build.version.release")}, indent=2))
    print(f"Verified {model}: {actual}, firmware {version}", flush=True)


def dex_hits(path):
    hits = set()
    try:
        with zipfile.ZipFile(path) as z:
            for info in z.infolist():
                if not re.fullmatch(r"classes\d*\.dex", info.filename):
                    continue
                if info.file_size > 96 * 1024 * 1024:
                    continue
                for element in re.findall(rb"[\x20-\x7e]{5,240}", z.read(info)):
                    value = element.decode("ascii")
                    if KEY.search(value):
                        hits.add(value)
    except (zipfile.BadZipFile, OSError):
        return []
    return sorted(hits)[:1800]


def elf_info(f):
    try:
        head = run(["readelf", "-hW", "-dW", f], check=False)
        symbols = run(["readelf", "-Ws", f], check=False)
        return head + "\n=== Display-related symbols ===\n" + "\n".join(
            x for x in symbols.splitlines() if FEATURE.search(x))[:300000]
    except OSError as exc:
        return str(exc)


def inspect_stock(mounts, report):
    inventory = []
    matches = []
    for part, root in mounts.items():
        for f in regular_files(root):
            rp = f.relative_to(root)
            key = part + "/" + rp.as_posix()
            name = f.name
            sfx = f.suffix.lower()
            size = f.stat().st_size
            if sfx in (".apk", ".jar", ".so", ".xml", ".rc", ".conf", ".prop", ".json") or "bin" in rp.parts:
                inventory.append(f"{size:12d} {key}")
            if sfx in (".xml", ".rc", ".conf", ".json", ".ini", ".cfg", ".prop"):
                # Restrict config capture to runtime display paths and content.
                if "etc" in rp.parts and size <= 8 * 1024 * 1024:
                    relevant = FEATURE.search(key)
                    if not relevant and any(x in rp.parts for x in ("vintf", "init", "permissions", "sysconfig")):
                        relevant = KEY.search(f.read_text(errors="replace"))
                    if relevant:
                        file_copy(f, report / "files" / key)
                continue
            if sfx in (".apk", ".jar"):
                generic = name.lower() in ("settings.apk", "systemui.apk", "framework.jar", "services.jar", "somc-hook.jar")
                relevant = FEATURE.search(name)
                sony = SONY.search(name)
                if generic or relevant or sony:
                    hits = dex_hits(f)
                    if hits:
                        write(report / "dex-markers" / (key + ".txt"), "\n".join(hits) + "\n")
                        matches.append(f"{key}: {len(hits)} matching strings")
                    # Keep the Sony display UI and interfaces, not generic framework binaries.
                    if name.lower() in ("settings.apk", "semcsettings.apk") or relevant or (sony and hits):
                        if name.lower() not in ("systemui.apk", "framework.jar", "services.jar"):
                            file_copy(f, report / "files" / key)
                continue
            if sfx == ".so" or "bin" in rp.parts:
                if not NATIVE.search(name):
                    continue
                info = elf_info(f)
                write(report / "elf" / (key + ".txt"), info)
                # Retain Sony-specific implementations and the matching HDR/color libraries for analysis.
                if SONY.search(name) or re.search(r"libhdr|xreality|libqdcm|libsnapdragoncolor|libsdm-color", name, re.I):
                    file_copy(f, report / "files" / key)
    write(report / "inventory.txt", "\n".join(inventory) + "\n")
    write(report / "package-matches.txt", "\n".join(matches) + "\n")


def collect_sources(yaap, report):
    roots = ("device/sony/pdx217", "device/sony/sm8350-common", "hardware/sony")
    for repo in roots:
        root = yaap / repo
        if not root.is_dir():
            continue
        paths = run(["git", "-C", root, "ls-files", "-co", "--exclude-standard"]).splitlines()
        write(report / "git" / (repo.replace("/", "_") + ".txt"),
              run(["git", "-C", root, "status", "--short", "--branch"]) +
              run(["git", "-C", root, "log", "-5", "--oneline"]))
        for rp in paths:
            f = root / rp
            if not f.is_file() or f.is_symlink() or f.stat().st_size > 4 * 1024 * 1024:
                continue
            if any(x in Path(rp).parts for x in ("camera", "audio-viii", "dvs")):
                continue
            if f.suffix not in (".aidl", ".hal", ".h", ".cpp", ".c", ".java", ".kt", ".xml",
                                ".mk", ".bp", ".rc", ".te", ".txt", ".prop", ".py", ".md") and f.name not in ("file_contexts", "service_contexts", "hwservice_contexts", "property_contexts", "LICENSE", "NOTICE"):
                continue
            if repo == "hardware/sony":
                selected = FEATURE.search(rp) or "XperiaParts" in rp or "display" in f.read_text(errors="replace").lower()
            else:
                selected = FEATURE.search(rp) or rp.startswith(("overlay/", "overlay-lineage/", "sepolicy/")) or f.name in ("device.mk", "common.mk", "BoardConfig.mk", "BoardConfigCommon.mk", "extract-files.py", "proprietary-files.txt", "vendor.prop", "system.prop", "Android.bp")
            if selected:
                file_copy(f, report / "source" / repo / rp)
    for repo in ("vendor/sony/pdx217", "vendor/sony/sm8350-common"):
        root = yaap / repo
        if not root.is_dir():
            continue
        inventory = []
        for line in run(["git", "-C", root, "ls-files"]).splitlines():
            rp = Path(line)
            f = root / rp
            if not f.is_file() or f.is_symlink() or "camera" in rp.parts:
                continue
            if rp.parts[0] != "proprietary" or not NATIVE.search(f.name):
                continue
            inventory.append(f"{f.stat().st_size:12d} {line}")
            if f.suffix in (".xml", ".rc", ".conf", ".json") and f.stat().st_size <= 8 * 1024 * 1024:
                file_copy(f, report / "current-vendor" / repo / rp)
            elif f.suffix == ".so" or "bin" in rp.parts:
                write(report / "current-vendor-elf" / repo / (line + ".txt"), elf_info(f))
        write(report / "current-vendor" / repo / "inventory.txt", "\n".join(inventory) + "\n")
    kernel = yaap / "kernel/sony/sm8350"
    dts = kernel / "arch/arm64/boot/dts/vendor/somc"
    if dts.is_dir():
        for f in dts.iterdir():
            if f.is_file() and not f.is_symlink() and re.search(r"pdx21[47].*\.(dtsi|dts)$|display.*pdx21[47]", f.name, re.I):
                file_copy(f, report / "source/kernel/sony/sm8350/arch/arm64/boot/dts/vendor/somc" / f.name)
        for rel in ("techpack/display/msm/dsi/dsi_panel.c", "techpack/display/msm/dsi/dsi_display.c"):
            f = kernel / rel
            if f.is_file():
                file_copy(f, report / "source/kernel/sony/sm8350" / rel)


def runtime(report):
    adb = shutil.which("adb")
    if not adb:
        write(report / "runtime/unavailable.txt", "adb unavailable\n")
        return
    try:
        if run([adb, "get-state"], check=False, timeout=10).strip() != "device":
            write(report / "runtime/unavailable.txt", "No connected device\n")
            return
        for name, cmd in (
            ("display", ["dumpsys", "display"]),
            ("surfaceflinger", ["dumpsys", "SurfaceFlinger"]),
            ("services", ["service", "list"]),
            ("hidl", ["lshal"]),
            ("properties", ["getprop"]),
            ("size", ["wm", "size"]),
            ("density", ["wm", "density"]),
            ("settings", ["settings", "list", "system"]),
        ):
            try:
                out = run([adb, "shell", *cmd], check=False, timeout=30)
                if name in ("services", "hidl", "properties", "settings"):
                    out = "\n".join(x for x in out.splitlines() if FEATURE.search(x) or (name == "properties" and re.search(r"ro.product.(device|model)|ro.build.version|debug.sf\.|ro.surface_flinger", x))) + "\n"
                write(report / "runtime" / (name + ".txt"), out)
            except subprocess.TimeoutExpired:
                write(report / "runtime" / (name + ".txt"), "Command timed out\n")
    except (OSError, subprocess.TimeoutExpired):
        write(report / "runtime/unavailable.txt", "ADB connection unavailable\n")


def root_collect(args):
    if os.geteuid() != 0:
        raise RuntimeError("The read-only mount phase must run through sudo.")
    stage = args.stage.resolve()
    uid = int(os.environ.get("SUDO_UID", os.getuid()))
    gid = int(os.environ.get("SUDO_GID", os.getgid()))
    try:
        for name, images, spec, provenance in (
            ("proi", args.proi_images, PROI, args.proi_proven),
            ("v", args.v_images, V, args.v_proven)):
            print(f"Auditing {name}: {images}", flush=True)
            report = stage / "stock" / name
            with mounted(images, args.work) as mounts:
                properties(mounts, report, spec, provenance)
                inspect_stock(mounts, report)
    finally:
        # Give the audit files back to the invoking user even if collection fails.
        for base, dirs, names in os.walk(stage / "stock"):
            os.chown(base, uid, gid)
            for name in names:
                os.chown(Path(base) / name, uid, gid)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--stock", type=Path, required=True)
    p.add_argument("--yaap", type=Path, required=True)
    p.add_argument("--work", type=Path, required=True)
    p.add_argument("--helper", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--proi-images", type=Path)
    p.add_argument("--v-images", type=Path)
    p.add_argument("--collect", action="store_true", help=argparse.SUPPRESS)
    p.add_argument("--stage", type=Path, help=argparse.SUPPRESS)
    p.add_argument("--proi-proven", action="store_true", help=argparse.SUPPRESS)
    p.add_argument("--v-proven", action="store_true", help=argparse.SUPPRESS)
    a = p.parse_args()
    for k in ("stock", "yaap", "work", "helper", "out"):
        setattr(a, k, getattr(a, k).resolve())
    if a.collect:
        root_collect(a)
        return
    if os.geteuid() == 0:
        raise RuntimeError("Run the main script without sudo; it elevates only the mount phase.")
    if not a.stock.is_dir() or not a.yaap.is_dir() or not a.helper.is_file():
        raise RuntimeError("Stock directory, YAAP source or previous Sony unpack script missing.")
    if not a.work.is_relative_to(a.stock):
        raise RuntimeError("Work directory must remain on the stock HDD.")
    if a.out.exists():
        raise RuntimeError(f"Report already exists: {a.out}")
    a.work.mkdir(parents=True, exist_ok=True)
    proi, pp = prepare_images(a.stock, PROI, a.yaap, a.helper, a.work, a.proi_images)
    v, vp = prepare_images(a.stock, V, a.yaap, a.helper, a.work, a.v_images)
    # Keep all image and report staging on the external HDD.
    stage = Path(tempfile.mkdtemp(prefix="report-", dir=a.work))
    try:
        collect_sources(a.yaap, stage)
        runtime(stage)
        cmd = ["sudo", sys.executable, str(Path(__file__).resolve()), "--collect",
               "--stock", a.stock, "--yaap", a.yaap, "--work", a.work, "--helper", a.helper,
               "--out", a.out, "--stage", stage, "--proi-images", proi, "--v-images", v]
        if pp:
            cmd.append("--proi-proven")
        if vp:
            cmd.append("--v-proven")
        subprocess.run([str(x) for x in cmd], check=True)
        archive = a.work / (stage.name + ".tar.gz")
        with tarfile.open(archive, "w:gz", compresslevel=6) as z:
            for f in sorted(stage.iterdir()):
                z.add(f, arcname=f.name)
        if shutil.disk_usage(a.out.parent).free < archive.stat().st_size + 32 * 1024 * 1024:
            raise RuntimeError(f"Not enough space to copy report; preserved on HDD: {archive}")
        with tempfile.NamedTemporaryFile(dir=a.out.parent, prefix=".pdx217-display-", delete=False) as tmp:
            partial = Path(tmp.name)
        try:
            shutil.copy2(archive, partial)
            if a.out.exists():
                raise RuntimeError(f"Report created concurrently: {a.out}")
            partial.rename(a.out)
        finally:
            partial.unlink(missing_ok=True)
        print(f"Report: {a.out} ({archive.stat().st_size/1024**2:.1f} MiB)", flush=True)
        archive.unlink()
        shutil.rmtree(stage)
    except BaseException:
        print(f"Audit staging retained for review: {stage}", file=sys.stderr)
        raise


if __name__ == "__main__":
    main()
