// Weather: snow and wetness on the avatars nearby (FSWeatherOnAvatars, fsavatarweather.h)

// Linked as an extra fragment object into the programs that draw avatars' opaque surfaces while weather is on
// (FS_AVATAR_WEATHER, fs_attach_avatar_weather in llviewershadermgr.cpp). Those shaders call fs_avatar_weather
// (PBR G-buffer form) or fs_avatar_weather_legacy (legacy G-buffer form) before their G-buffer write, with the slot of
// the avatar being drawn (fs_av_slot, set per draw by LLRenderPass::fsApplyAvatarWeather; 0 for anything else, which
// returns at once). A face (the head bake, the system head mesh) comes as its slot + FS_AV_FACE: wet, never snowed on.

/*[EXTRA_CODE_HERE]*/

// FSAvatarWeather::bindBlock, indexed by slot; entry 0 all zero
layout(std140) uniform FSAvatarWeather
{
    vec4 fs_av_up[33];  // xyz the avatar's up in agent space (followed over a few seconds), w snow 0..1
    vec4 fs_av_wet[33]; // x wetness 0..1, y what lies on it: 0 snow, 1 sand (a sandstorm's dust)
    vec4 fs_av_rest_up[33]; // xyz the real up in the avatar's rest pose frame (followed over about a minute)
};

// The surface's rest pose normal (the vertex shader's FS_AVATAR_WEATHER block): a rigged or system mesh's normal
// before skinning, in the frame fs_av_rest_up is in; 0 where there is none (a rigid attachment, vertices skinned
// earlier this frame)
in vec3 fs_av_rest_n;
in vec3 fs_av_rest_p; // the rest pose position (object space), with fs_av_rest_n (0 with it)

// Sand in place of snow (fs_av_wet y): sand's colour keeping the snow texture's grain by its brightness, as the lying
// sand on the ground (fsSnowCoverF.glsl FS_SAND_BASE), rough, its relief flatter
const vec3 FS_AV_SAND_BASE = vec3(0.50, 0.38, 0.22);
const float FS_AV_SAND_ROUGH = 0.95;
const float FS_AV_SAND_RELIEF = 0.4;

// The camera's view matrix (agent to eye space), set with fs_av_slot: the shaders' normals are in eye space
uniform mat4 fs_av_view;

// The lying snow's mean albedo, linear: fs_snow_color_rough.png (the snow cover's colour, fsSnowCoverF.glsl) times
// FS_SNOW_ALBEDO, as FS_DEEP_SNOW_BASE in fsDeepSnowF.glsl has it, so the snow on an avatar reads as the same snow
const vec3 FS_AV_SNOW_BASE = vec3(0.784, 0.794, 0.804);
const float FS_AV_SNOW_ROUGH = 0.85;
const float FS_AV_PATCH_CELLS = 7.0; // patch noise cells a raw texture coordinate unit
const int FS_AV_FACE = 64; // added to a face draw's slot (FS_GDD_WEATHER_FACE_BIT, fsskinpalettebuffer.h)

// The lying snow's material (fs_snow_color_rough.png, fs_snow_normal_height.png, as fsSnowCoverF.glsl samples them),
// bound by FSAvatarWeather::bindSnow while the snow textures are loaded and the program has the units; fs_av_snow_tex
// 0 keeps the flat colour above. Mapped by the raw texture coordinates, so the grain stays put on the body: one tile a
// UV unit (a system body bake's unit covers about 0.5 to 1 m, the ground's tile is 1.5 m, so a slightly finer grain)
uniform sampler2D fs_av_snow_color;  // rgb colour (sRGB), a perceptual roughness
uniform sampler2D fs_av_snow_normal; // rgb tangent space normal (OpenGL, +y up), a height
uniform float fs_av_snow_tex;
const float FS_AV_SNOW_TILES = 1.0;
const float FS_AV_SNOW_ALBEDO = 0.972; // FS_SNOW_ALBEDO, fsSnowCoverF.glsl

vec3 fs_av_srgb_to_linear(vec3 c)
{
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

// A PCG-style integer hash of a cell, 0..1
float fs_av_cell(ivec2 c)
{
    uvec2 p = uvec2(c);
    uint h = p.x * 747796405u + p.y * 2891336453u + 2654435769u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    return float(h >> 8u) * (1.0 / 16777216.0);
}

// Value noise of the mesh's raw texture coordinates, so a scrolling or animated texture doesn't move the patches
float fs_av_patch(vec2 uv)
{
    vec2 p = uv * FS_AV_PATCH_CELLS;
    ivec2 c = ivec2(floor(p));
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(fs_av_cell(c), fs_av_cell(c + ivec2(1, 0)), f.x),
               mix(fs_av_cell(c + ivec2(0, 1)), fs_av_cell(c + ivec2(1, 1)), f.x), f.y);
}

