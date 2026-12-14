// Fullscreen pass: reads the HDR radiance buffer, tonemaps it and encodes it as sRGB
// (the swapchain is UNORM so that Dear ImGui's colors come out right).
import shared;

[[vk::binding(0, 0)]] ConstantBuffer<FrameParams> params;
[[vk::binding(1, 0)]] StructuredBuffer<float4> radianceBuffer;

struct VertexOutput
{
    float4 position : SV_Position;
};

[shader("vertex")]
VertexOutput vsMain(uint vertexId: SV_VertexID)
{
    // One triangle that covers the whole viewport.
    float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    VertexOutput output;
    output.position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    return output;
}

// ACES filmic approximation (Narkowicz 2015).
float3 tonemap(float3 x)
{
    x *= 0.6; // The fit expects this exposure scale.
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

float3 linearToSrgb(float3 c)
{
    return select(c <= 0.0031308, 12.92 * c, 1.055 * pow(c, 1.0 / 2.4) - 0.055);
}

[shader("fragment")]
float4 fsMain(VertexOutput input) : SV_Target
{
    uint2 pixel = uint2(input.position.xy);
    float3 color = radianceBuffer[pixelIndex(pixel, params.resolution)].rgb;
    return float4(linearToSrgb(tonemap(color)), 1.0);
}
