/**
 * @file class1/deferred/idWeatherDebrisC.glsl
 * @brief <ID> Weather debris: one step of the leaves, sand, paper, embers or dust on the wind (Aurora debris_sim.wgsl cs_debris).
 *
 * Part of Five's custom Firestorm fork. Built by idweatherrender.cpp with its #version line in front.
 * A particle is four vec4: p xyz its agent position, w its life (<= 0 a free slot); v xyz its velocity, w its state bits;
 * q its orientation; s x its motion's phase, y its size, z its age, w its seed. One thread a slot.
 */

layout(local_size_x = 64) in;

layout(std430, binding = 0) buffer IDWeatherDebrisPool
{
    vec4 debris[];
};

layout(binding = 55) uniform sampler2D id_shelter_map;     // R32F: the topmost surface (agent z), -1e9 where none
layout(binding = 58) uniform sampler2D id_debris_canopy;   // RG32F: x 1 where foliage, y its top (agent z)
layout(binding = 59) uniform sampler2D id_debris_floor;    // R32F: the topmost surface that is not foliage (agent z)

uniform vec4 id_debris_camera;      // xyz the camera (agent), w the frame's step (s)
uniform vec4 id_debris_wind;        // xy the wind (m/s), z the gust (0..1), w the clock (s)
uniform uvec4 id_debris_look;       // x the kind (DK_*), y the frame number, z the pool's size, w flags
uniform vec4 id_debris_rates;       // x a free slot's chance to spawn, y the nearest spawn (m), z the farthest, w the size scale
uniform vec4 id_shelter_rect;       // xy agent corner of texel (0,0), z side (m), w 1/side
uniform int id_shelter_valid;

const uint DK_LEAVES = 1u;
const uint DK_SAND = 2u;
const uint DK_PAPER = 3u;
const uint DK_EMBERS = 4u;
const uint DK_MOTES = 5u;

const uint DS_MODE_SHIFT = 4u;
const uint DS_VARIANT_SHIFT = 8u;
const uint DS_LANDED = 65536u;

const uint MODE_FLUTTER = 0u;
const uint MODE_TUMBLE = 1u;
const uint MODE_SPIRAL = 2u;

const uint FLAG_STREAM = 1u;
const uint FLAG_CANOPY = 2u;

const float REACH = 38.0;

uint dh(uint n)
{
    uint x = n;
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

float dr(uint n)
{
    return float(dh(n) & 0xffffffu) / 16777216.0;
}

bool ds_on()
{
    return id_shelter_valid != 0;
}

vec2 ds_uv(vec2 xy)
{
    return (xy - id_shelter_rect.xy) * id_shelter_rect.w;
}

bool ds_outside(vec2 uv)
{
    return any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0)));
}

float ds_surface(vec2 xy)
{
    if (!ds_on())
    {
        return -1e9;
    }
    vec2 uv = ds_uv(xy);
    if (ds_outside(uv))
    {
        return -1e9;
    }
    ivec2 res = textureSize(id_shelter_map, 0);
    return texelFetch(id_shelter_map, clamp(ivec2(uv * vec2(res)), ivec2(0), res - 1), 0).r;
}

vec2 ds_canopy(vec2 xy)
{
    if ((id_debris_look.w & FLAG_CANOPY) == 0u || !ds_on())
    {
        return vec2(0.0);
    }
    vec2 uv = ds_uv(xy);
    if (ds_outside(uv))
    {
        return vec2(0.0);
    }
    vec2 size = vec2(textureSize(id_debris_canopy, 0));
    vec2 c = texelFetch(id_debris_canopy, ivec2(uv * size), 0).xy;
    if (c.x < 0.5)
    {
        return vec2(0.0);
    }
    return vec2(c.y, 2.0);
}

