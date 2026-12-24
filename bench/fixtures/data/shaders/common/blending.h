// Shared clean-room blend helpers
vec3 blendScreen(vec3 base, vec3 top) { return 1.0 - (1.0 - base) * (1.0 - top); }
vec3 blendMultiply(vec3 base, vec3 top) { return base * top; }
vec3 blendOverlay(vec3 base, vec3 top) {
    return mix(2.0 * base * top, 1.0 - 2.0 * (1.0 - base) * (1.0 - top), step(0.5, base));
}
