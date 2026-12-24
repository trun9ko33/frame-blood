'use strict';
const bars = engine.registerAudioBuffers(64);
export function update(value) {
    let sum = 0.0;
    for (let i = 0; i < 64; i++) {
        const s = (bars.average[i] || 0.0) * (1.0 + i * 0.03);
        sum += Math.min(1.0, s);
    }
    return sum / 64.0;
}
