// [COMBO] {"material":"ui_skinning","combo":"SKINNING","default":0}
// [COMBO] {"material":"ui_channelmap","combo":"CHANNELMAP","default":0}
// [COMBO] {"material":"ui_blendmode","combo":"BLENDMODE","default":0}
#include "common/lighting.h"
#include "common/blending.h"

#if SKINNING
uniform mat4x3 g_Bones[21];
attribute vec4 a_BlendIndices;
attribute vec4 a_BlendWeights;
#endif

uniform mat4 g_ModelViewProjectionMatrix;
uniform float g_Time;
attribute vec3 a_Position;
attribute vec2 a_TexCoord;
varying vec2 v_TexCoord;
void main() {
    vec3 pos = a_Position;
    pos.x += sin(g_Time + pos.y * 0.02) * 0.30;
    gl_Position = g_ModelViewProjectionMatrix * vec4(pos, 1.0);
    v_TexCoord = a_TexCoord;
}
