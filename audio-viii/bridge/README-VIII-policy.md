# Xperia VIII music effect output policy

Donor: pdx267, 73.1.A.2.100, Android 17.
The existing device-private AudioPolicyService custom factory remains in use.
The local APM derivative is generated from the build tree; the common APM is
not altered. Only the global music effect selection rule differs: active
eligible outputs first, then inactive eligible outputs, then first output;
offload, spatializer, direct PCM, deep buffer, primary in priority order.

The previous forced FAST/RAW-to-DEEP_BUFFER override is removed. Stream flags,
buffer sizes, routing, codec, mixer gain and motor control are not changed.
The device primary wrapper also mirrors the observed Sony Dolby parameters.
The initial mode is spatial (ModePresetHolder's constructor initializes preset
index zero, which maps to spatial); AudioModeProvider updates supersede it. This does not implement Sony's
vendor PCM GameEQ engine or add processing to a RAW stream.

Regenerate the local APM copies when updating frameworks/av.
Source digests:
- AudioPolicyManager.cpp: ec4a0add9022269cbfe142ed72460eb2124f079e3925ed2071ff60a2dfe07e4c
- AudioPolicyManager.h: f67847c6c1b2d45032e3c5a4768dd2951c291fc5594fe515ae2e9f5ae86c8fb0
