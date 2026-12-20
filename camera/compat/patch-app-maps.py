#!/usr/bin/env python3

import re
import subprocess
import tempfile
import zipfile
from pathlib import Path

ROOT = Path("vendor/sony/pdx217/camera")
CP = "/usr/share/java/*"
MAP = "Ljava/util/Map;"
CTOR = "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Z)V"

ROLES = [
    ("WIDE", "SIP12BG0", "2"),
    ("TELE", "SEM12BS9", "3"),
    ("ULTRA_WIDE", "SEM12BS8", "4"),
]

def run(tool, *args):
    subprocess.run(
        ["java", "-cp", CP, f"org.jf.{tool}.Main", *map(str, args)],
        check=True,
    )

def patch(apk, package, modern):
    owner = f"L{package}/util/capability/ProductsSensorMap;"
    info = f"L{package}/device/CameraInfo;"
    enum = f"L{package}/device/CameraInfo$CameraId;"

    src = ROOT / f"{apk}.apk"
    dst = ROOT / f"{apk}.compat.apk"

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)

        with zipfile.ZipFile(src) as z:
            for entry in z.namelist():
                if not re.fullmatch(r"classes(?:\d+)?\.dex", entry):
                    continue

                data = z.read(entry)

                if owner.encode() not in data:
                    continue

                dex = tmp / entry
                dex.write_bytes(data)

                smali = tmp / f"{entry}-smali"
                run("baksmali", "disassemble", dex, "-o", smali)

                target = smali / (owner[1:-1] + ".smali")

                if target.exists():
                    break
            else:
                raise RuntimeError(f"{apk}: ProductsSensorMap not found")

            source = target.read_text()
            siblings = "\n".join(
                p.read_text()
                for p in target.parent.glob("ProductsSensorMap$*.smali")
            )

            if info + "-><init>" + CTOR not in siblings:
                raise RuntimeError(f"{apk}: CameraInfo ABI changed")

            for role, _, _ in ROLES:
                if f"->{role}_PHYSICAL:{enum}" not in siblings:
                    raise RuntimeError(f"{apk}: Unsupported role {role}")

            if "pdx217Init" in source:
                raise RuntimeError(f"{apk}: Already patched")

            method = f"""
.method private static pdx217AddPhysical({MAP})V
    .locals 5
"""

            for role, _, _ in ROLES:
                method += f"""
    sget-object v0, {enum}->{role}:{enum}
    invoke-interface {{p0, v0}}, {MAP}->get(Ljava/lang/Object;)Ljava/lang/Object;
    move-result-object v1
    check-cast v1, {info}
    if-eqz v1, :skip_{role}

    invoke-virtual {{v1}}, {info}->getSensorName()Ljava/lang/String;
    move-result-object v2
    invoke-virtual {{v1}}, {info}->getLensCameraId()Ljava/lang/String;
    move-result-object v3

    new-instance v1, {info}
    const/4 v4, 0x0
    invoke-direct {{v1, v2, v3, v3, v4}}, {info}-><init>{CTOR}

    sget-object v0, {enum}->{role}_PHYSICAL:{enum}
    invoke-interface {{p0, v0, v1}}, {MAP}->putIfAbsent(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;

    :skip_{role}
"""

            method += "    return-void\n.end method\n"

            init = f"""
.method private static pdx217Init()V
    .locals 7

    sget-object v0, {owner}->sMap:{MAP}
    const-string v1, "PDX-217"
"""

            if modern:
                if '"PDX-217"' in source:
                    raise RuntimeError(f"{apk}: Native PDX-217 map now exists")

                init += """
    new-instance v2, Ljava/util/concurrent/ConcurrentHashMap;
    invoke-direct {v2}, Ljava/util/concurrent/ConcurrentHashMap;-><init>()V
"""

                cameras = [
                    ("BACK", "SMC12BX1", "0", "0", 0),
                    ("FRONT", "SUN08BS0", "1", "1", 1),
                    *[(r, s, "0", i, 0) for r, s, i in ROLES],
                ]

                for role, sensor, logical, physical, front in cameras:
                    if f"->{role}:{enum}" not in siblings:
                        raise RuntimeError(f"{apk}: Missing role {role}")

                    init += f"""
    sget-object v3, {enum}->{role}:{enum}
    new-instance v4, {info}
    const-string v5, "{sensor}"
    const-string v6, "{logical}"
    const-string v1, "{physical}"
    const/4 v0, {front}
    invoke-direct {{v4, v5, v6, v1, v0}}, {info}-><init>{CTOR}
    invoke-interface {{v2, v3, v4}}, {MAP}->put(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;
"""

                init += f"""
    invoke-static {{v2}}, {owner}->pdx217AddPhysical({MAP})V

    sget-object v0, {owner}->sMap:{MAP}
    const-string v1, "PDX-217"
    invoke-interface {{v0, v1, v2}}, {MAP}->put(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;
"""
            else:
                for n, product in enumerate(
                    ["PDX-217", "PDX-217_WITHOUT_TELE"]
                ):
                    if f'"{product}"' not in source:
                        raise RuntimeError(f"{apk}: Missing {product}")

                    init += f"""
    const-string v1, "{product}"
    invoke-interface {{v0, v1}}, {MAP}->get(Ljava/lang/Object;)Ljava/lang/Object;
    move-result-object v2
    check-cast v2, {MAP}

    if-eqz v2, :skip_map_{n}
    invoke-static {{v2}}, {owner}->pdx217AddPhysical({MAP})V
    :skip_map_{n}
"""

            init += "    return-void\n.end method\n"

            pattern = r"(?ms)(^\.method[^\n]*<clinit>\(\)V\n.*?)(^[ \t]*return-void[ \t]*$)(.*?^\.end method)"

            matches = list(re.finditer(pattern, source))

            if len(matches) != 1:
                raise RuntimeError(f"{apk}: Unexpected static initializer")

            source = re.sub(
                pattern,
                lambda m: m[1]
                + f"    invoke-static {{}}, {owner}->pdx217Init()V\n"
                + m[2] + m[3],
                source,
            )

            target.write_text(source + "\n" + method + "\n" + init)

            rebuilt = tmp / "patched.dex"
            run("smali", "assemble", smali, "-o", rebuilt)

            output = tmp / dst.name

            with zipfile.ZipFile(output, "w") as out:
                for item in z.infolist():
                    name = item.filename

                    if re.fullmatch(
                        r"META-INF/(MANIFEST\.MF|.*\.(SF|RSA|DSA|EC))",
                        name,
                        re.I,
                    ):
                        continue

                    content = (
                        rebuilt.read_bytes()
                        if name == entry
                        else z.read(item)
                    )

                    out.writestr(item, content)

            dst.write_bytes(output.read_bytes())

    print(f"PASS: {src.name} -> {dst.name}")

patch(
    "Pdx217SonyPhotoPro",
    "com/sonymobile/photopro",
    False,
)

patch(
    "Pdx217SonyCamera",
    "jp/co/sony/mc/camera",
    True,
)

bp = ROOT / "Android.bp"
source = bp.read_text()

for apk in ("Pdx217SonyPhotoPro", "Pdx217SonyCamera"):
    source = source.replace(
        f'apk: "{apk}.apk"',
        f'apk: "{apk}.compat.apk"',
    )

bp.write_text(source)

print("PASS: Updated APK import paths")
