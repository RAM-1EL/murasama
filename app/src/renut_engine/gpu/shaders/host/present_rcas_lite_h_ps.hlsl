// Switch 2 (2026-12-14): the light FSR (renut_fsr_light): AMD's RCAS sharpening applied straight to the bilinear
// upscale of the game's frame, in one pass on the swapchain, instead of EASU into a 1080p target then RCAS. Each of
// RCAS's five loads is a bilinear sample of the frame at that output pixel's position (one output pixel apart, through
// the uv's screen derivatives), so no intermediate target is written or read. Half precision, as present_rcas_h_ps.
// present_vs maps the output to the frame's share of the texture (as for EASU). The sampler is the linear clamp one
// (slot 0, kLinearClampSamplerSlot); samplerIndex carries the sharpness, in thousandths of a stop; param0 the gamma,
// param1 the gamma ramp's slot (as present_rcas_ps).
#include "utility.hlsli"

#define A_GPU 1
#define A_HLSL 1
#define A_HALF 1
#define A_HLSL_6_2 1
#include "ffx/ffx_a.h"

static float2 g_CenterUv;
static float2 g_PixelUv;
static int2 g_CenterPixel;

#define FSR_RCAS_H 1
AH4 FsrRcasLoadH(ASW2 p)
{
    const float2 uv = g_CenterUv + float2(int2(p) - g_CenterPixel) * g_PixelUv;
    return AH4(g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].SampleLevel(g_Samplers[0], uv, 0.0));
}
void FsrRcasInputH(inout AH1 r, inout AH1 g, inout AH1 b) {}
#include "ffx/ffx_fsr1.h"

struct PSInput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

float4 main(PSInput input) : SV_Target0
{
    g_CenterUv = input.uv;
    g_PixelUv = float2(ddx(input.uv).x, ddy(input.uv).y);
    g_CenterPixel = int2(input.position.xy);
    const AU4 con = AU4(asuint(exp2(-float(g_Push.samplerIndex) / 1000.0)), 0u, 0u, 0u);
    AH1 hr, hg, hb;
    FsrRcasH(hr, hg, hb, AU2(g_CenterPixel), con);
    float4 color = float4(float(hr), float(hg), float(hb), 1.0);
    const uint ramp = asuint(g_Push.param1);
    if (ramp != 0u)
    {
        const uint3 i = uint3(saturate(color.rgb) * 255.0 + 0.5);
        color.rgb = float3(g_Textures[NonUniformResourceIndex(ramp)].Load(int3(i.x, 0, 0)).x,
                           g_Textures[NonUniformResourceIndex(ramp)].Load(int3(i.y, 0, 0)).y,
                           g_Textures[NonUniformResourceIndex(ramp)].Load(int3(i.z, 0, 0)).z);
    }
    if (g_Push.param0 != 1.0)
        color.rgb = pow(saturate(color.rgb), g_Push.param0);
    return float4(color.rgb, 1.0);
}
