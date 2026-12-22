# PDX217 VIII userspace audio (staging)
The upper stack is private to the audioserver process. The original YAAP system
audio libraries, HIDL core/effects service, Qualcomm routing, DSP, calibration,
and DVS are not replaced. The legacy DSEE descriptor in the stock binary uses
the same UUID as the donor AIDL effect. DSEE model files are copied from the
verified donor product partition.

Do not rename Android.bp.pending or inherit upper.mk or BoardConfigAudio.mk yet. At this point the
Dolby/360 AIDL-to-legacy boundary, service/application dependencies, runtime
linker and operation have not been validated. Source binaries for those
components are staged in the vendor tree but no build definitions install them.

The full integration must resolve the ABI preflight, review the audio policy
for DSEE/upmix/spatializer, ensure no duplicate effect/service or APK install
paths, and verify the input/output, call and Bluetooth routes before claiming
success. A matching ELF symbol name does not establish C++ layout compatibility.
The original YAAP audioserver is retained as a recovery baseline.