// Value noise of the rest pose position, for rigged and system meshes: continuous across the mesh's UV seams, where
// the texture coordinates jump and the patches cut straight along the mesh's faces, and still fixed on the body while
// it moves. Rigged meshes keep their positions in their own unit box, so a patch is about a seventh of the mesh.
float fs_av_cell3(ivec3 c)
{
    return fs_av_cell(ivec2(c.x + c.z * 1013, c.y - c.z * 7919));
}
float fs_av_patch3(vec3 q)
{
    vec3 p = q * FS_AV_PATCH_CELLS;
    ivec3 c = ivec3(floor(p));
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float lo = mix(mix(fs_av_cell3(c), fs_av_cell3(c + ivec3(1, 0, 0)), f.x),
                   mix(fs_av_cell3(c + ivec3(0, 1, 0)), fs_av_cell3(c + ivec3(1, 1, 0)), f.x), f.y);
    float hi = mix(mix(fs_av_cell3(c + ivec3(0, 0, 1)), fs_av_cell3(c + ivec3(1, 0, 1)), f.x),
                   mix(fs_av_cell3(c + ivec3(0, 1, 1)), fs_av_cell3(c + ivec3(1, 1, 1)), f.x), f.y);
    return mix(lo, hi, f.z);
}

// How much an albedo (linear) looks like skin: fsSkinTone's window (fsSkinUtil.glsl), on the square root as sRGB
float fs_av_skin_tone(vec3 lin)
{
    vec3 c = sqrt(max(lin, vec3(0.0)));
    float mx = max(c.r, max(c.g, c.b));
    float d = mx - min(c.r, min(c.g, c.b));
    if (d < 1e-4 || mx != c.r)
    {
        return 0.0; // grey, or not red leading
    }
    float h = 60.0 * (c.g - c.b) / d;
    float s = d / mx;
    return smoothstep(-25.0, -5.0, h) * (1.0 - smoothstep(45.0, 65.0, h)) *
           smoothstep(0.05, 0.14, s) * (1.0 - smoothstep(0.72, 0.88, s)) * smoothstep(0.04, 0.12, mx);
}

// Whether this draw may be skin: it would carry the skin SSS mark (rigged, not excluded; the system avatar).
// FS_SKIN_EXCLUDE_VALUE exists while FSRenderSkinSSS is on (LLShaderMgr::loadShaderFile).
bool fs_avatar_weather_skin()
{
#if defined(FS_SKIN_EXCLUDE_VALUE)
    return FS_SKIN_EXCLUDE_VALUE < 0.5;
#elif defined(HAS_SKIN) || defined(AVATAR_CLOTH)
    return true;
#else
    return false;
#endif
}

// The G-buffer flag to write: where snow covers more than half, the plain one without the skin SSS mark (+0.05 on
// avatar draws while FSRenderSkinSSS is on, LLShaderMgr::loadShaderFile; plain 0.34 legacy, 0.67 PBR), so snow on
// skin does not glow. Avatar draws have no other mark (FS_MASK_FLAG leaves them alone).
float fs_avatar_weather_flag(float flag, float cover)
{
#if defined(HAS_SKIN) || defined(AVATAR_CLOTH)
    if (cover > 0.5)
    {
        return flag < 0.5 ? 0.34 : 0.67;
    }
#endif
    return flag;
}

// How much the surface faces the avatar's up (agent space); n in eye space
float fs_av_facing(vec3 n, vec3 up)
{
    return smoothstep(0.2, 0.75, dot(n, normalize(mat3(fs_av_view) * up)));
}

// How much the surface faces up for the snow on avatar slot: a rigged or system mesh by its rest pose normal against
// the up in that frame, so the snow stays on the same cloth while the avatar walks, turns or waves, and moves only
// slowly if it stays tilted (fs_av_rest_up); a rigid attachment by its normal n (eye space) against the pelvis's up
float fs_av_facing_slot(vec3 n, int slot)
{
    float rn = dot(fs_av_rest_n, fs_av_rest_n);
    if (rn > 1.0e-6)
    {
        return smoothstep(0.2, 0.75, dot(fs_av_rest_n * inversesqrt(rn), normalize(fs_av_rest_up[slot].xyz + vec3(0.0, 0.0, 1.0e-4))));
    }
    return fs_av_facing(n, fs_av_up[slot].xyz);
}

