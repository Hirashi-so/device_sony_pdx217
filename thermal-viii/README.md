# Xperia VIII Sony Thermal AIDL wrapper

Source firmware: Xperia 1 VIII (pdx267), 73.1.A.2.100, AIDL v2.
The proprietary wrapper and interface library remain unmodified. They link
against the verified PRO-I libthermal_engine.so and retain its policy and
the existing YAAP Android Thermal HAL. Do not replace thermal-engine.conf
or the standard Thermal HAL with the donor's hardware-specific versions.

The app bundle, PerfAgent and SuperStamina services are intentionally not
selected yet. Their resource and hardware-control mapping must be reviewed
before activation. Runtime compatibility and SELinux enforcement require
device testing. Original Sony and Qualcomm components retain their licenses;
local integration files use Apache-2.0.
