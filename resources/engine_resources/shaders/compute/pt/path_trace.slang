// The real time path tracer (docs/design/path-tracing.md, step 2). Paths start on the surfaces of the G-buffer ; the material and light model is the offline
// reference's (common/path_tracing.glsl), which the accumulated picture has to match. Drawing the next ray and tracing it are functions of their own ; the
// shading is still in the loop of TracePath, to be taken out when a path is replayed (step 4).

#include "pt_glsl.slang"
#include "pt_scene.slang"
#include "pt_lights.slang"
#include "pt_surface.slang"
#include "pt_secondary.slang"

[[vk::binding(0, 3)]] cbuffer Uniforms
{
    float4x4 uInvViewProjection;    // jittered as the G-buffer was drawn
    float3 uCameraPosition;
    float uConeSpread;              // the angle a pixel is seen under
    float3 uAmbientColor;
    float uSkyIntensity;
    float3 uSkyColor;               // without a sky box
    int uHasSky;
    int uSample;                    // samples already in the average
    int uFrame;                     // seeds the noise
    int uMaxBounces;
    int uLightCount;
    int uEmitterCount;
    float uEmitterPower;
    int uTerms;                     // LIGHTING_TERM_* of the lighting drawn
    float uFireflyClamp;            // 0 : none, which an average needs
    int uStandOnTraced;             // the traced geometry can differ from the drawn one (StandOnTracedSurface)
    int uGuides;                    // write what a denoiser needs of the first surface (images 2 to 5, else 1 x 1)
    float uMipBias;                 // of the project's samplers this frame
    int uReservoirDirect;           // the direct light of the first surface comes from the reservoirs (image 6) : ReSTIR DI (compute/rtxdi)
    int uReservoirIndirect;         // the diffuse ray of the first surface gives a sample to ReSTIR GI, whose passes add its light and finish the pixel
    int uSamplesPerPixel;           // paths of this frame, averaged
    float uIndirectIntensity;       // multiplies the light bounced between surfaces, 1 : as it is
};

[[vk::binding(65, 0)]] SamplerCube uSkyCube;

// The importance map of the sky (sky_map.slang), latitude and longitude : the CDF of the rows, and of each row's texels
[[vk::binding(38, 1)]] StructuredBuffer<float> uSkyRows;
[[vk::binding(39, 1)]] StructuredBuffer<float> uSkyTexels;
static const int SKY_WIDTH = 256;       // PathTracer::kSkyWidth, and sky_map.slang
static const int SKY_HEIGHT = 128;