// The snow's cover of a pixel, in patches where the surface faces up. At full snow most of an upward face is white,
// with the patches at the top of the noise only partly covered, and at most FS_AV_COVER_MAX of the cloth's own colour
// hidden: with a gain of 1.25 and no cap every upward face went solid white, which looked overdone.
const float FS_AV_COVER_GAIN = 1.05;
const float FS_AV_COVER_MAX = 0.92;
float fs_av_cover(float snow, float f, vec2 uv)
{
    // by the rest pose where there is one (fs_av_rest_n set), else by the texture coordinates
    float p = (dot(fs_av_rest_n, fs_av_rest_n) > 1.0e-6 ? fs_av_patch3(fs_av_rest_p) : fs_av_patch(uv)) * 0.8;
    return smoothstep(p, p + 0.3, snow * f * FS_AV_COVER_GAIN) * FS_AV_COVER_MAX;
}

// The snow texture's screen derivatives, set by fs_avatar_weather_derivs at the top of the caller's main(), before any
// mirror clip, fade-in or alpha discard (derivatives after a discard are undefined), as fs_snow_derivs does for the
// lying snow; zero when it was not called
vec2 fs_av_st_dx = vec2(0.0);
vec2 fs_av_st_dy = vec2(0.0);
vec3 fs_av_p_dx = vec3(0.0);
vec3 fs_av_p_dy = vec3(0.0);

// pos: the surface's position in the space of the normals the caller passes later; uv the raw texture coordinates.
// Call in uniform control flow (under fs_av_slot > 0, which is per draw or per primitive).
void fs_avatar_weather_derivs(vec3 pos, vec2 uv)
{
    vec2 st = uv * FS_AV_SNOW_TILES;
    fs_av_st_dx = dFdx(st);
    fs_av_st_dy = dFdy(st);
    fs_av_p_dx = dFdx(pos);
    fs_av_p_dy = dFdy(pos);
}

// false (nothing changed, wet and cover 0) for slot 0 or an avatar with neither snow nor wetness. pos: the surface's
// position in n's space, for the snow's tangent frame; n comes back tilted toward the snow's normal where covered.
bool fs_avatar_weather_core(inout vec3 base, inout float rough, inout float metal, inout vec3 emissive, inout vec3 n,
                            vec3 pos, vec2 uv, int slot, bool skin, out float wet, out float cover)
{
    wet = 0.0;
    cover = 0.0;
    bool face = slot >= FS_AV_FACE;
    slot &= FS_AV_FACE - 1;
    if (slot < 1 || slot > 32)
    {
        return false;
    }
    vec4 up = fs_av_up[slot];
    up.w = face ? 0.0 : up.w; // no snow on a face, nor its texture fetched
    float wetness = fs_av_wet[slot].x;
    if (up.w <= 0.001 && wetness <= 0.001)
    {
        return false;
    }
    bool tex = up.w > 0.001 && fs_av_snow_tex > 0.0;
    vec2 st = uv * FS_AV_SNOW_TILES;
    vec2 st_dx = fs_av_st_dx;
    vec2 st_dy = fs_av_st_dy;
    vec3 p_dx = fs_av_p_dx;
    vec3 p_dy = fs_av_p_dy;
    float f = fs_av_facing_slot(n, slot);

    // Wet first, under the snow; the sides take 60 %
    wet = wetness * mix(0.6, 1.0, f);
    float skin_w = 0.0;
    if (skin)
    {
#if defined(HAS_SKIN) || defined(AVATAR_CLOTH)
        skin_w = fs_av_skin_tone(base); // a mesh or bake mixes skin and clothes
#else
        skin_w = 1.0;
#endif
    }
    // Cloth and hair darken by how porous they are (rough, not metal); skin only turns glossy
    float porosity = smoothstep(0.3, 0.9, rough * (1.0 - metal));
    base *= mix(1.0, mix(mix(0.82, 0.5, porosity), 1.0, skin_w), wet);
    rough = mix(rough, min(rough, mix(0.2, 0.3, skin_w)), wet);

    // Snow in patches where the surface faces the avatar's up
    cover = fs_av_cover(up.w, f, uv);
    vec3 snow_base = FS_AV_SNOW_BASE;
    float snow_rough = FS_AV_SNOW_ROUGH;
    float sand = fs_av_wet[slot].y;
    if (tex && cover > 0.0)
    {
        vec4 cr = textureGrad(fs_av_snow_color, st, st_dx, st_dy);
        vec3 d = textureGrad(fs_av_snow_normal, st, st_dx, st_dy).rgb * 2.0 - 1.0;
        snow_base = fs_av_srgb_to_linear(cr.rgb) * FS_AV_SNOW_ALBEDO;
        snow_rough = cr.a;
        d.xy *= mix(1.0, FS_AV_SAND_RELIEF, sand);
        // A tangent frame from the screen derivatives of the position and the raw UV (no tangent needed)
        vec3 dp2perp = cross(p_dy, n);
        vec3 dp1perp = cross(n, p_dx);
        vec3 t = dp2perp * st_dx.x + dp1perp * st_dy.x;
        vec3 b = dp2perp * st_dx.y + dp1perp * st_dy.y;
        float m = max(dot(t, t), dot(b, b));
        if (m > 0.0)
        {
            vec3 snow_n = normalize((t * d.x + b * d.y) * inversesqrt(m) + n * max(d.z, 0.0));
            n = normalize(mix(n, snow_n, cover));
        }
    }
    if (sand > 0.0)
    {
        float grain = clamp(dot(snow_base, vec3(0.2126, 0.7152, 0.0722)) / 0.792, 0.6, 1.3); // over the flat colour's brightness
        snow_base = mix(snow_base, FS_AV_SAND_BASE * grain, sand);
        snow_rough = mix(snow_rough, FS_AV_SAND_ROUGH, sand);
    }
    base = mix(base, snow_base, cover);
    rough = mix(rough, snow_rough, cover);
    metal = mix(metal, 0.0, cover);
    emissive = mix(emissive, vec3(0.0), cover);
    return true;
}

