# Low-latency Dolby on pdx217

The ordinary local PCM path is a PRO-I compatibility decision, not a claim that
VIII routes every stereo RAW request this way. Media and games use the same
48 kHz primary normal mixer, not the 1920-frame deep-buffer output. Move the
existing global chain before AudioFlinger checks track flags; its software
effect checks are independent of the enabled state. Keep direct, offload,
MMAP, spatialized, preferred and unusual-rate paths on the existing policy.
Speaker and wired outputs are covered; Bluetooth and USB are unchanged.

The private mixer selects the verified VIII GameDAP UUID for 48 kHz 5.1.2
to stereo float downmix and falls back to YAAP's channel mixer when setup or
processing fails. It uses the existing donor worker and AIDL/HIDL boundary.
No new motor, PCM HAL, gain or calibration modifications are included.
OpenSL ES client-side 5.1.2 channel-mask handling is not replaced: this branch
can only run when the original channel mask reaches AudioFlinger. The donor
per-track device/process-type extensions are not exposed by the YAAP mixer.
Actual donor parameter and PCM operation require device verification.

The sources in mixer/ are copied from this build tree. Recheck against the
current frameworks/av revision when updating YAAP. No shared source file is
modified. No ADB or build operation is part of installation.
