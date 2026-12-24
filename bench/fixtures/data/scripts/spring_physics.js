'use strict';
let pos = 0.0;
let vel = 0.0;
export function update(value) {
    const target = engine.cursorScreenPosition.x - 0.5;
    const dt = Math.min(engine.frametime || 0.033, 0.05);
    const k = 120.0;
    const damp = 14.0;
    vel += ((target - pos) * k - vel * damp) * dt;
    pos += vel * dt;
    return value + pos * 40.0;
}
