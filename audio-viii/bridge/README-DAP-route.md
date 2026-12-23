# PDX217 Dolby output route and activity control

The device-local policy manager uses the YAAP default policy engine.
The existing custom factory observes successful output-mix moves and snapshots
the policy's active track clients on start, stop, release and routing updates.

Reference: Xperia 1 VIII (pdx267), Sony 73.1.A.2.100, API 37.
The donor audioserver's EffectDapController::checkAudioTracks examines active
tracks and delivers native parameter 18. Active MUSIC tracks suppress bypass;
non-media-only playback requests bypass. Idle outputs do not change bypass.
The port implements this normal playback behavior using YAAP policy clients,
not an exact reimplementation of every donor offload/flag special case.

The private effects factory tracks the session-zero DAP effect by weak reference.
One control worker serializes native parameter 20 (output I/O handle) and
parameter 18 (bypass). The PCM trace observes the thread handle only; it no longer
writes the route from process(). Native DMS processing, volume listeners, DAP
libraries, user-selected profiles and the independent DVS path remain unchanged.
The code does not replace audioserver, alter PCM, or force pregain.

The controller was exercised in a host-side mock test for route transitions,
media/non-media updates, idle and rapid in-flight reversal. Actual Android
compilation, device behavior and compressed/offload routes require validation.
Original Sony, Dolby and AOSP copyrights and license terms remain unchanged.
