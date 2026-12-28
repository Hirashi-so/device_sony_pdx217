# PRO-I power compatibility

The charger service is from Xperia PRO-I 61.2.F.0.256 and retains its original
HIDL 1.1 interface, properties and init handlers. The existing device manifest
already declares the service. No thermal thresholds or charging limits change.

StaminaLevel is from Xperia VIII 73.1.A.2.100. It uses the existing SuperStamina
provider and Android Battery Saver, rather than a second independent switch.

Battery Care uses the PRO-I SmartCharger and its original MiscTA API and JNI
dependencies. VIII's AIDL V4 charger requires different hardware capabilities.
HS Power Control uses the original GE_CHARGE receiver and SUSPEND/THRESHOLD extras.

Game Enhancer performs a non-waiting lookup to prevent a missing HAL from
blocking its main thread. The actual HAL is restored, not emulated.

Sony firmware components retain their original ownership and license terms.
Device integration code is Apache-2.0. Do not redistribute proprietary binaries
without authorization.
