# Xperia VIII app compatibility
Donor: Xperia 1 VIII 73.1.A.2.100/API 37. Original Sony components retain their
licenses. Pdx217 profile uses conservative device capabilities and the existing
tutorial assets. PRO-I temperature sensor is selected where the donor uses
virtual_skin. No global model or product properties are changed.

The input boost bridge exposes only the stock PRO-I reset operation, using
the existing Qualcomm perfd client and releasing the lock on client death.
It does not change CPU/GPU clocks or thermal limits. IDD remains inactive.
Unsupported SCREENOFF and SCREENOFF-CHARGING use cases fall back only to
the existing PRO-I DEFAULT use case when it is advertised by the HAL.
Unknown use cases otherwise remain unsupported.
