# PDX217 MMAP and software Dolby

The Xperia VIII 73.1.A.2.100 (API 37) AAudio builder tries the legacy
AudioTrack backend when an MMAP open fails and the client policy permits it.
The donor APM also rejects incompatible direct outputs for Sony Game EQ.
The latter is not a Dolby state check. The donor binary analysis has not
established an OEM MMAP DAP implementation or a supported PRO-I DAP DSP
module. This is a PDX217 capability-policy adaptation, not a verbatim Sony
Dolby MMAP port.

For ordinary mono/stereo music and games on the speaker or analog wired
headphones, reserve a software-effect-capable playback route while the donor
DAP capability is available. Reject the incompatible MMAP open at the normal
APM output selection boundary. Do not alter MMAP flags or supply a normal
mixer handle to a mapped stream. AAudio AUTO clients may retry through their
normal AudioTrack backend. Retain the same local media path if the user
starts playback with Dolby off and enables it during playback.

The policy intentionally trades MMAP latency for effect availability on
these routes. It does not disable MMAP globally, change MMAP capture, force
an explicit MMAP-only client to succeed, alter raw/bit-perfect or preferred
mixer policy, change USB/Bluetooth, offload or telephony, modify common
sources, or modify DSP gain/calibration. Strict MMAP-only clients may fail
to open. The current low-latency mix route and existing DAP enable/disable
handling remain unchanged. On-device verification is required.
