# PDX217 Dolby output route

The YAAP AudioPolicyService already supports loading libaudiopolicymanagercustom.so.
This module constructs the current default AudioPolicyManager using the same AIDL
configuration and XML fallback as the default factory. A forwarding client intercepts
only successful output-mix moveEffects calls. All other operations use the original
AudioPolicyService client.

The existing private donor effects factory retains a weak reference to the remote
session-zero DAP effect. A confirmed move matching its current output queues the
native Dolby parameter 20 (output I/O handle) to an independent control thread.
No Binder calls are made by the policy callback; no route calls run in process().
The added module does not select devices, force volume, modify the PCM signal, set
an offload flag, or replace the main audioserver binary.

Only policy-initiated successful moves with a matching source I/O handle are handled.
A missing match is logged, not guessed. An effect that closes before delivery may
reject the update. The actual audio effect and native DMS parameters must be verified
on the device. The framework and proprietary hardware stacks are not edited.

The forwarding signatures and factory configuration are based on the YAAP AOSP
AudioPolicyService source. Its copyright is preserved and the local bridge's
Apache-2.0 license applies. Revalidate those signatures on framework upgrades.
