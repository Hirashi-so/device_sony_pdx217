# PRO-I camera button

The existing YAAP DeviceKeyHandler hook loads this module from the PDX217
framework resources overlay. No common framework, kernel, keylayout or HAL
modification is required for the verified GPIO mapping (FOCUS 528, CAMERA 766).

The Sony VIII application's Quick Launch control reads and writes
Settings.Secure.camera_long_press_gesture_disabled (0: launch only, 1: off).
The system handler reads the same value for the active user, defaulting to
enabled without writing over the user's preference. Only the full-press key
is handled outside camera applications, with the platform long-press timeout.
In-app capture and half-press events are passed through.

The device handler directly resolves the selected Sony camera package using
the current user's Settings preference. It issues the Sony launch source as
an application intent extra only, without dispatching a SystemUI gesture.
Locked or sleeping devices use only the secure camera action. Device policy,
SIM lock, user setup, pocket and foreground checks prevent unwanted launches.

The device jar links only against the platform framework. The existing
WindowManagerInternal interface is resolved from the parent class loader,
avoiding a build dependency on services.core. The installer checks the local
framework contracts before enabling the overlay. If the ABI is unavailable,
the handler is not loaded and normal key handling continues.

New code: Apache-2.0. No Sony binaries or source are redistributed.
