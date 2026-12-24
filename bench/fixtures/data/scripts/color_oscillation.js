'use strict';
export function update(value) {
    const t = engine.runtime;
    const r = 0.5 + 0.5 * Math.sin(t * 1.1);
    const g = 0.5 + 0.5 * Math.sin(t * 1.3 + 2.094);
    const b = 0.5 + 0.5 * Math.sin(t * 1.7 + 4.188);
    return new Vec3(r, g, b);
}
