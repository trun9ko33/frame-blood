// frame-blood GPU color adjustment shader (used only when brightness / contrast /
// saturation / hue / gamma differ from identity; identity frames skip this pass).
// Mirrors fb::apply_color_adjust_bgra() from fb_ui_shared.hpp exactly.
//
// Build (once, offline):
//   fxc /nologo /T vs_5_0 /E VSMain /O3 /WX /Vn kFbColorVS /Fh fb_color_vs.h fb_color.hlsl
//   fxc /nologo /T ps_5_0 /E PSMain /O3 /WX /Vn kFbColorPS /Fh fb_color_ps.h fb_color.hlsl

cbuffer ColorParams : register(b0)
{
    float4 p0; // x = brightness, y = contrast, z = saturation, w = 1 / gamma
    float4 p1; // x = hue cos, y = hue sin, z = hue enabled (0/1), w = unused
    float4 p2; // xy = source UV origin, zw = source UV scale (destination region in stage)
};

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}

Texture2D<float4> srcTex : register(t0);
SamplerState srcSmp : register(s0);

float4 PSMain(VSOut i) : SV_Target
{
    float2 uv = p2.xy + i.uv * p2.zw;
    float3 c = srcTex.Sample(srcSmp, uv).rgb;

    // Same order as fb::apply_color_adjust_bgra().
    c = c * p0.x;                       // brightness
    c = (c - 0.5) * p0.y + 0.5;         // contrast
    c = saturate(c);                    // clamp before gamma
    c = pow(c, p0.w);                   // gamma (exponent = 1 / gamma)

    float l = dot(c, float3(0.2126, 0.7152, 0.0722));
    c = l + (c - l) * p0.z;             // saturation

    if (p1.z > 0.5)
    {
        float hc = p1.x, hs = p1.y;
        float r = c.r, g = c.g, b = c.b;
        float nr = r * (0.213 + hc * 0.787 - hs * 0.213)
                 + g * (0.715 - hc * 0.715 - hs * 0.715)
                 + b * (0.072 - hc * 0.072 + hs * 0.928);
        float ng = r * (0.213 - hc * 0.213 + hs * 0.143)
                 + g * (0.715 + hc * 0.285 + hs * 0.140)
                 + b * (0.072 - hc * 0.072 - hs * 0.283);
        float nb = r * (0.213 - hc * 0.213 - hs * 0.787)
                 + g * (0.715 - hc * 0.715 + hs * 0.715)
                 + b * (0.072 + hc * 0.928 + hs * 0.072);
        c = float3(nr, ng, nb);
    }
    return float4(saturate(c), 1.0);
}