float ds_ground(vec2 xy, float z)
{
    float top = ds_surface(xy);
    if (top <= z + 0.05 || (id_debris_look.w & FLAG_CANOPY) == 0u || !ds_on())
    {
        return top;
    }
    vec2 uv = ds_uv(xy);
    if (ds_outside(uv))
    {
        return top;
    }
    ivec2 at = ivec2(uv * vec2(textureSize(id_debris_canopy, 0)));
    if (texelFetch(id_debris_canopy, at, 0).x < 0.5)
    {
        return top;
    }
    float under = texelFetch(id_debris_floor, at, 0).r;
    if (under < -1e8)
    {
        return top;
    }
    return under <= z + 0.05 ? under : top;
}

float ds_floor(vec2 xy)
{
    if ((id_debris_look.w & FLAG_CANOPY) == 0u || !ds_on())
    {
        return -1e9;
    }
    vec2 uv = ds_uv(xy);
    if (ds_outside(uv))
    {
        return -1e9;
    }
    return texelFetch(id_debris_floor, ivec2(uv * vec2(textureSize(id_debris_floor, 0))), 0).r;
}

vec3 ds_normal(vec2 xy, float h, float z)
{
    float e = 0.35;
    float hx = ds_ground(xy + vec2(e, 0.0), z);
    float hy = ds_ground(xy + vec2(0.0, e), z);
    float dx = abs(hx - h) < 0.3 ? hx - h : 0.0;
    float dy = abs(hy - h) < 0.3 ? hy - h : 0.0;
    return normalize(vec3(-dx / e, -dy / e, 1.0));
}

float ds_noise(vec3 p)
{
    vec3 i = floor(p);
    vec3 f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    uvec3 n = uvec3(ivec3(i) + ivec3(4096));
    float a = dr(n.x * 73856093u ^ n.y * 19349663u ^ n.z * 83492791u);
    float b = dr((n.x + 1u) * 73856093u ^ n.y * 19349663u ^ n.z * 83492791u);
    float c = dr(n.x * 73856093u ^ (n.y + 1u) * 19349663u ^ n.z * 83492791u);
    float d = dr((n.x + 1u) * 73856093u ^ (n.y + 1u) * 19349663u ^ n.z * 83492791u);
    float e = dr(n.x * 73856093u ^ n.y * 19349663u ^ (n.z + 1u) * 83492791u);
    float g = dr((n.x + 1u) * 73856093u ^ n.y * 19349663u ^ (n.z + 1u) * 83492791u);
    float h = dr(n.x * 73856093u ^ (n.y + 1u) * 19349663u ^ (n.z + 1u) * 83492791u);
    float k = dr((n.x + 1u) * 73856093u ^ (n.y + 1u) * 19349663u ^ (n.z + 1u) * 83492791u);
    return mix(mix(mix(a, b, u.x), mix(c, d, u.x), u.y), mix(mix(e, g, u.x), mix(h, k, u.x), u.y), u.z) * 2.0 - 1.0;
}

vec3 ds_potential(vec3 p)
{
    return vec3(ds_noise(p), ds_noise(p + vec3(31.4, 17.1, 9.2)), ds_noise(p + vec3(-12.7, 43.3, 27.9)));
}

vec3 ds_curl(vec3 p)
{
    float e = 0.15;
    vec3 dx = ds_potential(p + vec3(e, 0.0, 0.0)) - ds_potential(p - vec3(e, 0.0, 0.0));
    vec3 dy = ds_potential(p + vec3(0.0, e, 0.0)) - ds_potential(p - vec3(0.0, e, 0.0));
    vec3 dz = ds_potential(p + vec3(0.0, 0.0, e)) - ds_potential(p - vec3(0.0, 0.0, e));
    return vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x) / (2.0 * e);
}

vec3 ds_air(vec3 p, float above)
{
    float gust = id_debris_wind.z;
    vec2 wind = id_debris_wind.xy;
    float speed = length(wind);
    float floor_share = id_debris_look.x == DK_SAND ? 0.4 : 0.15;
    float profile = clamp(log(max(above, 0.05) / 0.05 + 1.0) / log(201.0), floor_share, 1.0);
    float t = id_debris_wind.w;
    vec3 q = p * 0.18 - vec3(wind * t * 0.18, t * 0.05);
    vec3 eddy = ds_curl(q) * (0.4 + 0.12 * speed) * (0.6 + 0.8 * gust);
    float lift = gust * gust * (0.6 + 0.08 * speed) * (1.0 - clamp(above / 6.0, 0.0, 1.0));
    return vec3(wind * profile * (0.75 + 0.5 * gust), lift) + eddy;
}

