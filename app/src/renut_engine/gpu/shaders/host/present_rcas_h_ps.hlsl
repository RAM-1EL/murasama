// Switch 2 (2026-12-14): the half-precision build of present_rcas_ps (renut_fsr_fp16: FsrRcasH), compiled with
// -enable-16bit-types; the gamma ramp and gamma stay in full precision.
// AMD FidelityFX FSR 1, second pass (RCAS: robust contrast-adaptive sharpening), from the
// EASU target to the swapchain, then the scan-out's gamma ramp and gamma (as present_ps). The draw covers the target
// (scale 1, translate 0): the texel is uv * its size. samplerIndex carries the sharpness, in thousandths of a stop
// (0 = the most; RCAS reads with Load, not with a sampler).
#include "utility.hlsli"

#define A_GPU 1
#define A_HLSL 1
#define A_HALF 1
#define A_HLSL_6_2 1
#include "ffx/ffx_a.h"

#define FSR_RCAS_H 1
AH4 FsrRcasLoadH(ASW2 p) { return AH4(g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(p, 0))); }
void FsrRcasInputH(inout AH1 r, inout AH1 g, inout AH1 b) {}
#include "ffx/ffx_fsr1.h"

struct PSInput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

float4 main(PSInput input) : SV_Target0
{
    uint w, h;
    g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].GetDimensions(w, h);
    const uint2 ip = min(uint2(input.uv * float2(w, h)), uint2(w - 1u, h - 1u));
    const AU4 con = AU4(asuint(exp2(-float(g_Push.samplerIndex) / 1000.0)), 0u, 0u, 0u);
    AH1 hr, hg, hb;
    FsrRcasH(hr, hg, hb, ip, con);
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
