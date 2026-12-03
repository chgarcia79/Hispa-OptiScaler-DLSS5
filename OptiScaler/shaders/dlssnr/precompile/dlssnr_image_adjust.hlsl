// Live SDR picture adjustments pass (Exposure, Brightness, Contrast, Gamma, Saturation).
// Kept isolated from dlssnr.hlsl so the core NR shader remains untouched and zero-cost when neutral.
#ifdef VK_MODE
[[vk::binding(0, 0)]]
#endif
cbuffer AdjustParams : register(b0)
{
    uint gWidth;
    uint gHeight;
    float gExposure;
    float gBrightness;
    float gContrast;
    float gInvGamma;
    float gSaturation;
    uint gReserved;
};

#ifdef VK_MODE
[[vk::binding(5, 0)]]
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> gTarget : register(u0);

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gWidth || id.y >= gHeight)
        return;

    float4 px = gTarget[id.xy];
    float3 c = px.rgb;

    c *= exp2(gExposure);
    c += gBrightness;
    c = (c - 0.5f) * gContrast + 0.5f;
    c = max(c, 0.0f);
    c = pow(c, gInvGamma);

    float luma = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
    c = lerp(luma.xxx, c, gSaturation);

    c = float3(isfinite(c.x) ? c.x : 0.0f, isfinite(c.y) ? c.y : 0.0f, isfinite(c.z) ? c.z : 0.0f);
    gTarget[id.xy] = float4(saturate(c), px.a);
}