vec4 ds_quat_axis(vec3 axis, float angle)
{
    return vec4(axis * sin(angle * 0.5), cos(angle * 0.5));
}

vec4 ds_quat_mul(vec4 a, vec4 b)
{
    return vec4(a.w * b.xyz + b.w * a.xyz + cross(a.xyz, b.xyz), a.w * b.w - dot(a.xyz, b.xyz));
}

vec4 ds_quat_facing(vec3 n, float yaw)
{
    vec3 z = vec3(0.0, 0.0, 1.0);
    float c = dot(z, n);
    vec4 tilt;
    if (c > 0.9999)
    {
        tilt = vec4(0.0, 0.0, 0.0, 1.0);
    }
    else if (c < -0.9999)
    {
        tilt = vec4(1.0, 0.0, 0.0, 0.0);
    }
    else
    {
        tilt = normalize(vec4(cross(z, n), 1.0 + c));
    }
    return ds_quat_mul(tilt, ds_quat_axis(z, yaw));
}

struct DsKindParams
{
    float terminal;
    float life;
    float size;
    float height;
};

DsKindParams ds_kind(uint kind)
{
    switch (kind)
    {
    case DK_SAND:
        return DsKindParams(1.4, 3.0, 0.006, 0.3);
    case DK_PAPER:
        return DsKindParams(1.6, 30.0, 0.22, 1.5);
    case DK_EMBERS:
        return DsKindParams(-0.6, 6.0, 0.025, 1.5);
    case DK_MOTES:
        return DsKindParams(0.03, 30.0, 0.0025, 2.5);
    default:
        return DsKindParams(1.4, 28.0, 0.09, 12.0);
    }
}