// PBR form: base linear, rough and metal perceptual, emissive linear; n the final normal in eye space (tilted by the
// snow), pos the eye space position
void fs_avatar_weather(inout vec3 base, inout float rough, inout float metal, inout vec3 emissive, inout vec3 n, vec3 pos,
                       vec2 uv, int slot, bool skin, out float cover)
{
    float wet;
    fs_avatar_weather_core(base, rough, metal, emissive, n, pos, uv, slot, skin, wet, cover);
}

// The glow passes: what is left of a pixel's glow, 1 - the cover fs_avatar_weather gives it (1 for slot 0 or no snow)
float fs_avatar_weather_glow(vec3 n, vec2 uv, int slot)
{
    if (slot < 1 || slot > 32) // a face (slot + FS_AV_FACE) takes no snow
    {
        return 1.0;
    }
    vec4 up = fs_av_up[slot];
    if (up.w <= 0.001 || dot(n, n) <= 0.0) // no snow, or no normal to face by
    {
        return 1.0;
    }
    return 1.0 - fs_av_cover(up.w, fs_av_facing_slot(n, slot), uv);
}

// Legacy form, the legacy G-buffer's own values: diffuse rgb sRGB and a its fullbright amount, spec rgb the specular
// colour and a the glossiness (1 - roughness), env the environment intensity; n and pos as fs_avatar_weather's
void fs_avatar_weather_legacy(inout vec4 diffuse, inout vec4 spec, inout float env, inout vec3 n, vec3 pos, vec2 uv,
                              int slot, bool skin, out float cover)
{
    cover = 0.0;
    if (slot < 1)
    {
        return; // world draws: no conversions
    }
    vec3 base = pow(max(diffuse.rgb, vec3(0.0)), vec3(2.2));
    float rough = 1.0 - clamp(spec.a, 0.0, 1.0);
    float metal = 0.0;
    vec3 emissive = vec3(diffuse.a);
    float wet;
    if (fs_avatar_weather_core(base, rough, metal, emissive, n, pos, uv, slot, skin, wet, cover))
    {
        diffuse = vec4(pow(base, vec3(1.0 / 2.2)), emissive.r); // covered fullbright is lit
        spec.a = 1.0 - rough;
        // a wet sheen needs a specular colour; snow takes the specular and the environment away
        spec.rgb = max(spec.rgb, vec3(0.04 * wet)) * (1.0 - cover);
        env *= 1.0 - cover;
    }
}
