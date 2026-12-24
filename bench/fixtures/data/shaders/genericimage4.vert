// [COMBO] {"material":"ui_transform","combo":"TRANSFORM","default":0}
// [COMBO] {"material":"ui_lighting","combo":"LIGHTING","default":0}
// [COMBO] {"material":"ui_mask","combo":"MASK","default":0}
#include "common/lighting.h"
#include "common/blending.h"

uniform mat4 g_ModelViewProjectionMatrix;
uniform float g_Time;
attribute vec3 a_Position;
attribute vec2 a_TexCoord;
varying vec2 v_TexCoord;
void main() {
    vec3 pos = a_Position;
    pos.x += sin(g_Time + pos.y * 0.02) * 0.10;
    gl_Position = g_ModelViewProjectionMatrix * vec4(pos, 1.0);
    v_TexCoord = a_TexCoord;
}