[[vk::binding(0, 2)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> uOutput;          // the average ; a : how far the specular ray of the first surface went
[[vk::binding(1, 2)]] [[vk::image_format("rgba32f")]] RWTexture2D<float4> uAccumulation;    // the sum and the count

// Of the first surface, as DLSS Ray Reconstruction takes them (not sRGB encoded)
[[vk::binding(2, 2)]] [[vk::image_format("rgba8")]] RWTexture2D<float4> uDiffuseAlbedo;
[[vk::binding(3, 2)]] [[vk::image_format("rgba8")]] RWTexture2D<float4> uSpecularAlbedo;
[[vk::binding(4, 2)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> uNormalRoughness;  // world space ; a : linear roughness
[[vk::binding(5, 2)]] [[vk::image_format("r16f")]] RWTexture2D<float> uSpecularDistance;

// With uReservoirDirect : what the lights and the emissive triangles leave on the first surface, the lighting terms already applied
[[vk::binding(6, 2)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> uDirect;

// With uReservoirIndirect : a sample a pixel, row after row
[[vk::binding(43, 1)]] RWStructuredBuffer<SecondarySample> uSecondary;

#include "pt_accumulate.slang"

static const float FAR_AWAY = 65504.0;      // the largest half float : a ray that met nothing
static const float3 LUMINANCE = float3(0.2126, 0.7152, 0.0722);
static const int TERM_DIRECT = 0;
static const int TERM_DIFFUSE = 1;
static const int TERM_SPECULAR = 2;
static const int TERM_EMISSION = 3;

// --- random numbers : white noise per pixel and frame, the reference's ---

static uint rngState;

uint PcgHash(uint x)
{
    uint state = x * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float RandomFloat()
{
    rngState = PcgHash(rngState);
    return float(rngState) / 4294967296.0;
}

float2 RandomFloat2()
{
    float first = RandomFloat();
    return float2(first, RandomFloat());
}

void AddLight(inout float3 radiance, float3 light, int term)
{
    if ((uTerms & (1 << term)) != 0)
        radiance += light;
}

// --- sky ---

float3 SkyRadiance(float3 direction)
{
    return uHasSky != 0 ? uSkyCube.SampleLevel(direction, 0.0).rgb * uSkyIntensity : uSkyColor;
}

// The density, per solid angle, of the direction the importance map would give
float SkyPdf(float3 direction)
{
    float u = atan2(direction.z, direction.x) / (2.0 * PI) + 0.5;
    float v = acos(clamp(direction.y, -1.0, 1.0)) / PI;
    int row = clamp(int(v * SKY_HEIGHT), 0, SKY_HEIGHT - 1);
    int column = clamp(int(u * SKY_WIDTH), 0, SKY_WIDTH - 1);
    float inRows = uSkyRows[row] - (row > 0 ? uSkyRows[row - 1] : 0.0);
    int texel = row * SKY_WIDTH + column;
    float inRow = uSkyTexels[texel] - (column > 0 ? uSkyTexels[texel - 1] : 0.0);
    float sine = sqrt(max(1.0 - direction.y * direction.y, 1e-8));
    return inRows * inRow * float(SKY_WIDTH * SKY_HEIGHT) / (2.0 * PI * PI * sine);
}

float3 SampleSky(float2 u, out float pdf)
{
    int low = 0, high = SKY_HEIGHT - 1;
    while (low < high)
    {
        int middle = (low + high) >> 1;
        if (uSkyRows[middle] >= u.x)
            high = middle;
        else
            low = middle + 1;
    }
    int row = low;
    float before = row > 0 ? uSkyRows[row - 1] : 0.0;
    float v = (float(row) + saturate((u.x - before) / max(uSkyRows[row] - before, 1e-12))) / SKY_HEIGHT;

    int first = row * SKY_WIDTH;
    low = 0;
    high = SKY_WIDTH - 1;
    while (low < high)
    {
        int middle = (low + high) >> 1;
        if (uSkyTexels[first + middle] >= u.y)
            high = middle;
        else
            low = middle + 1;
    }
    float left = low > 0 ? uSkyTexels[first + low - 1] : 0.0;
    float across = (float(low) + saturate((u.y - left) / max(uSkyTexels[first + low] - left, 1e-12))) / SKY_WIDTH;

    float theta = v * PI;
    float phi = (across - 0.5) * 2.0 * PI;
    float3 direction = float3(sin(theta) * cos(phi), cos(theta), sin(theta) * sin(phi));
    pdf = SkyPdf(direction);
    return direction;
}

// --- next event estimation ---

// One analytic light picked uniformly, with its whole BRDF
float3 LightsDirect(Surface s, float3 viewDir, float3 F0, float offset)
{
    if (uLightCount <= 0)
        return float3(0.0);

    int index = min(int(RandomFloat() * float(uLightCount)), uLightCount - 1);
    Light light = uLights[index];

    float3 toLight;
    float distance;
    float3 incoming = SampleLight(light, s.position, RandomFloat2(), toLight, distance);

    float NdotL = dot(s.normal, toLight);
    if (NdotL <= 0.0 || dot(s.geometricNormal, toLight) <= 0.0 || dot(incoming, float3(1.0)) <= 0.0)
        return float3(0.0);
    if (light.castShadow != 0 && Occluded(s.position + s.geometricNormal * offset, toLight, distance - 2e-3))
        return float3(0.0);

    return ReflectedLight(s, viewDir, F0, toLight) * incoming * float(uLightCount);
}

// An emissive triangle picked by its power, for the diffuse lobe alone, weighted against the paths that would hit it (balance heuristic). The caller multiplies by
// the diffuse BRDF.
float3 EmittersDirect(Surface s, float lobeProbability, float offset)
{
    if (uEmitterCount <= 0 || uEmitterPower <= 0.0)
        return float3(0.0);

    float pick = RandomFloat();
    int low = 0, high = uEmitterCount - 1;
    while (low < high)
    {
        int middle = (low + high) >> 1;
        if (uEmitters[middle].v0.w >= pick)
            high = middle;
        else
            low = middle + 1;
    }
    Emitter emitter = uEmitters[low];

    float2 r = RandomFloat2();
    float root = sqrt(r.x);
    float b1 = 1.0 - root;
    float b2 = r.y * root;
    float3 p = emitter.v0.xyz * (1.0 - b1 - b2) + emitter.v1.xyz * b1 + emitter.v2.xyz * b2;

    float3 emitterNormal = cross(emitter.v1.xyz - emitter.v0.xyz, emitter.v2.xyz - emitter.v0.xyz);
    float doubleArea = length(emitterNormal);
    if (doubleArea < 2e-10)
        return float3(0.0);
    emitterNormal /= doubleArea;

    float3 d = p - s.position;
    float distance2 = dot(d, d);
    if (distance2 < 1e-8)
        return float3(0.0);
    float distance = sqrt(distance2);
    float3 wi = d / distance;

    float NdotL = dot(s.normal, wi);
    float cosEmitter = abs(dot(emitterNormal, wi));
    if (NdotL <= 0.0 || dot(s.geometricNormal, wi) <= 0.0 || cosEmitter < 1e-4)
        return float3(0.0);
    if (Occluded(s.position + s.geometricNormal * offset, wi, distance * 0.999 - 2e-3))
        return float3(0.0);

    float pdfLight = emitter.emission.w * distance2 / (uEmitterPower * cosEmitter);
    float pdfBsdf = lobeProbability * NdotL / PI;
    return emitter.emission.rgb * NdotL / (pdfLight + pdfBsdf);
}

// The same for the sky, through its importance map
float3 SkyDirect(Surface s, float lobeProbability, float offset)
{
    if (uHasSky == 0)
        return float3(0.0);

    float pdfSky;
    float3 wi = SampleSky(RandomFloat2(), pdfSky);
    float NdotL = dot(s.normal, wi);
    if (NdotL <= 0.0 || dot(s.geometricNormal, wi) <= 0.0 || pdfSky <= 0.0)
        return float3(0.0);
    if (Occluded(s.position + s.geometricNormal * offset, wi, 1e30))
        return float3(0.0);

    float pdfBsdf = lobeProbability * NdotL / PI;
    return SkyRadiance(wi) * NdotL / (pdfSky + pdfBsdf);
}

// --- sample ---

struct PathSample
{
    bool valid;             // false : the path ends here
    float3 origin;
    float3 direction;
    float3 weight;          // what the throughput is multiplied by
    float prevLobe;         // the probability of the diffuse lobe when it was drawn, 0 otherwise : how an emitter reached this way is weighted
    float3 prevNormal;
    bool specular;          // the specular or coat lobe, or glass
    float probability;      // that the diffuse lobe was drawn, the coat's share included
};

// Reflection or refraction on a transmissive surface. `previous` : the sample that led here, whose weighting goes through (light sampling saw through the glass).
PathSample SampleGlass(Surface s, float3 incoming, PathSample previous)
{
    PathSample next = previous;
    next.valid = true;
    next.specular = true;
    next.weight = float3(1.0);

    float3 viewDir = -incoming;
    bool solid = s.glass.y > 0.0;
    float3 h = s.roughness > 0.02 ? SampleGGX(s.normal, s.roughness, RandomFloat2()) : s.normal;
    if (dot(h, viewDir) <= 0.0)
        h = s.normal;

    float index = max(s.ior, 1.0);
    float eta = s.leaving ? index : 1.0 / index;
    float cosIn = clamp(dot(h, viewDir), 0.0, 1.0);
    float sin2Out = eta * eta * (1.0 - cosIn * cosIn);
    float f0 = (index - 1.0) / (index + 1.0);
    f0 *= f0;
    float F = 1.0;
    if (sin2Out < 1.0)
        F = f0 + (1.0 - f0) * pow(1.0 - (eta > 1.0 ? sqrt(1.0 - sin2Out) : cosIn), 5.0);
    // A thin wall reflects off both of its faces
    if (!solid)
        F = 2.0 * F / (1.0 + F);

    if (RandomFloat() < F)
    {
        next.direction = reflect(incoming, h);
        next.valid = dot(next.direction, s.geometricNormal) > 0.0;
        next.origin = s.position + s.geometricNormal * 1e-3;
        next.prevLobe = 0.0;
    }
    else
    {
        next.direction = solid ? refract(incoming, h, eta) : reflect(reflect(incoming, h), s.normal);
        next.valid = dot(next.direction, s.geometricNormal) < 0.0;
        next.origin = s.position - s.geometricNormal * 1e-3;
        next.weight = s.albedo;
    }
    return next;
}

// The next ray off an opaque surface : the clear coat, the specular or the diffuse lobe
PathSample SampleSurface(Surface s, float3 incoming, float3 F0, float specProbability, float offset)
{
    PathSample next;
    next.valid = false;
    next.origin = s.position + s.geometricNormal * offset;
    next.prevLobe = 0.0;
    next.prevNormal = s.normal;
    next.specular = true;
    next.probability = 0.0;

    float3 viewDir = -incoming;
    float coatProbability = 0.0;
    float coatThrough = 1.0;
    if (s.coat.x > 0.0)
    {
        float Fc = FresnelSchlick(max(dot(s.coatNormal, viewDir), 0.0), float3(0.04)).x;
        coatThrough = 1.0 - s.coat.x * Fc;
        coatProbability = clamp(s.coat.x * Fc, 0.1, 0.9);
    }
    bool coatDraw = coatProbability > 0.0 && RandomFloat() < coatProbability;
    float3 through = float3(coatDraw ? 1.0 : coatThrough / (1.0 - coatProbability));

    if (coatDraw)
    {
        float3 h = SampleGGX(s.coatNormal, s.coat.y, RandomFloat2());
        next.direction = reflect(incoming, h);
        if (dot(next.direction, s.coatNormal) <= 0.0 || dot(next.direction, s.geometricNormal) <= 0.0)
            return next;

        float Fc = FresnelSchlick(max(dot(h, viewDir), 0.0), float3(0.04)).x;
        float G = GeometrySmith(s.coatNormal, viewDir, next.direction, s.coat.y);
        float NdotV = max(dot(s.coatNormal, viewDir), 0.0);
        float NdotH = max(dot(s.coatNormal, h), 0.0);
        next.weight = float3(s.coat.x * Fc * G * max(dot(next.direction, h), 0.0) / max(NdotV * NdotH * coatProbability, 1e-4));
    }
    else if (RandomFloat() < specProbability)
    {
        float3 h = SampleGGX(s.normal, s.roughness, RandomFloat2());
        next.direction = reflect(incoming, h);
        if (dot(next.direction, s.normal) <= 0.0 || dot(next.direction, s.geometricNormal) <= 0.0)
            return next;

        float3 F = FresnelSchlick(max(dot(h, viewDir), 0.0), F0);
        float G = GeometrySmith(s.normal, viewDir, next.direction, s.roughness);
        float NdotV = max(dot(s.normal, viewDir), 0.0);
        float NdotH = max(dot(s.normal, h), 0.0);
        next.weight = through * (F * G * max(dot(next.direction, h), 0.0)) / max(NdotV * NdotH * specProbability, 1e-4) * EnergyCompensation(F0, GGXDirectionalAlbedo(NdotV, s.roughness));
    }
    else
    {
        next.direction = CosineSampleHemisphere(s.normal, RandomFloat2());
        float aboveGeometry = dot(next.direction, s.geometricNormal);
        if (aboveGeometry < 0.05)
            next.direction = normalize(next.direction + s.geometricNormal * (0.05 - aboveGeometry));

        next.weight = through * (float3(1.0) - F0) * (1.0 - s.metallic) * s.albedo / max(1.0 - specProbability, 1e-4);
        next.prevLobe = 1.0 - specProbability;
        next.specular = false;
        next.probability = (1.0 - specProbability) * (1.0 - coatProbability);
    }
    next.valid = true;
    return next;
}

// --- the path ---

// The light that reaches the camera from the surface `s`, seen along `incoming`
float3 TracePath(Surface s, float3 incoming, float firstOffset, float3 reservoirDirect, out float specularDistance, out SecondarySample secondary)
{
    secondary = (SecondarySample)0;
    bool resampled = false;         // from the second surface on, what is gathered is the sample's radiance
    float3 before = float3(0.0);
    float3 radiance = float3(0.0);
    float3 throughput = float3(1.0);
    float coneWidth = uConeSpread * length(s.position - uCameraPosition);
    float offset = firstOffset;
    int term = TERM_EMISSION;
    specularDistance = 0.0;

    PathSample next;
    next.prevLobe = 0.0;
    next.prevNormal = float3(0.0, 1.0, 0.0);
    bool fromFirst = false;         // the lobe was drawn on the first surface (glass lets the mark through, as it does the lobe)
    bool diffuseBounced = false;    // a diffuse ray was followed : what the surfaces after it gather is indirect light
    bool indirectScaled = false;    // uIndirectIntensity is in the throughput, or left to ReSTIR GI

    AddLight(radiance, s.emission, TERM_EMISSION);

    for (int bounce = 0; bounce < uMaxBounces; bounce++)
    {
        float3 viewDir = -incoming;
        float3 F0 = lerp(float3(0.04), s.albedo, s.metallic);
        bool last = bounce == uMaxBounces - 1;

        // shade
        if (bounce == 0)
            AddLight(radiance, throughput * s.albedo * uAmbientColor, TERM_DIFFUSE);

        bool glass = s.glass.x > 0.0 && RandomFloat() < s.glass.x * (1.0 - s.metallic);
        // Here rather than at the bounce : the sky and the emitters the diffuse ray itself met, through glass too, are the other half of a direct light
        if (diffuseBounced && !indirectScaled && !glass)
        {
            throughput *= uIndirectIntensity;
            indirectScaled = true;
        }
        if (glass)
        {
            if (bounce == 0)
                term = TERM_SPECULAR;
            next = SampleGlass(s, incoming, next);
        }
        else
        {
            // Lobe drawn in proportion to what each reflects : the same mean whatever the probability, the least noise with this one
            float specWeight = dot(SpecularAlbedoApprox(F0, s.roughness, max(dot(s.normal, viewDir), 0.0)), LUMINANCE);
            float diffuseWeight = dot((float3(1.0) - F0) * (1.0 - s.metallic) * s.albedo, LUMINANCE);
            float specProbability = clamp(specWeight / max(specWeight + diffuseWeight, 1e-4), 0.04, 0.95);

            float3 diffuse = DiffuseBrdf(s, F0);
            int diffuseTerm = bounce == 0 ? TERM_DIFFUSE : term;
            bool reservoirs = bounce == 0 && uReservoirDirect != 0;
            if (reservoirs)
                radiance += reservoirDirect;
            else
                AddLight(radiance, throughput * diffuse * EmittersDirect(s, 1.0 - specProbability, offset), diffuseTerm);
            // Not at the last surface : no path goes on from it to hit the sky, which the reference therefore does not see from there
            if (!last)
                AddLight(radiance, throughput * diffuse * SkyDirect(s, 1.0 - specProbability, offset), diffuseTerm);
            if (!reservoirs)
                AddLight(radiance, throughput * LightsDirect(s, viewDir, F0, offset), bounce == 0 ? TERM_DIRECT : term);

            // sample
            next = SampleSurface(s, incoming, F0, specProbability, offset);
            fromFirst = bounce == 0;
            if (bounce == 0)
                term = next.specular ? TERM_SPECULAR : TERM_DIFFUSE;
        }

        if (!next.valid || last)
            break;
        throughput *= next.weight;
        diffuseBounced = diffuseBounced || !next.specular;

        if (bounce > 3)
        {
            float survive = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.05, 0.95);
            if (RandomFloat() > survive)
                break;
            throughput /= survive;
        }

        // trace
        float3 origin = next.origin;
        incoming = next.direction;
        Hit hit;
        bool found = TraceClosest(origin, incoming, 1e30, hit);
        if (bounce == 0 && next.specular)
            specularDistance = found ? min(hit.t, FAR_AWAY) : FAR_AWAY;

        if (!found)
        {
            float weight = 1.0;
            if (uHasSky != 0 && next.prevLobe > 0.0)
            {
                float pdfBsdf = next.prevLobe * max(dot(incoming, next.prevNormal), 0.0) / PI;
                weight = pdfBsdf / max(pdfBsdf + SkyPdf(incoming), 1e-12);
            }
            AddLight(radiance, throughput * SkyRadiance(incoming) * weight, term);
            break;
        }

        coneWidth += uConeSpread * hit.t;
        s = LoadSurface(hit, origin, incoming, coneWidth);
        offset = 1e-3;
        if (s.leaving && s.glass.z > 0.0)
            throughput *= pow(max(s.attenuation, float3(1e-4)), float3(hit.t / s.glass.z));

        float weight = 1.0;
        float luminance = dot(s.emission, LUMINANCE);
        if (next.prevLobe > 0.0 && s.listed && luminance > 0.0 && s.area > 1e-10 && uEmitterPower > 0.0)
        {
            float cosEmitter = max(abs(dot(s.geometricNormal, incoming)), 1e-4);
            float pdfLight = luminance * hit.t * hit.t / (uEmitterPower * cosEmitter);
            float pdfBsdf = next.prevLobe * max(dot(incoming, next.prevNormal), 0.0) / PI;
            weight = pdfBsdf / max(pdfBsdf + pdfLight, 1e-12);
            // The reservoirs have the whole of the emitters' diffuse light on the first surface
            if (fromFirst && uReservoirDirect != 0)
                weight = 0.0;
        }
        AddLight(radiance, throughput * s.emission * weight, term);

        if (uReservoirIndirect != 0 && bounce == 0 && fromFirst && !next.specular)
        {
            secondary.position = s.position;
            secondary.normal = PackNormal(s.geometricNormal);
            secondary.pdf = next.probability * max(dot(incoming, next.prevNormal), 0.0) / PI;
            resampled = true;
            indirectScaled = true;
            before = radiance;
            radiance = float3(0.0);
            throughput = float3(1.0);
        }
    }

    if (resampled)
    {
        float luminance = dot(radiance, LUMINANCE);
        if (uFireflyClamp > 0.0 && luminance > uFireflyClamp)
            radiance *= uFireflyClamp / luminance;
        secondary.radiance = any(isnan(radiance)) || any(isinf(radiance)) ? float3(0.0) : radiance;
        return before;
    }
    return radiance;
}

// --- the pixel ---

[numthreads(8, 8, 1)]
[shader("compute")]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    uint width, height;
    uOutput.GetDimensions(width, height);
    if (id.x >= width || id.y >= height)
        return;
    rngState = PcgHash(PcgHash(id.x * 1973u + id.y * 9277u) + uint(uFrame) * 26699u + 1u);
    textureLodOffset = -uMipBias;

    float3 radiance = float3(0.0);
    float specularDistance = 0.0;
    SecondarySample secondary = (SecondarySample)0;
    float3 diffuseAlbedo = float3(0.5);     // the sky's
    float3 specularAlbedo = float3(0.0);
    float4 normalRoughness = float4(0.0);
    Surface surface;
    float3 incoming;
    float offset;
    int kind = LoadPrimary(int2(id.xy), float2(width, height), uInvViewProjection, uCameraPosition, uStandOnTraced != 0, surface, incoming, offset);
    if (kind == PIXEL_SKY)
    {
        // The sky box is drawn over by the forward pass ; without one, this is the sky the paths see
        if (uHasSky == 0)
            AddLight(radiance, uSkyColor, TERM_EMISSION);
        specularDistance = FAR_AWAY;
    }
    else if (kind == PIXEL_SURFACE)
    {
        float3 direct = uReservoirDirect != 0 ? uDirect[id.xy].rgb : float3(0.0);
        // The guides and the sample ReSTIR GI takes are the first path's. The others leave out the same light it brings back, so the average holds.
        int paths = max(uSamplesPerPixel, 1);
        for (int i = 0; i < paths; i++)
        {
            float distance;
            SecondarySample found;
            radiance += TracePath(surface, incoming, offset, direct, distance, found);
            if (i == 0)
            {
                specularDistance = distance;
                secondary = found;
            }
        }
        radiance /= float(paths);

        if (uGuides != 0)
        {
            diffuseAlbedo = surface.albedo * (1.0 - surface.metallic);
            specularAlbedo = SpecularAlbedoApprox(lerp(float3(0.04), surface.albedo, surface.metallic), surface.roughness, max(dot(surface.normal, -incoming), 0.0));
            normalRoughness = float4(surface.normal, surface.roughness);
        }
    }

    if (uGuides != 0)
    {
        uDiffuseAlbedo[id.xy] = float4(diffuseAlbedo, 1.0);
        uSpecularAlbedo[id.xy] = float4(specularAlbedo, 1.0);
        uNormalRoughness[id.xy] = normalRoughness;
        uSpecularDistance[id.xy] = specularDistance;
    }

    if (uReservoirIndirect != 0)
    {
        // ReSTIR GI adds its light, then clamps and averages
        uSecondary[id.y * width + id.x] = secondary;
        uOutput[id.xy] = float4(any(isnan(radiance)) || any(isinf(radiance)) ? float3(0.0) : radiance, specularDistance);
        return;
    }
    Accumulate(id.xy, radiance, specularDistance);
}
