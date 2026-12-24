'use strict';
export function update(value) {
    const t = engine.runtime;
    return new Vec3(
        960.0 + Math.sin(t * 0.8) * 18.0,
        540.0 + Math.cos(t * 0.6) * 10.0,
        Math.sin(t * 0.4) * 5.0
    );
}
