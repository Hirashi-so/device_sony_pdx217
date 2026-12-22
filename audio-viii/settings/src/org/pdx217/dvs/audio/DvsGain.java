// SPDX-License-Identifier: Apache-2.0
package org.pdx217.dvs.audio;

final class DvsGain {
    private DvsGain() {}

    static float fromDecibels(float db) {
        // IV AudioPolicyManager uses expf(dB * log(10) / 20).
        if (!Float.isFinite(db) || db <= -758.0f) return 0f;
        return Math.min(1f, (float) Math.exp(db * 0.1151290014386177f));
    }
}
