// Shared clean-room lighting helpers
uniform vec3 g_LightColor[4];
uniform vec4 g_LightPosition[4];
vec3 calcPointLight(vec3 worldPos, vec3 normal, vec3 lightPos, vec3 color, float radius) {
    vec3 delta = lightPos - worldPos;
    float d = length(delta);
    float att = clamp(1.0 - d / max(radius, 0.001), 0.0, 1.0);
    return color * (att * att) * max(dot(normal, normalize(delta)), 0.0);
}
