// Bloom: pick out the bright parts of the HDR scene at half resolution

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

in vec2 vary_fragcoord;

uniform sampler2D diffuseRect;  // full resolution HDR scene, linear
uniform sampler2D exposureMap;
uniform vec2 src_texel;         // one texel of diffuseRect

uniform float exposure;
uniform float bloom_threshold;  // in exposed (on screen) brightness
uniform float bloom_knee;       // width of the soft transition below the threshold
uniform int fs_bloom_hq;        // FSRenderBloomHQFilter: the firefly weights only push down taps that stand out
uniform float fs_bloom_cap;     // the most a texel may hold, scene units: what the summed bloom has room for

float luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// What of this colour passes the threshold, easing in over the knee rather than switching on
vec3 brightPart(vec3 c)
{
    float brightness = max(c.r, max(c.g, c.b));
    float soft = clamp(brightness - bloom_threshold + bloom_knee, 0.0, 2.0 * bloom_knee);
    soft = soft * soft / (4.0 * bloom_knee + 1e-4);
    float contribution = max(soft, brightness - bloom_threshold) / max(brightness, 1e-4);
    return c * contribution;
}

vec3 tap(vec2 tc, float scale, inout float weight_sum)
{
    vec3 c = texture(diffuseRect, tc).rgb * scale;
    // A NaN or Inf texel would poison the weights and spread over the whole bloom
    c = mix(c, vec3(0.0), isnan(c));
    c = min(c, vec3(65000.0));
    c = brightPart(c);
    // A single very bright pixel would otherwise turn into a flickering blob: weigh each tap
    // down by its own brightness, so the average leans toward the typical value
    float w = 1.0 / (1.0 + luminance(c));
    weight_sum += w;
    return c * w;
}

// The largest channel: a saturated red or blue firefly counts in full, as luminance would not
float peakOf(vec3 c)
{
    return max(c.r, max(c.g, c.b));
}

void main()
{
    vec2 tc = vary_fragcoord.xy;
    float scale = max(exposure * texture(exposureMap, vec2(0.5)).r, 1e-4);

    vec3 c;
    if (fs_bloom_hq != 0)
    {
        // The firefly weight below also pushes down every tap of an evenly bright area against
        // the darker taps at its edge, so a small bright window or the sun's disc loses up to half
        // its light at every edge and blooms as a shrunken, rounded blob. Here each full resolution
        // texel of the 4x4 this texel covers is compared with its own 8 neighbours, and only what
        // it has above the brightest of them is squashed (to at most 1 more): a lone bright pixel
        // is crushed wherever it lands, while a lamp two pixels wide or an even area keeps all
        // its light. Comparing texels rather than the four bilinear taps keeps a small lamp's
        // bloom the same at every position (taps split it differently as it moves, so it pulsed
        // during a pan), and a brighter texel never gives less bloom. The outlier idea follows
        // Alchemy Viewer's bloomDownsampleF.glsl (Copyright (C) 2026, Alchemy Viewer Project,
        // LGPL 2.1). Texels off the screen are left out, of the average and as neighbours (a
        // clamped edge texel was its own bright neighbour, so a lone spark on the edge escaped).
        ivec2 size = textureSize(diffuseRect, 0);
        ivec2 base = ivec2(floor(tc * vec2(size))) - ivec2(3); // the 4x4 starts at base + 1
        vec3 col[36];
        float pk[36];
        for (int j = 0; j < 36; ++j)
        {
            ivec2 p = base + ivec2(j % 6, j / 6);
            col[j] = vec3(0.0);
            pk[j] = -1.0; // off the screen
            if (all(greaterThanEqual(p, ivec2(0))) && all(lessThan(p, size)))
            {
                vec3 t = texelFetch(diffuseRect, p, 0).rgb * scale;
                t = mix(t, vec3(0.0), isnan(t));
                col[j] = brightPart(min(t, vec3(65000.0)));
                pk[j] = peakOf(col[j]);
            }
        }
        c = vec3(0.0);
        float n = 0.0;
        for (int y = 1; y < 5; ++y)
        {
            for (int x = 1; x < 5; ++x)
            {
                int j = y * 6 + x;
                float l = pk[j];
                if (l < 0.0)
                {
                    continue;
                }
                float m = max(max(max(pk[j - 7], pk[j - 6]), max(pk[j - 5], pk[j - 1])),
                              max(max(pk[j + 1], pk[j + 5]), max(pk[j + 6], pk[j + 7])));
                float over = max(l - max(m, 0.0), 0.0);
                float kept = l - over + over / (1.0 + over);
                c += l > 0.0 ? col[j] * (kept / l) : vec3(0.0);
                n += 1.0;
            }
        }
        c /= max(n, 1.0);
    }
    else
    {
        // Four bilinear taps cover the 4x4 source texels around this half resolution texel
        float weight_sum = 0.0;
        c = tap(tc + vec2(-1.0, -1.0) * src_texel, scale, weight_sum);
        c += tap(tc + vec2( 1.0, -1.0) * src_texel, scale, weight_sum);
        c += tap(tc + vec2(-1.0,  1.0) * src_texel, scale, weight_sum);
        c += tap(tc + vec2( 1.0,  1.0) * src_texel, scale, weight_sum);
        // every weight is above zero, the floor only guards against a broken input (a floor of
        // 1e-4 overtook the weights of a field brighter than 40,000 and cut it by a third)
        c /= max(weight_sum, 1e-8);
    }

    // Back to scene units, it is added before exposure is applied. Kept under fs_bloom_cap (8,000
    // at most, far past white at any exposure), so the summed levels, the streaks and the lens dirt
    // stay inside half float range instead of overflowing to infinity on a very bright area; the
    // hue is kept
    c /= scale;
    float top = max(c.r, max(c.g, c.b));
    c *= top > fs_bloom_cap ? fs_bloom_cap / top : 1.0;
    frag_color = vec4(c, 1.0);
}
