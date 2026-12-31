// The last step of a pixel : clamped, averaged with the frames before it, written out. Needs uOutput, uAccumulation, uSample, uFireflyClamp.

void Accumulate(uint2 at, float3 radiance, float specularDistance)
{
    if (any(isnan(radiance)) || any(isinf(radiance)))
        radiance = float3(0.0);
    float luminance = dot(radiance, float3(0.2126, 0.7152, 0.0722));
    if (uFireflyClamp > 0.0 && luminance > uFireflyClamp)
        radiance *= uFireflyClamp / luminance;

    float4 sum = uSample > 0 ? uAccumulation[at] : float4(0.0);
    sum += float4(radiance, 1.0);
    uAccumulation[at] = sum;
    uOutput[at] = float4(sum.rgb / sum.a, specularDistance);
}
