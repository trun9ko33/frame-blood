// [COMBO] {"material":"ui_vertical","combo":"VERTICAL","default":1}
// [COMBO] {"material":"ui_kernel","combo":"KERNEL","default":1}
#include "common/blending.h"

uniform mat4 g_ModelViewProjectionMatrix;
uniform float g_Time;
attribute vec3 a_Position;
attribute vec2 a_TexCoord;
varying vec2 v_TexCoord;
void main() {
    vec3 pos = a_Position;
    pos.x += sin(g_Time + pos.y * 0.02) * 0.60;
    gl_Position = g_ModelViewProjectionMatrix * vec4(pos, 1.0);
    v_TexCoord = a_TexCoord;
}
