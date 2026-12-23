# Xperia PRO-I Sony display integration

Device: pdx217, Sony 61.2.F.0.256.
V upper layers: pdx234, Sony 67.2.A.3.178 (Android 15).
Original Sony APKs, resource data and calibration remain Sony property; no right
to redistribute proprietary firmware is implied. New compatibility source is
Apache-2.0. No V/VIII panel configuration or calibration is installed.

## Components

- V DisplayBooster, ColorGamut settings and DisplayModeProvider, with the
  previously prepared FPS, brightness and SystemUI-extension compatibility isolation.
- V color-mode RRO with original mode mappings and certificate-based automatic
  Creator Mode allowlist. Only verified local camera certificates may be added
  for package names already on the stock list.
- PRO-I SwiqiSystemService, using the original HIDL video enhancement interface
  and built-in supported-app list. A single property-reader change follows the
  new V current color mode. V's AIDL videoeffect HAL is not copied.
- Device-only SystemServer service registers the Sony display 2.0 PCC callback
  and applies its RGB gain to an independent DisplayTransformManager matrix
  level, retaining existing Android transform composition.
- Device-only SettingsLib white-balance controls use real HIDL PCC limits,
  read native calibration, and apply/save only on explicit confirmation.
- Existing Sony IDD library is reused; V's mandatory SystemUI-extension shared
  library is installed without porting Sony SystemUI itself.

No kernel, frameworks/base, frameworks/av, sm8350-common, hardware/sony or
audio/camera source edits. All build and policy changes are in the pdx217
device and proprietary vendor trees. HDR dynamic tone mapping is hidden because
V requires IDisplay 2.5 while PRO-I supplies the older implementation.
No high-refresh, HBM, brightness, resolution, or AOD overrides are imported.

## Verification

The installer verifies donor hashes, the local framework device-specific service
hook, the display transform API, Sony HIDL method names and existing policy.
It backs up changed files before installing them. Verification here is source-
level only; Soong, SELinux and device runtime have not been executed against
the user's YAAP checkout. A successful build and a clean OTA boot are required.

Inspect logs via adb logcat -d -s DisplayBooster Pdx217Display Pdx217WhiteBalance
SwiqiSystemService and dumpsys color_display. Check that white-balance edits
produce both a successful native write and an Applied Sony PCC RGB log.
Test Creator/Standard switching and automatic Creator Mode on supported apps,
X1 on a supported video app, and existing 4K/120Hz, brightness and AOD.
