#!/usr/bin/env python3

import re
import os
import subprocess
import tempfile
import zipfile
from pathlib import Path

BASE = Path("vendor/sony/pdx217/camera")
JAVA = ["java", "-cp", "/usr/share/java/*"]

PHOTO = "com/sonymobile/photopro"
CAMERA = "jp/co/sony/mc/camera"

def replace_once(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError(f"Unexpected patch target: {old[:100]}")
    return text.replace(old, new, 1)

def edit_method(text, name, transform):
    pattern = (
        r"(?ms)^\.method [^\n]*\b"
        + re.escape(name)
        + r"\([^\n]*\n.*?^\.end method$"
    )
    matches = list(re.finditer(pattern, text))
    if len(matches) != 1:
        raise RuntimeError(f"Unexpected method count: {name}")
    match = matches[0]
    return (
        text[:match.start()]
        + transform(match.group())
        + text[match.end():]
    )

def patch_aperture(text):
    def transform(method):
        method = replace_once(
            method,
            ".registers 7",
            ".registers 8"
        )

        anchor = f"""
    invoke-static {{}}, L{PHOTO}/util/capability/PlatformCapability;->isZoomRatioControlSupported()Z
"""

        patch = f"""
    # Use real aperture capabilities for the variable-aperture lens.
    sget-object v1, L{PHOTO}/device/CameraInfo$CameraId;->WIDE:L{PHOTO}/device/CameraInfo$CameraId;

    if-ne p0, v1, :pdx217_original

    if-nez p3, :pdx217_original

    invoke-virtual {{p4}}, L{PHOTO}/configuration/parameters/VideoMfHdr;->getBooleanValue()Z

    move-result v1

    if-nez v1, :pdx217_original

    invoke-static {{p0}}, L{PHOTO}/util/capability/PlatformCapability;->getSupportedApertures(L{PHOTO}/device/CameraInfo$CameraId;)Ljava/util/List;

    move-result-object v1

    if-eqz v1, :pdx217_original

    invoke-interface {{v1}}, Ljava/util/List;->size()I

    move-result v2

    add-int/lit8 v2, v2, -0x1

    if-lez v2, :pdx217_original

    return-object v1

    :pdx217_original
"""
        return replace_once(method, anchor, patch + anchor)

    return edit_method(text, "getFValueList", transform)

def patch_manual_ui(text):
    def transform(method):
        anchor = f"""
    sget-object v1, L{PHOTO}/setting/CommonSettings;->CAPTURING_MODE:L{PHOTO}/setting/CommonSettings$Key;
"""
        patch = f"""
    # Show the existing aperture control when multiple options are available.
    const v1, 0x7f09005b

    invoke-virtual {{v0, v1}}, Landroid/view/View;->findViewById(I)Landroid/view/View;

    move-result-object v1

    if-eqz v1, :pdx217_ui_done

    invoke-static {{}}, L{PHOTO}/setting/CameraProSetting;->getInstance()L{PHOTO}/setting/CameraProSetting;

    move-result-object v2

    if-eqz v2, :pdx217_ui_done

    sget-object v3, L{PHOTO}/setting/CameraSettings;->APERTURE:L{PHOTO}/setting/CameraSettings$Key;

    invoke-virtual {{v2, v3}}, L{PHOTO}/setting/CameraProSetting;->getOptions(L{PHOTO}/setting/SettingKey$Key;)[Ljava/lang/Object;

    move-result-object v2

    if-eqz v2, :pdx217_ui_hide

    array-length v2, v2

    const/4 v3, 0x2

    if-lt v2, v3, :pdx217_ui_hide

    const/4 v2, 0x0

    goto :pdx217_ui_set

    :pdx217_ui_hide
    const/16 v2, 0x8

    :pdx217_ui_set
    invoke-virtual {{v1, v2}}, Landroid/view/View;->setVisibility(I)V

    # Give the aperture and orientation lock separate rows.
    invoke-virtual {{v1}}, Landroid/view/View;->getLayoutParams()Landroid/view/ViewGroup$LayoutParams;
    move-result-object v3
    check-cast v3, Landroidx/constraintlayout/widget/ConstraintLayout$LayoutParams;

    const v2, 0x7f09028f

    iget v4, v3, Landroidx/constraintlayout/widget/ConstraintLayout$LayoutParams;->bottomToTop:I
    if-eq v4, v2, :pdx217_ui_done

    invoke-virtual {{v0, v2}}, Landroid/view/View;->findViewById(I)Landroid/view/View;
    move-result-object v4

    if-eqz v4, :pdx217_ui_done

    invoke-virtual {{v4}}, Landroid/view/View;->getLayoutParams()Landroid/view/ViewGroup$LayoutParams;
    move-result-object v5
    check-cast v5, Landroidx/constraintlayout/widget/ConstraintLayout$LayoutParams;

    iput v2, v3, Landroidx/constraintlayout/widget/ConstraintLayout$LayoutParams;->bottomToTop:I

    const v2, 0x7f09005b
    iput v2, v5, Landroidx/constraintlayout/widget/ConstraintLayout$LayoutParams;->topToBottom:I

    invoke-virtual {{v1, v3}}, Landroid/view/View;->setLayoutParams(Landroid/view/ViewGroup$LayoutParams;)V
    invoke-virtual {{v4, v5}}, Landroid/view/View;->setLayoutParams(Landroid/view/ViewGroup$LayoutParams;)V

    :pdx217_ui_done
"""
        return replace_once(method, anchor, patch + anchor)

    return edit_method(text, "applySettingsToViews", transform)

def patch_seamless(text):
    def transform(method):
        old = """    new-instance v0, Ljava/util/NoSuchElementException;

    const-string v1, "Collection contains no element matching the predicate."

    invoke-direct {v0, v1}, Ljava/util/NoSuchElementException;-><init>(Ljava/lang/String;)V

    throw v0"""

        new = f"""    # Skip seamless controls when no corresponding lens model exists.
    iget-object v0, v4, L{CAMERA}/view/viewbinder/SeamlessLensViewBinder;->binding:L{CAMERA}/databinding/FragmentBasicModeSeamlessBinding;

    invoke-virtual {{v0}}, L{CAMERA}/databinding/FragmentBasicModeSeamlessBinding;->getRoot()Landroid/view/View;

    move-result-object v0

    const/16 v1, 0x8

    invoke-virtual {{v0, v1}}, Landroid/view/View;->setVisibility(I)V

    return-void"""

        return replace_once(method, old, new)

    return edit_method(text, "onCreate", transform)

def patch_apk(apk, targets, work):
    remaining = dict(targets)
    replacements = {}

    with zipfile.ZipFile(apk) as src:
        for name in src.namelist():
            if not re.fullmatch(r"classes\d*\.dex", name):
                continue

            dex = work / name
            smali = work / (name + ".smali")
            dex.write_bytes(src.read(name))

            subprocess.run(
                JAVA + [
                    "org.jf.baksmali.Main",
                    "disassemble", str(dex),
                    "-o", str(smali)
                ],
                check=True
            )

            changed = False

            for path, transform in list(remaining.items()):
                target = smali / path
                if not target.is_file():
                    continue

                target.write_text(transform(target.read_text()))
                del remaining[path]
                changed = True
                print(f"PATCHED: {apk.name}: {path}")

            if changed:
                subprocess.run(
                    JAVA + [
                        "org.jf.smali.Main",
                        "assemble", str(smali),
                        "-o", str(dex)
                    ],
                    check=True
                )
                replacements[name] = dex.read_bytes()

            if not remaining:
                break

        if remaining:
            raise RuntimeError(f"Missing patch targets: {list(remaining)}")

        output = work / apk.name

        with zipfile.ZipFile(output, "w") as dst:
            for info in src.infolist():
                if re.fullmatch(
                    r"META-INF/[^/]+\.(SF|RSA|DSA|EC)",
                    info.filename,
                    re.IGNORECASE
                ):
                    continue

                data = replacements.get(info.filename)
                if data is None:
                    data = src.read(info)

                dst.writestr(info, data)

    return output


def pdx217_edit_method(text, signature, old, new):
    start = text.index(signature)
    end = text.index(".end method", start)
    method = text[start:end]
    if new in method:
        return text
    if method.count(old) != 1:
        raise RuntimeError("Unexpected method layout: " + signature)
    return text[:start] + method.replace(old, new, 1) + text[end:]


def patch_photo_lens_zoom(text):
    # Keep focal length separate from digital zoom on legacy HALs.
    old = """    invoke-interface {v0, v1, v2}, Lcom/sonymobile/photopro/view/CameraOperator;->setLens(Landroid/util/Pair;Ljava/lang/Float;)Z"""

    new = """    invoke-static {}, Lcom/sonymobile/photopro/util/capability/PlatformCapability;->isZoomRatioControlSupported()Z
    move-result v3
    if-nez v3, :pdx217_keep_zoom_ratio

    const/high16 v2, 0x3f800000
    invoke-static {v2}, Ljava/lang/Float;->valueOf(F)Ljava/lang/Float;
    move-result-object v2

    :pdx217_keep_zoom_ratio
""" + old

    return pdx217_edit_method(
        text,
        ".method public final setCameraLens(Lkotlin/Pair;)Z",
        old, new
    )


def patch_photo_lens_visibility(text):
    # Hide duplicate physical lens selectors in legacy shooting modes.
    old = """    :cond_f
    invoke-static {p1}, Ljava/lang/Boolean;->valueOf(Z)Ljava/lang/Boolean;"""

    new = """    :cond_f
    invoke-static {}, Lcom/sonymobile/photopro/util/capability/PlatformCapability;->isZoomRatioControlSupported()Z
    move-result p2
    if-nez p2, :pdx217_normal_lens_visible

    iget-object p2, p0, Lcom/sonymobile/photopro/view/viewmodel/SingleLensViewModel$visible$1;->this$0:Lcom/sonymobile/photopro/view/viewmodel/SingleLensViewModel;
    invoke-static {p2}, Lcom/sonymobile/photopro/view/viewmodel/SingleLensViewModel;->access$getLens$p(Lcom/sonymobile/photopro/view/viewmodel/SingleLensViewModel;)Lkotlin/Pair;
    move-result-object p2
    invoke-virtual {p2}, Lkotlin/Pair;->getFirst()Ljava/lang/Object;
    move-result-object p2
    check-cast p2, Lcom/sonymobile/photopro/device/CameraInfo$CameraId;
    invoke-virtual {p2}, Lcom/sonymobile/photopro/device/CameraInfo$CameraId;->isPhysicalCameraId()Z
    move-result p2
    if-eqz p2, :pdx217_normal_lens_visible

    const/4 p1, 0x0

    :pdx217_normal_lens_visible
    invoke-static {p1}, Ljava/lang/Boolean;->valueOf(Z)Ljava/lang/Boolean;"""

    return pdx217_edit_method(
        text,
        ".method public final invoke(ZZZZZ)Ljava/lang/Boolean;",
        old, new
    )


def patch_camera_zoom_endpoint(text):
    # Preserve a valid single-step range before excluding its endpoint.
    old = """    :cond_102
    sub-int/2addr v9, v10

    return v9"""

    new = """    :cond_102
    invoke-static/range {p0 .. p7}, Ljp/co/sony/mc/camera/configuration/parameters/ZoomStep;->getMinZoomStep(Ljp/co/sony/mc/camera/configuration/parameters/CapturingMode;Ljp/co/sony/mc/camera/device/CameraInfo$CameraId;FZZLjp/co/sony/mc/camera/configuration/parameters/VideoStabilizer;Ljp/co/sony/mc/camera/configuration/parameters/VideoMfHdr;Z)I
    move-result v0

    if-eq v9, v0, :cond_162

    sub-int/2addr v9, v10

    return v9"""

    return pdx217_edit_method(
        text,
        ".method public static getMaxZoomStep(Ljp/co/sony/mc/camera/",
        old, new
    )


def patch_camera_zoom_diagnostics(text):
    # Report invalid ranges without fabricating camera capabilities.
    old = """    .line 416
    new-instance p2, Landroid/util/Range;"""

    new = """    if-le p1, p0, :pdx217_zoom_range_valid

    const-string v0, "Pdx217CameraZoom"
    new-instance v2, Ljava/lang/StringBuilder;
    invoke-direct {v2}, Ljava/lang/StringBuilder;-><init>()V

    invoke-virtual {v2, v1}, Ljava/lang/StringBuilder;->append(Ljava/lang/Object;)Ljava/lang/StringBuilder;
    const-string v3, " min="
    invoke-virtual {v2, v3}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;
    invoke-virtual {v2, p1}, Ljava/lang/StringBuilder;->append(I)Ljava/lang/StringBuilder;
    const-string v3, " max="
    invoke-virtual {v2, v3}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;
    invoke-virtual {v2, p0}, Ljava/lang/StringBuilder;->append(I)Ljava/lang/StringBuilder;
    invoke-virtual {v2}, Ljava/lang/StringBuilder;->toString()Ljava/lang/String;
    move-result-object v2
    invoke-static {v0, v2}, Landroid/util/Log;->e(Ljava/lang/String;Ljava/lang/String;)I

    :pdx217_zoom_range_valid
""" + old

    return pdx217_edit_method(
        text,
        ".method private static final zoomStepRange$lambda$4(",
        old, new
    )



def patch_portrait_aperture(text):
    if "pdx217InstallAperture()V" in text:
        return text

    F = "Lcom/sonymobile/photopro/view/fragment/ManualPortOperationFragment;"
    VM = "Lcom/sonymobile/photopro/view/viewmodel/"
    LD = "Landroidx/lifecycle/LiveData;"
    MD = "Landroidx/lifecycle/MutableLiveData;"
    CS = "Landroidx/constraintlayout/widget/ConstraintSet;"
    CL = "Landroidx/constraintlayout/widget/ConstraintLayout;"
    AP = "Lcom/sonymobile/photopro/configuration/parameters/Aperture;"

    # Reuse the original aperture view and camera state.
    models = [
        ("getLensViewModel", "LensViewModel", "getApertureSwitchable", LD, "hide", True),
        ("getLensViewModel", "LensViewModel", "getAperture", MD, "", False),
        ("getLensViewModel", "LensViewModel", "getReady", LD, "disable", True),
        ("getLensViewModel", "LensViewModel", "getPreviewing", LD, "disable", True),
        ("getLensViewModel", "LensViewModel", "isBurstPostProcessing", MD, "disable", False),
        ("getManualControlViewModel", "ManualControlViewModel", "isSaving", MD, "disable", False),
        ("getSubmenuTransactionModel", "SubmenuTransactionModel", "isDisableControlMenuShown", LD, "disable", False),
        ("getSubmenuTransactionModel", "SubmenuTransactionModel", "isPortModeSubmenuOpened", LD, "disable", False),
    ]

    def access(entry):
        getter, cls, method, ret, _, _ = entry
        return f"""
    invoke-direct {{p0}}, {F}->{getter}(){VM}{cls};
    move-result-object v1
    invoke-virtual {{v1}}, {VM}{cls};->{method}(){ret}
    move-result-object v1
"""

    observe = "".join(access(e) + f"""
    invoke-virtual {{v1, v0, p0}}, {LD}->observe(Landroidx/lifecycle/LifecycleOwner;Landroidx/lifecycle/Observer;)V
""" for e in models)

    def guard(e):
        label, expect = e[-2:]
        branch = "if-eqz" if expect else "if-nez"
        return access(e) + f"""
    invoke-static {{v1}}, {F}->pdx217LiveTrue({LD})Z
    move-result v1
    {branch} v1, :{label}
"""

    checks = "".join(guard(e) for e in models[2:])

    text = replace_once(
        text,
        ".implements Lcom/sonymobile/photopro/view/UserOperationListener;",
        ".implements Lcom/sonymobile/photopro/view/UserOperationListener;\n"
        ".implements Landroidx/lifecycle/Observer;\n"
        ".implements Landroid/view/View$OnClickListener;"
    )

    anchor = (
        f"    invoke-virtual {{v0, p1}}, {VM}LensViewModel;"
        "->setOperator(Lcom/sonymobile/photopro/view/CameraOperator;)V"
    )

    text = edit_method(
        text,
        "onActivityCreated",
        lambda m: replace_once(
            m, anchor,
            anchor + f"\n\n    invoke-direct {{p0}}, {F}->pdx217InstallAperture()V"
        )
    )

    return text + f"""

.method private static pdx217LiveTrue({LD})Z
    .locals 1
    invoke-virtual {{p0}}, {LD}->getValue()Ljava/lang/Object;
    move-result-object p0
    sget-object v0, Ljava/lang/Boolean;->TRUE:Ljava/lang/Boolean;
    invoke-virtual {{v0, p0}}, Ljava/lang/Boolean;->equals(Ljava/lang/Object;)Z
    move-result v0
    return v0
.end method

.method private pdx217InstallAperture()V
    .locals 6
    invoke-virtual {{p0}}, {F}->getView()Landroid/view/View;
    move-result-object v0
    if-eqz v0, :done

    const v1, 0x7f0903b8
    invoke-virtual {{v0, v1}}, Landroid/view/View;->findViewById(I)Landroid/view/View;
    move-result-object v0
    check-cast v0, {CL}
    if-eqz v0, :done

    invoke-virtual {{p0}}, {F}->getLayoutInflater()Landroid/view/LayoutInflater;
    move-result-object v1
    const v2, 0x7f0c0075
    const/4 v3, 0x0
    invoke-virtual {{v1, v2, v0, v3}}, Landroid/view/LayoutInflater;->inflate(ILandroid/view/ViewGroup;Z)Landroid/view/View;
    move-result-object v1

    const v2, 0x7f09005b
    invoke-virtual {{v1, v2}}, Landroid/view/View;->setId(I)V
    invoke-virtual {{v1, v3}}, Landroid/view/View;->setTag(Ljava/lang/Object;)V

    const/16 v4, 0x8
    invoke-virtual {{v1, v4}}, Landroid/view/View;->setVisibility(I)V
    invoke-virtual {{v1, v3}}, Landroid/view/View;->setEnabled(Z)V
    invoke-virtual {{v1, p0}}, Landroid/view/View;->setOnClickListener(Landroid/view/View$OnClickListener;)V

    invoke-virtual {{v1}}, Landroid/view/View;->getResources()Landroid/content/res/Resources;
    move-result-object v4
    const v5, 0x7f0702fa
    invoke-virtual {{v4, v5}}, Landroid/content/res/Resources;->getDimensionPixelSize(I)I
    move-result v4

    invoke-virtual {{v1}}, Landroid/view/View;->getResources()Landroid/content/res/Resources;
    move-result-object v5
    const v3, 0x7f07032d
    invoke-virtual {{v5, v3}}, Landroid/content/res/Resources;->getDimensionPixelSize(I)I
    move-result v5

    invoke-static {{v4, v5}}, Ljava/lang/Math;->min(II)I
    move-result v4

    invoke-virtual {{v1}}, Landroid/view/View;->getLayoutParams()Landroid/view/ViewGroup$LayoutParams;
    move-result-object v5
    iput v4, v5, Landroid/view/ViewGroup$LayoutParams;->width:I
    iput v4, v5, Landroid/view/ViewGroup$LayoutParams;->height:I
    invoke-virtual {{v0, v1}}, {CL}->addView(Landroid/view/View;)V

    new-instance v1, {CS}
    invoke-direct {{v1}}, {CS}-><init>()V
    invoke-virtual {{v1, v0}}, {CS}->clone({CL})V

    # Place the button to the left of the existing MENU control.
    const/4 v3, 0x7
    const v4, 0x7f090246
    const/4 v5, 0x6
    invoke-virtual {{v1, v2, v3, v4, v5}}, {CS}->connect(IIII)V

    invoke-virtual {{p0}}, {F}->getResources()Landroid/content/res/Resources;
    move-result-object v4
    const v5, 0x7f0700bd
    invoke-virtual {{v4, v5}}, Landroid/content/res/Resources;->getDimensionPixelSize(I)I
    move-result v5
    invoke-virtual {{v1, v2, v3, v5}}, {CS}->setMargin(III)V

    const/4 v3, 0x3
    const/4 v4, 0x0
    invoke-virtual {{v1, v2, v3, v4, v3}}, {CS}->connect(IIII)V

    const/4 v3, 0x4
    invoke-virtual {{v1, v2, v3, v4, v3}}, {CS}->connect(IIII)V

    invoke-virtual {{v1, v0}}, {CS}->applyTo({CL})V

    invoke-virtual {{p0}}, {F}->getViewLifecycleOwner()Landroidx/lifecycle/LifecycleOwner;
    move-result-object v0
{observe}
    invoke-direct {{p0}}, {F}->pdx217RefreshAperture()V

    :done
    return-void
.end method

.method private pdx217RefreshAperture()V
    .locals 3
    invoke-virtual {{p0}}, {F}->getView()Landroid/view/View;
    move-result-object v0
    if-eqz v0, :done

    const v1, 0x7f09005b
    invoke-virtual {{v0, v1}}, Landroid/view/View;->findViewById(I)Landroid/view/View;
    move-result-object v0
    check-cast v0, Landroid/widget/Button;
    if-eqz v0, :done
{guard(models[0])}
{access(models[1])}
    invoke-virtual {{v1}}, {LD}->getValue()Ljava/lang/Object;
    move-result-object v1
    check-cast v1, {AP}
    if-eqz v1, :hide

    invoke-virtual {{v1}}, {AP}->getTextId()I
    move-result v1
    if-eqz v1, :hide

    invoke-virtual {{v0, v1}}, Landroid/widget/Button;->setText(I)V
    const/4 v1, 0x0
    invoke-virtual {{v0, v1}}, Landroid/view/View;->setVisibility(I)V
{checks}
    const/4 v1, 0x1
    goto :enabled

    :hide
    const/16 v1, 0x8
    invoke-virtual {{v0, v1}}, Landroid/view/View;->setVisibility(I)V

    :disable
    const/4 v1, 0x0

    :enabled
    invoke-virtual {{v0, v1}}, Landroid/view/View;->setEnabled(Z)V

    :done
    return-void
.end method

.method public onChanged(Ljava/lang/Object;)V
    .locals 0
    invoke-direct {{p0}}, {F}->pdx217RefreshAperture()V
    return-void
.end method

.method public onClick(Landroid/view/View;)V
    .locals 1
    invoke-direct {{p0}}, {F}->pdx217RefreshAperture()V

    invoke-virtual {{p1}}, Landroid/view/View;->isEnabled()Z
    move-result v0
    if-eqz v0, :done

    invoke-direct {{p0}}, {F}->getLensViewModel(){VM}LensViewModel;
    move-result-object v0
    invoke-virtual {{v0}}, {VM}LensViewModel;->switchAperture()V

    :done
    return-void
.end method
"""


apps = {
    "Pdx217SonyPhotoPro.compat.apk": {
        f"{PHOTO}/view/fragment/ManualPortOperationFragment.smali": patch_portrait_aperture,
        f"{PHOTO}/util/capability/CameraSensorInfo.smali": patch_aperture,
        f"{PHOTO}/view/fragment/ManualLandOperationFragment.smali": patch_manual_ui,
        f"{PHOTO}/view/viewmodel/LensViewModel.smali": patch_photo_lens_zoom,
        f"{PHOTO}/view/viewmodel/SingleLensViewModel$visible$1.smali": patch_photo_lens_visibility,
    },
    "Pdx217SonyCamera.compat.apk": {
        f"{CAMERA}/view/viewbinder/SeamlessLensViewBinder.smali": patch_seamless,
        f"{CAMERA}/configuration/parameters/ZoomStep.smali": patch_camera_zoom_endpoint,
        f"{CAMERA}/view/uistate/SingleLensViewModel.smali": patch_camera_zoom_diagnostics,
    },
}

with tempfile.TemporaryDirectory(dir=BASE) as tmp:
    outputs = []

    for name, targets in apps.items():
        apk = BASE / name

        if not apk.is_file():
            raise FileNotFoundError(apk)

        work = Path(tmp) / apk.stem
        work.mkdir()

        output = patch_apk(apk, targets, work)
        outputs.append((output, apk))

    for output, apk in outputs:
        os.replace(output, apk)
        print(f"GENERATED: {apk}")

print("PDX217 camera UI compatibility patch complete.")