void ds_spawn(uint i, uint seed)
{
    uint kind = id_debris_look.x;
    DsKindParams k = ds_kind(kind);
    vec3 cam = id_debris_camera.xyz;
    float lo = id_debris_rates.y;
    if (dr(seed + 1u) < 0.06)
    {
        lo = 2.5;
    }
    float r = mix(lo, id_debris_rates.z, sqrt(dr(seed + 2u)));
    float a = dr(seed + 3u) * 6.2831853;
    vec2 xy = cam.xy + vec2(cos(a), sin(a)) * r;
    vec2 wind = id_debris_wind.xy;
    if (kind == DK_SAND && length(wind) > 0.1)
    {
        xy -= normalize(wind) * r * 0.5;
    }
    float ground = ds_surface(xy);
    if (ground < -1e8)
    {
        return;
    }
    float z = ground + 0.05 + dr(seed + 4u) * k.height;
    bool from_canopy = false;
    if (kind == DK_MOTES)
    {
        z = cam.z + (dr(seed + 4u) - 0.4) * 3.0;
        bool indoors = ds_surface(cam.xy) > cam.z + 0.5;
        if (!indoors && z < ds_ground(xy, z) + 0.2)
        {
            return;
        }
    }
    if (kind == DK_LEAVES)
    {
        vec2 canopy = ds_canopy(xy);
        for (uint t = 0u; t < 6u && canopy.x <= 0.0; t++)
        {
            float rt = mix(lo, id_debris_rates.z, sqrt(dr(seed + 30u + t * 2u)));
            float at = dr(seed + 31u + t * 2u) * 6.2831853;
            vec2 tried = cam.xy + vec2(cos(at), sin(at)) * rt;
            vec2 c = ds_canopy(tried);
            if (c.x > 0.0)
            {
                xy = tried;
                canopy = c;
            }
        }
        if (canopy.x > 0.0 && canopy.x - ds_floor(xy) < 1.5)
        {
            canopy = vec2(0.0);
        }
        if (canopy.x > 0.0)
        {
            z = canopy.x - 0.3 - dr(seed + 4u) * min(canopy.y, 2.0);
            from_canopy = true;
        }
        else if ((id_debris_look.w & FLAG_STREAM) != 0u && length(wind) > 0.5)
        {
            xy = cam.xy - normalize(wind) * id_debris_rates.z * (0.3 + 0.6 * dr(seed + 2u)) +
                 vec2(-wind.y, wind.x) / length(wind) * (dr(seed + 5u) - 0.5) * 40.0;
            float g = ds_surface(xy);
            if (g < -1e8)
            {
                return;
            }
            z = g + 3.0 + dr(seed + 4u) * 8.0;
            from_canopy = true;
        }
        else
        {
            return;
        }
    }
    uint mode = MODE_FLUTTER;
    float m = dr(seed + 6u);
    if (kind == DK_LEAVES || kind == DK_PAPER)
    {
        mode = m < 0.45 ? MODE_FLUTTER : (m < 0.7 ? MODE_TUMBLE : MODE_SPIRAL);
    }
    uint variant = dh(seed + 7u) & 255u;
    uint state = kind | (mode << DS_MODE_SHIFT) | (variant << DS_VARIANT_SHIFT);
    float size = k.size * (0.7 + 0.6 * dr(seed + 8u)) * id_debris_rates.w;
    if (kind == DK_MOTES)
    {
        float g = dr(seed + 8u);
        size = k.size * (0.4 + 2.6 * g * g * g) * id_debris_rates.w;
    }
    float yaw = dr(seed + 9u) * 6.2831853;
    uint b = i * 4u;
    debris[b] = vec4(xy, z, 1.0);
    vec3 v0 = ds_air(vec3(xy, z), z - ground) * 0.5;
    if (kind == DK_SAND)
    {
        float blown = clamp(length(id_debris_wind.xy) / 4.0, 0.1, 1.0);
        v0 = vec3(id_debris_wind.xy * (0.4 + 0.3 * dr(seed + 11u)), (1.5 + 2.0 * dr(seed + 12u) * (0.5 + id_debris_wind.z)) * blown);
    }
    debris[b + 1u] = vec4(v0, uintBitsToFloat(state));
    debris[b + 2u] = ds_quat_facing(vec3(0.0, 0.0, 1.0), yaw);
    debris[b + 3u] = vec4(dr(seed + 10u) * 6.2831853, size, 0.0, uintBitsToFloat(seed));
}

