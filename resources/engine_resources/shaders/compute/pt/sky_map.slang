// The importance map of the sky the path tracer draws directions from (path_trace.slang) : how bright each part of the sky is, by latitude and longitude, as
// CDFs. Two passes : the texels of each row, then the rows. Built when the sky changes.

static const float PI = 3.14159265359;
static const int SKY_WIDTH = 256;       // PathTracer::kSkyWidth, and path_trace.slang
static const int SKY_HEIGHT = 128;

[[vk::binding(0, 3)]] cbuffer Uniforms
{
    int uPass;
};

[[vk::binding(65, 0)]] SamplerCube uSkyCube;                // PathTracer's unit and binding points
[[vk::binding(38, 1)]] RWStructuredBuffer<float> uSkyRows;
[[vk::binding(39, 1)]] RWStructuredBuffer<float> uSkyTexels;

float Luminance(int column, int row)
{
    float sum = 0.0;
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++)
        {
            float theta = (float(row) + (float(y) + 0.5) / 4.0) / SKY_HEIGHT * PI;
            float phi = ((float(column) + (float(x) + 0.5) / 4.0) / SKY_WIDTH - 0.5) * 2.0 * PI;
            float3 direction = float3(sin(theta) * cos(phi), cos(theta), sin(theta) * sin(phi));
            sum += dot(uSkyCube.SampleLevel(direction, 0.0).rgb, float3(0.2126, 0.7152, 0.0722));
        }
    return max(sum / 16.0, 0.0);
}

[numthreads(64, 1, 1)]
[shader("compute")]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    if (uPass == 0)
    {
        int row = int(id.x);
        if (row >= SKY_HEIGHT)
            return;

        // A texel near a pole covers less of the sphere
        float sine = sin((float(row) + 0.5) / SKY_HEIGHT * PI);
        int first = row * SKY_WIDTH;
        float sum = 0.0;
        for (int column = 0; column < SKY_WIDTH; column++)
        {
            sum += Luminance(column, row) * sine;
            uSkyTexels[first + column] = sum;
        }
        for (int column = 0; column < SKY_WIDTH; column++)
            uSkyTexels[first + column] = sum > 0.0 ? uSkyTexels[first + column] / sum : float(column + 1) / SKY_WIDTH;
        uSkyRows[row] = sum;
    }
    else if (id.x == 0)
    {
        float sum = 0.0;
        for (int row = 0; row < SKY_HEIGHT; row++)
        {
            sum += uSkyRows[row];
            uSkyRows[row] = sum;
        }
        for (int row = 0; row < SKY_HEIGHT; row++)
            uSkyRows[row] = sum > 0.0 ? uSkyRows[row] / sum : float(row + 1) / SKY_HEIGHT;
    }
}
