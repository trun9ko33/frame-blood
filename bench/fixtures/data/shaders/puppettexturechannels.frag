// [COMBO] {"material":"ui_skinning","combo":"SKINNING","default":0}
// [COMBO] {"material":"ui_channelmap","combo":"CHANNELMAP","default":0}
// [COMBO] {"material":"ui_blendmode","combo":"BLENDMODE","default":0}
#include "common/lighting.h"
#include "common/blending.h"

#if CHANNELMAP
uniform sampler2D g_Texture1; // blend channelmap
uniform vec4 g_ChannelWeights;
#endif

uniform sampler2D g_Texture0;
uniform float g_Time;
uniform float g_AudioSpectrum64Left[64];
varying vec2 v_TexCoord;
void main() {
    vec2 uv = v_TexCoord + vec2(sin(g_Time * 0.5 + v_TexCoord.y * 6.28318) * 0.005, 0.0);
    vec4 tex = texture2D(g_Texture0, uv);
    float audio = g_AudioSpectrum64Left[0];
    vec3 col = tex.rgb * (0.85 + 0.15 * audio);
    gl_FragColor = vec4(col, tex.a);
}