void main()
{
    uint i = gl_GlobalInvocationID.x;
    if (i >= id_debris_look.z)
    {
        return;
    }
    uint b = i * 4u;
    vec4 p = debris[b];
    float dt = id_debris_camera.w;
    uint frame_seed = dh(i * 9781u + id_debris_look.y * 6271u);
    if (p.w <= 0.0)
    {
        if (id_debris_look.x != 0u && dr(frame_seed) < id_debris_rates.x)
        {
            ds_spawn(i, dh(frame_seed ^ 0x51ed27u));
        }
        return;
    }
    vec4 v = debris[b + 1u];
    vec4 q = debris[b + 2u];
    vec4 s = debris[b + 3u];
    uint state = floatBitsToUint(v.w);
    uint kind = state & 15u;
    DsKindParams k = ds_kind(kind);
    uint seed = floatBitsToUint(s.w);
    s.z += dt;

    vec2 off = p.xy - id_debris_camera.xy;
    if (kind != id_debris_look.x || dot(off, off) > REACH * REACH || p.z < id_debris_camera.z - 60.0)
    {
        debris[b] = vec4(0.0);
        return;
    }

    if (kind == DK_MOTES)
    {
        float rate = 0.6 + 0.8 * dr(seed + 14u);
        float t = s.z * rate;
        vec3 wander = vec3(
            sin(t * 0.31 + dr(seed + 31u) * 6.28) + 0.5 * sin(t * 0.83 + dr(seed + 32u) * 6.28),
            cos(t * 0.27 + dr(seed + 33u) * 6.28) + 0.5 * cos(t * 0.71 + dr(seed + 34u) * 6.28),
            0.6 * sin(t * 0.19 + dr(seed + 35u) * 6.28) - 0.1
        ) * (0.015 + 0.025 * dr(seed + 36u));
        float tt = id_debris_wind.w;
        vec3 swirl = ds_curl(p.xyz * 0.35 - vec3(id_debris_wind.xy * tt * 0.35, tt * 0.03)) *
                     (0.02 + 0.06 * clamp(length(id_debris_wind.xy) / 4.0, 0.0, 1.0));
        vec3 toward = vec3(id_debris_wind.xy * 0.7, 0.0) + swirl + wander;
        vec3 vel = v.xyz + (toward - v.xyz) * (1.0 - exp(-dt * 0.6));
        vec4 q2 = vec4(p.xyz + vel * dt, p.w);
        if (s.z < 2.0)
        {
            q2.w = max(q2.w, 0.02);
        }
        if (s.z > k.life)
        {
            q2.w -= dt / 3.0;
        }
        if (q2.w <= 0.0)
        {
            debris[b] = vec4(0.0);
            return;
        }
        debris[b] = q2;
        debris[b + 1u] = vec4(vel, uintBitsToFloat(state));
        debris[b + 3u] = s;
        return;
    }

    float ground = ds_ground(p.xy, p.z);
    bool landed = (state & DS_LANDED) != 0u;
    vec3 vel = v.xyz;
    if (landed)
    {
        vec3 air = ds_air(p.xyz + vec3(0.0, 0.0, 0.3), 0.3);
        float push = length(air.xy) * id_debris_wind.z;
        float grip = kind == DK_PAPER ? 2.0 : 3.5;
        if (push > grip && dr(frame_seed + 11u) < dt * 3.0)
        {
            vel = vec3(air.xy * 0.6, 0.8 + dr(frame_seed + 12u) * 1.5 * id_debris_wind.z);
            state &= ~DS_LANDED;
        }
        else if (push > grip * 0.5)
        {
            vel = vec3(mix(vel.xy, air.xy * 0.25, clamp(dt * 3.0, 0.0, 1.0)), 0.0);
            q = normalize(ds_quat_mul(ds_quat_axis(vec3(0.0, 0.0, 1.0), (dr(seed + 13u) - 0.5) * length(vel.xy) * dt * 4.0), q));
        }
        else
        {
            vel = vec3(vel.xy * max(1.0 - dt * 4.0, 0.0), 0.0);
        }
        vec3 to = p.xyz + vel * dt;
        float h = ds_ground(to.xy, p.z + 0.25);
        if (h > p.z + 0.25)
        {
            to = vec3(p.xy, p.z);
            vel = vec3(0.0);
        }
        else if (h > -1e8)
        {
            to.z = h + 0.004;
        }
        p = vec4(to, p.w);
        float fade_after = (kind == DK_SAND || kind == DK_EMBERS) ? 1.5 : 14.0;
        if (s.z > fade_after)
        {
            p.w -= dt / 4.0;
        }
    }
    else
    {
        float above = p.z - max(ground, p.z - 50.0);
        vec3 air = ds_air(p.xyz, above);
        float vt = max(abs(k.terminal), 0.2);
        vec3 gravity = vec3(0.0, 0.0, -9.81 * sign(k.terminal));
        float kdrag = 9.81 / (vt * vt);
        vec3 acc = gravity;
        uint mode = (state >> DS_MODE_SHIFT) & 15u;
        float rate = 0.7 + 0.6 * dr(seed + 14u);
        if (kind == DK_LEAVES || kind == DK_PAPER)
        {
            s.x += dt * rate * (kind == DK_PAPER ? 1.6 : 2.6) * (1.0 + 0.3 * id_debris_wind.z);
            vec3 glide = normalize(vec3(cos(dr(seed + 15u) * 6.2831853 + 0.3 * sin(s.z * 0.2)),
                                        sin(dr(seed + 15u) * 6.2831853 + 0.3 * sin(s.z * 0.2)), 0.0));
            if (mode == MODE_FLUTTER)
            {
                acc += glide * cos(s.x) * 3.2 + vec3(0.0, 0.0, abs(sin(s.x)) * 2.2 - 1.0);
                float tilt = 0.75 * cos(s.x) - 0.35 * sin(2.0 * s.x);
                vec3 axis = normalize(cross(vec3(0.0, 0.0, 1.0), glide));
                float yaw = dr(seed + 16u) * 6.2831853 + 0.4 * sin(s.x * 0.5);
                q = ds_quat_mul(ds_quat_axis(axis, tilt), ds_quat_facing(vec3(0.0, 0.0, 1.0), yaw));
            }
            else if (mode == MODE_TUMBLE)
            {
                vec3 axis = normalize(cross(vec3(0.0, 0.0, 1.0), glide));
                acc += cross(axis, vel - air) * 0.6;
                q = ds_quat_mul(ds_quat_axis(axis, s.x * 2.4), ds_quat_facing(glide, 0.0));
            }
            else
            {
                float r = 0.25 + 0.4 * dr(seed + 17u);
                float w = 3.0 * rate;
                vec3 around = vec3(cos(s.x * 1.4), sin(s.x * 1.4), 0.0);
                acc += -around * r * w * w * 0.5;
                q = ds_quat_mul(ds_quat_axis(vec3(-around.y, around.x, 0.0), 0.6), ds_quat_facing(vec3(0.0, 0.0, 1.0), s.x * 1.4));
            }
            if (dr(frame_seed + 18u) < dt * 0.15)
            {
                float m = dr(frame_seed + 19u);
                uint next = m < 0.45 ? MODE_FLUTTER : (m < 0.7 ? MODE_TUMBLE : MODE_SPIRAL);
                state = (state & ~(15u << DS_MODE_SHIFT)) | (next << DS_MODE_SHIFT);
            }
        }
        else if (kind == DK_EMBERS)
        {
            float heat = clamp(1.0 - s.z / k.life, 0.0, 1.0);
            acc += vec3(0.0, 0.0, (1.2 * id_debris_wind.z + 0.8) * heat * heat - 2.0 * 9.81 * (1.0 - heat) * (1.0 - heat));
            s.x += dt * 9.0 * rate;
        }
        else
        {
            vec3 kick = vec3(dr(frame_seed + 21u) - 0.5, dr(frame_seed + 22u) - 0.5, dr(frame_seed + 23u) - 0.5);
            acc += kick * (2.0 + 3.0 * id_debris_wind.z) * clamp(length(id_debris_wind.xy) / 6.0, 0.2, 1.5);
            s.x += dt;
        }
        vel += acc * dt;
        vec3 rel = vel - air;
        vel = air + rel / (1.0 + kdrag * length(rel) * dt);
        vec3 to = p.xyz + vel * dt;
        float h = ds_ground(to.xy, p.z);
        if (h > -1e8 && to.z <= h + 0.01)
        {
            if (h > p.z + 0.4)
            {
                vel = vec3(-vel.xy * 0.3, vel.z);
                to = vec3(p.xy, p.z);
            }
            else if (kind == DK_EMBERS)
            {
                p.w = 0.0;
            }
            else if (kind == DK_SAND)
            {
                if (length(vel.xy) > 1.5)
                {
                    to.z = h + 0.01;
                    vel = vec3(vel.xy * 0.7, abs(vel.z) * 0.6 + 0.4);
                }
                else
                {
                    p.w = 0.0;
                }
            }
            else
            {
                to.z = h + 0.004;
                vec3 n = ds_normal(to.xy, h, to.z);
                q = ds_quat_facing(n, dr(seed + 20u) * 6.2831853);
                vel = vec3(vel.xy * 0.2, 0.0);
                state |= DS_LANDED;
                s.z = 0.0;
            }
        }
        p = vec4(to, p.w);
        if (s.z > k.life)
        {
            p.w -= dt / 2.0;
        }
    }
    if (p.w <= 0.0)
    {
        debris[b] = vec4(0.0);
        return;
    }
    debris[b] = p;
    debris[b + 1u] = vec4(vel, uintBitsToFloat(state));
    debris[b + 2u] = normalize(q);
    debris[b + 3u] = s;
}
