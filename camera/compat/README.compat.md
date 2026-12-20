# PDX217 camera compatibility boundary

The backend is the original PRO-I Sony HIDL 3.5 camera stack. The AIDL
provider is an interface adapter, not a replacement ISP or sensor HAL.

- Native session parameters and explicit Sony focal selections are preserved.
- Where the public device currently advertises a compatibility zoom range
  for VIII, legacy requests need the inverse Android zoom-to-crop mapping.
  The backend does not receive the synthetic standard ratio in that route.
  Returned ratios are calculated from the real backend crop, never the
  requested ratio. Explicit Sony distortion settings take precedence on
  native requests.
- VIII-specific lens-relative handling remains isolated from the legacy path.
- JPEG_R and HLG10 remain explicit stream feature routes. No new HDR
  capability, APK change or runtime activation property is introduced here.

## Known limitation: continuous optical transitions

The captured VIII trace shows a 452 ms and a 408 ms backend stream
reconfiguration. Restoring metadata cannot make those transitions seamless.
The stock PRO-I HAL advertises logical modes 0, 1, 2 and switch ratios
2.25093603 and 6.52771473. Neither the actual mode-1 streaming contract
nor its compatibility with JPEG_R hidden RAW buffers has been established.

The root-only existing development probe now has a native zoom sweep.
It requests standard SDR stream topology, explicit native mode and focal,
and direct crop coordinates. It records actual physical sensor IDs, crop,
shutter timing and completed buffers without issuing another configuration.
Mode 1 probes native switch thresholds beyond the standard advertised 5x
limit; this is deliberately a diagnostic, not a public capability.
Mode 0 is a fixed-lens control. Lens numbers 0/1/2 are UW/wide/tele.

    pdx217_hlg_probe --native-zoom 0 1
    pdx217_hlg_probe --native-zoom 1 0
    pdx217_hlg_probe --native-zoom 1 1

The probe does not establish visual continuity, actual JPEG_R quality,
or native eight-bit/ten-bit recording. Do not enable mode 1 for production
before verifying streaming and per-frame physical RAW calibration.
The existing VIII compatibility route is intentionally retained until then.

## Licensing

See NOTICE.compat and LICENSE.apache-2.0. A new standalone VIII-based HAL
would require appropriately licensed source or permission, a hardware
compatibility audit, and correct PRO-I sensor, actuator, calibration, ISP,
firmware and buffer integration. Available extracted firmware binaries
are not an open source HAL and are not relicensed by this work.
