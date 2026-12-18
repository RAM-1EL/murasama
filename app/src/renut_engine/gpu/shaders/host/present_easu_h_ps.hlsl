// Switch 2 (2026-12-14): the half-precision build of present_easu_ps (renut_fsr_fp16: FsrEasuH, twice the rate on
// Ampere), compiled with -enable-16bit-types; the same algorithm otherwise.
// AMD FidelityFX FSR 1, first pass (EASU: edge-adaptive spatial upscaling), from the game's
// frame to an intermediate target of the output's size. ffx/ is AMD's code (MIT, ffx/LICENSE-FidelityFX-FSR.txt).
// present_vs maps the output to the frame's share of the texture (scale/translate), so the input pixel position of
// this output pixel's centre is uv * the texture's size - 0.5: given to FsrEasuF as con0.zw, with ip 0 and con0.xy 0
// (FsrEasuCon's con0 only serves to compute exactly that).
#include "utility.hlsli"

#define A_GPU 1
#define A_HLSL 1
#define A_HALF 1
#define A_HLSL_6_2 1
#include "ffx/ffx_a.h"

#define FSR_EASU_H 1
AH4 FsrEasuRH(AF2 p) { return AH4(g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].GatherRed(g_Samplers[NonUniformResourceIndex(g_Push.samplerIndex)], p)); }
AH4 FsrEasuGH(AF2 p) { return AH4(g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].GatherGreen(g_Samplers[NonUniformResourceIndex(g_Push.samplerIndex)], p)); }
AH4 FsrEasuBH(AF2 p) { return AH4(g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].GatherBlue(g_Samplers[NonUniformResourceIndex(g_Push.samplerIndex)], p)); }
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
    const float2 size = float2(w, h);
    const float2 rcp = 1.0 / size;
    const AU4 con0 = AU4(0u, 0u, asuint(input.uv.x * size.x - 0.5), asuint(input.uv.y * size.y - 0.5));
    const AU4 con1 = asuint(float4(rcp.x, rcp.y, rcp.x, -rcp.y));
    const AU4 con2 = asuint(float4(-rcp.x, 2.0 * rcp.y, rcp.x, 2.0 * rcp.y));
    const AU4 con3 = asuint(float4(0.0, 4.0 * rcp.y, 0.0, 0.0));
    AH3 color;
    FsrEasuH(color, AU2(0u, 0u), con0, con1, con2, con3);
    return float4(float3(color), 1.0);
}
