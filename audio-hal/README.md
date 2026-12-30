# PDX217 private primary audio HAL

The product continues to select `audio.primary.lahaina`. The same vendor HAL filename
is required by native Qualcomm post-processing and other legacy clients. The
board-scoped legacy-primary build gate is disabled; the device-scoped Make module
supplies the same module name and ABI. The shared extension modules remain selected.

Upstream Qualcomm audio revision at migration: `85a3c14c8e6f8925e6b8f0ff4f817a410fb6b31c`.
The private primary builds `audio_hw.c` and `msm8974/platform.c` with the original
build recipe, and references 83 unchanged C/C++ sources and headers with
relative symlinks. Changes to linked source/header ABIs must be reviewed with the
two private translation units when rebasing.

## Design boundaries

* The current hardware transport is the PRO-I legacy tinyalsa/tinycompress,
  Q6ASM/Q6ADM and ACDB path. No donor DSP firmware, boost settings or calibration
  files are installed. PRO-I media vibrator ACDB IDs 900/901 and PRI_MI2S_RX
  are kept.
* The DVS device association and control lifetime follow the IV PAL model,
  adapted to the existing hardware transport. The device-specific policy
  continues to publish the selected output and effective volume.
* RAW/ULL keeps the original Qualcomm mode. The previously added FAST/RAW motor
  routes and unconditional ULL post-processing override are removed because
  their native calibration and timing have not been established.
* The working VIII effect/Dolby stack is not changed here.

## VIII core HAL adoption

The inspected VIII `libaudiocorehal.qti.so` is AIDL audio core V3 and imports
the PAL stream/device API. It depends on `libar-pal.so`, which in turn needs
GSL and AGM client libraries. This is a distinct transport boundary, not another
legacy audio.primary module. The donor core uses, among others:

- `pal_stream_open/close/start/stop`, `pal_stream_set_device`
- `pal_stream_set_buffer_size`, `pal_get_timestamp`
- `pal_stream_write/read`, `pal_stream_pause/resume/drain/flush`
- `pal_stream_set_param/get_param`, `pal_stream_set_volume/mute`
- `pal_stream_create_mmap_buffer/get_mmap_position`, `pal_add_remove_effect`

The next boundary to evaluate is direct reuse of the VIII AIDL core with a
verified PAL ABI and a compatible backend. The existing primary path remains
available until buffer ownership, timestamps, audio-device routing, MMAP,
offload, effects, telephony, capture, and power/recovery semantics are proven.
No binary donor Core HAL is selected by this change.
