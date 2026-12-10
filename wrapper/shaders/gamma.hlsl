// The game's gamma ramp (brightness, contrast, gamma of its options) applied to its picture, as a monitor's ramp
// would: s0 the picture, s1 a 256x1 table (r, g, b). Compiled into ../src/gamma_ps.h (kept in git) with:
//   fxc /nologo /T ps_2_0 /E main /Vn g_gamma_ps /Fh ..\src\gamma_ps.h gamma.hlsl
sampler2D picture : register(s0);
sampler2D ramp : register(s1);

float4 main(float2 uv : TEXCOORD0) : COLOR
{
    float3 c = tex2D(picture, uv).rgb * (255.0 / 256.0) + 0.5 / 256.0;
    return float4(tex2D(ramp, float2(c.r, 0.5)).r, tex2D(ramp, float2(c.g, 0.5)).g, tex2D(ramp, float2(c.b, 0.5)).b, 1.0);
}
