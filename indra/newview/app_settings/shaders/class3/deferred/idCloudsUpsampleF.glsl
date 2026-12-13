/**
 * @file class3/deferred/idCloudsUpsampleF.glsl
 * @brief <ID> Volumetric clouds: depth-aware upsample of the half-resolution clouds to full resolution.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

// Same layout as idCloudsF.glsl writes at full resolution.
out vec4 frag_data[2];

in vec2 vary_fragcoord;

// Half resolution: [0] in-scatter and transmittance, [1] r cloud distance, g scene distance.
uniform sampler2D idCloudScene;
uniform sampler2D idCloudDepth;
// Half of the full-resolution size, so half-resolution texel centres line up with odd sizes too.
uniform vec2 id_march_grid;

float getDepth(vec2 pos_screen);
vec4 getPositionWithDepth(vec2 pos_screen, float depth);
bool isFarDepth(float d);

const float ID_MAX_DIST = 160000.0;

void main()
{
    vec2 tc = vary_fragcoord.xy;
    ivec2 size = textureSize(idCloudScene, 0) - 1;
    vec2 f = tc * id_march_grid - 0.5;
    ivec2 base = ivec2(floor(f));
    vec2 w = f - vec2(base);

    ivec2 c00 = clamp(base, ivec2(0), size);
    ivec2 c10 = clamp(base + ivec2(1, 0), ivec2(0), size);
    ivec2 c01 = clamp(base + ivec2(0, 1), ivec2(0), size);
    ivec2 c11 = clamp(base + ivec2(1, 1), ivec2(0), size);

    vec4 s00 = texelFetch(idCloudScene, c00, 0);
    vec4 s10 = texelFetch(idCloudScene, c10, 0);
    vec4 s01 = texelFetch(idCloudScene, c01, 0);
    vec4 s11 = texelFetch(idCloudScene, c11, 0);

    // Skip full-res depth reconstruction and bilateral weighting where no neighbour has cloud.
    if (min(min(s00.a, s10.a), min(s01.a, s11.a)) >= 1.0)
    {
        frag_data[0] = vec4(0.0, 0.0, 0.0, 1.0);
        frag_data[1] = vec4(1e9, 0.0, 0.0, 1.0);
        return;
    }

    float depth = getDepth(tc);
    bool far_depth = isFarDepth(depth);

    vec2 d00 = texelFetch(idCloudDepth, c00, 0).rg;
    vec2 d10 = texelFetch(idCloudDepth, c10, 0).rg;
    vec2 d01 = texelFetch(idCloudDepth, c01, 0).rg;
    vec2 d11 = texelFetch(idCloudDepth, c11, 0).rg;

    vec4 bil = vec4((1.0 - w.x) * (1.0 - w.y), w.x * (1.0 - w.y), (1.0 - w.x) * w.y, w.x * w.y);

    // Pure open sky: all four neighbours share ID_MAX_DIST, so bilateral weights reduce to plain bilinear.
    if (far_depth && min(min(d00.g, d10.g), min(d01.g, d11.g)) >= ID_MAX_DIST - 1.0)
    {
        float best = bil.x;
        float dist = d00.r;
        if (bil.y > best) { best = bil.y; dist = d10.r; }
        if (bil.z > best) { best = bil.z; dist = d01.r; }
        if (bil.w > best) { dist = d11.r; }
        frag_data[0] = s00 * bil.x + s10 * bil.y + s01 * bil.z + s11 * bil.w;
        frag_data[1] = vec4(dist, 0.0, 0.0, 1.0);
        return;
    }

    float scene_t = far_depth ? ID_MAX_DIST : length(getPositionWithDepth(tc, depth).xyz);
    float inv_scene = 50.0 / max(scene_t, 1.0);

    vec4 k = 1.0 + abs(vec4(d00.g, d10.g, d01.g, d11.g) - scene_t) * inv_scene;
    vec4 wt = (bil + 1e-4) / (k * k);

    vec4 sum = s00 * wt.x + s10 * wt.y + s01 * wt.z + s11 * wt.w;
    float w_sum = wt.x + wt.y + wt.z + wt.w;

    float best = wt.x;
    float dist = d00.r;
    if (wt.y > best) { best = wt.y; dist = d10.r; }
    if (wt.z > best) { best = wt.z; dist = d01.r; }
    if (wt.w > best) { dist = d11.r; }

    frag_data[0] = sum / w_sum;
    frag_data[1] = vec4(dist, 0.0, 0.0, 1.0);
}
