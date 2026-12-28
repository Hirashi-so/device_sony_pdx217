# Xperia VIII game and power integration

Donor: Sony Xperia 1 VIII 73.1.A.2.100 (Android 17), exact staged files.
The Sony Thermal AIDL v2 wrapper uses the PRO-I thermal engine and unmodified
61.2.F.0.256 policy. Standard Android Thermal HAL and Qualcomm perfd remain.
PerfAgent uses only Lahaina CPU/GPU maximum-frequency resources. Its level
tables are sampled from the original DEFAULT/GAME profiles; no donor minimum
frequency, CPU isolation, cpuset, charge, or power optimization policy is copied.
General app optimization is not selected. Temperature bands come from each
stock profile's first and last threshold in the initial policy section.

Game Enhancer, API, Monitor, Browser, SuperStamina, SemcPowerSaveModule and
ThermalWarningUi use the original donor APK contents, signed by the platform.
The existing Xperia V DisplayBooster and shared IDD library remain selected.
SuperStamina may use the existing Sony property interface only; generic sysfs
writes, TA access and charging overrides are not granted.

FPS feedback: not verified; thermal-only fallback, no fabricated FPS samples.

HS Power hardware operation and game usecase selection require runtime validation.
No changes to common, frameworks, kernel, or the original thermal policy.
Sony and Qualcomm binaries/resources retain their original licenses; local
integration code is Apache-2.0.
