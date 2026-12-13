/**
 * @file class1/deferred/idWeatherFogNoiseC.glsl
 * @brief <ID> Weather fog: the 64^3 noise its wisps are shaped by (Aurora fog.rs noise_texels), made once.
 *
 * Part of Five's custom Firestorm fork. Built by idweatherrender.cpp with its #version line in front.
 * Pass 0 finds the lowest and highest value, pass 1 stores each stretched to 0..1 between them.
 */

layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;

layout(binding = 0, r32ui) uniform coherent uimage2D id_fog_noise_range;   // x: lowest, y: highest (value + 4 as bits)
layout(binding = 1, r8) uniform writeonly image3D id_fog_noise_out;

uniform int id_fog_noise_pass;

const float ID_TAU = 6.28318530718;
const float ID_RANGE_LIFT = 4.0;

uint idHash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

uint idHash3(uint x, uint y, uint z, uint seed)
{
    return idHash(x ^ idHash(y ^ idHash(z ^ idHash(seed))));
}

vec3 idGradient(uint x, uint y, uint z, uint seed)
{
    uint h = idHash3(x, y, z, seed);
    float a = float(h & 0xffffu) / 65535.0 * ID_TAU;
    float c = float(h >> 16) / 65535.0 * 2.0 - 1.0;
    float s = sqrt(max(1.0 - c * c, 0.0));
    return vec3(s * cos(a), s * sin(a), c);
}

int idWrap(int v, int period)
{
    return ((v % period) + period) % period;
}

float idGradientNoise(vec3 p, int period, uint seed)
{
    vec3 i = floor(p);
    vec3 f = p - i;
    vec3 fade = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    ivec3 c = ivec3(i);
    float corners[8];
    for (int k = 0; k < 8; ++k)
    {
        ivec3 o = ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
        vec3 g = idGradient(uint(idWrap(c.x + o.x, period)), uint(idWrap(c.y + o.y, period)), uint(idWrap(c.z + o.z, period)), seed);
        corners[k] = dot(g, f - vec3(o));
    }
    float x0 = mix(corners[0], corners[1], fade.x);
    float x1 = mix(corners[2], corners[3], fade.x);
    float x2 = mix(corners[4], corners[5], fade.x);
    float x3 = mix(corners[6], corners[7], fade.x);
    return mix(mix(x0, x1, fade.y), mix(x2, x3, fade.y), fade.z) * 1.6;
}

float idWorley(vec3 p, int period, uint seed)
{
    vec3 i = floor(p);
    float best = 3.402823e38;
    for (int dz = -1; dz <= 1; ++dz)
    {
        for (int dy = -1; dy <= 1; ++dy)
        {
            for (int dx = -1; dx <= 1; ++dx)
            {
                vec3 c = i + vec3(dx, dy, dz);
                ivec3 w = ivec3(idWrap(int(c.x), period), idWrap(int(c.y), period), idWrap(int(c.z), period));
                uint h = idHash3(uint(w.x), uint(w.y), uint(w.z), seed);
                vec3 jitter = vec3(float(h & 0x3ffu), float((h >> 10) & 0x3ffu), float((h >> 20) & 0x3ffu)) / 1023.0;
                vec3 d = c + jitter - p;
                best = min(best, dot(d, d));
            }
        }
    }
    return sqrt(best);
}

float idNoiseValue(uvec3 texel, int size)
{
    vec3 p = vec3(texel) / float(size);
    float fbm = 0.0;
    float amp = 0.5;
    for (int octave = 0; octave < 3; ++octave)
    {
        int period = 4 << octave;
        fbm += amp * idGradientNoise(p * float(period), period, uint(11 + octave));
        amp *= 0.5;
    }
    float cells = 1.0 - min(idWorley(p * 5.0, 5, 29u), 1.0);
    return (fbm / 0.875) * 0.5 + 0.5 * 0.55 + cells * 0.45;
}

void main()
{
    int size = imageSize(id_fog_noise_out).x;
    uvec3 texel = gl_GlobalInvocationID;
    if (any(greaterThanEqual(texel, uvec3(size))))
    {
        return;
    }
    float value = idNoiseValue(texel, size);
    if (id_fog_noise_pass == 0)
    {
        uint bits = floatBitsToUint(value + ID_RANGE_LIFT);
        imageAtomicMin(id_fog_noise_range, ivec2(0, 0), bits);
        imageAtomicMax(id_fog_noise_range, ivec2(1, 0), bits);
        return;
    }
    float lo = uintBitsToFloat(imageLoad(id_fog_noise_range, ivec2(0, 0)).x) - ID_RANGE_LIFT;
    float hi = uintBitsToFloat(imageLoad(id_fog_noise_range, ivec2(1, 0)).x) - ID_RANGE_LIFT;
    float span = max(hi - lo, 1e-6);
    imageStore(id_fog_noise_out, ivec3(texel), vec4(round((value - lo) / span * 255.0) / 255.0));
}
