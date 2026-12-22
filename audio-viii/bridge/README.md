# PDX217 Xperia 1 VIII hybrid audio boundary

This is an inactive integration candidate on top of the previous 74-file staging.
It preserves the existing HIDL Core 6.0 audio and HIDL effects. The private
libaudiohal uses the current YAAP factory and the existing AOSP AIDL effect
client implementation; a named V3 effect worker loads only the verified donor
plugins. The platform's /default selection stays HIDL. V3 donor C++ objects
remain in their own process; only stable Binder/FMQ crosses to the V4 client.

The hybrid factory enumerates only software donor insert/auxiliary/replace
effects. AIDL objects must not be passed to HIDL hardware attach functions:
those functions downcast to HIDL-specific objects. Therefore hardware/offload
and pre/post-process flags are rejected; Dolby volume listeners are not
registered with the legacy HAL at this stage. HIDL-allocated effect buffers
are used for both families because AOSP EffectHalAidl accesses their generic
audioBuffer interface. Existing HIDL routes, effect configurations and DVS
dependencies are preserved.

The DMS service, apps and their stock permission files are prepared but not
activated. Sony/Dolby packages use the existing device Sony app signing
certificate, rather than broad platform signing. Check permission and
signature prerequisites before enabling. Native spatializer output needs
a device-only policy route; current PRO-I does not provide it. Do not confuse
software stereo upmix with the complete multichannel spatializer.

Still required before activating: resolve the runtime linker namespace and
init service context; add narrowly scoped service contexts and VINTF
compatibility matrix for the private worker and DMS as needed; review Dolby
volume listener support, the spatializer path, app shared-library and
permission integration, and validate all module dependencies. No Android
compiler or device test was available here. The generated Android.bp and
product selection files are deliberately still pending. Do not flash an
image with incomplete activation, and do not build these modules yet.

Original Android framework source copies retain their original Apache-2.0
license headers. All donor files remain from the user's own firmware.
