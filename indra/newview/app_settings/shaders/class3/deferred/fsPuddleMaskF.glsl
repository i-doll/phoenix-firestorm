// Weather under FSR: where the rain's puddles move this frame, into FSR's media mask (fsfsr.cpp build_media_mask).
// The rings and the puddle trails change the puddles' shading on ground that doesn't move, so FSR kept blending
// them into its history and they blurred away. The same puddle test as fsSnowPassF.glsl fs_pass_rain (keep the
// two in step), less its material: exposed, gentle enough, inside the puddle field, and rings falling or a ripple there.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D depthMap;
uniform vec2 screen_res;
uniform float fs_rain_wet;      // wet level 0..1: fs_bind_rain_ground binds the rain only to a program that has it
uniform float fs_rain_puddle;   // puddle level 0..1, 0 when off
uniform float fs_rain_amount;   // rain amount 0..1, 0 when not raining
uniform mat4 fs_rain_inv_view;  // eye space to agent space
uniform vec2 fs_rain_offset;    // the agent region's global origin modulo FS_RAIN_PERIOD (768 m)
uniform sampler2D fs_puddle_ripple_map; // puddle trails: r height (m)
uniform vec4 fs_puddle_ripple_rect;     // xy the grid corner (agent space), z its side (m), w 1 when bound

vec4 getPosition(vec2 pos_screen); // deferredUtil.glsl
float fs_rain_exposed(vec3 pos_agent, vec3 geo_normal); // fsShelterF.glsl
float fs_rain_beyond(vec3 pos_agent);
float fs_ground_pattern(vec2 g); // fsRainNoiseF.glsl
float fs_puddle_edge(vec2 g, float detail);
float fs_puddle_slope_bias(float nz);
float fs_puddle_share(float f, float th, float edge);

// Mirrors fsSnowPassF.glsl fs_puddle_threshold and fsweather::puddleThreshold
float fs_puddle_threshold(float level)
{
    return 0.78 - 0.25 * sqrt(clamp(level, 0.0, 1.0));
}

void main()
{
    vec2 uv = gl_FragCoord.xy / screen_res;
    float d = textureLod(depthMap, uv, 0.0).r;
    vec3 pos = (fs_rain_inv_view * vec4(getPosition(uv).xyz, 1.0)).xyz;
    // the geometric normal from the depth's derivatives, in uniform control flow, turned toward the camera
    vec3 geo_n = normalize(cross(dFdx(pos), dFdy(pos)));
    vec3 cam = fs_rain_inv_view[3].xyz;
    geo_n *= sign(dot(geo_n, cam - pos) + 1.0e-6);
#ifdef REVERSE_Z
    bool sky = d <= 0.0;
#else
    bool sky = d >= 1.0;
#endif
    float mask = 0.0;
    // The pass lowers the puddle field by the slope of a smoothed normal this mask cannot read (it has the depth alone),
    // so here the faceted slope's bias is halved and the rim taken from its outer edge: a little generous, never short
    float bias = 0.5 * fs_puddle_slope_bias(geo_n.z);
    float th = fs_puddle_threshold(fs_rain_puddle);
    if (!sky && fs_rain_wet > 0.0 && fs_rain_puddle > 0.0 && geo_n.z > 0.15 && 1.05 + bias > th - 0.04)
    {
        float reach = fs_rain_exposed(pos, geo_n) * (1.0 - fs_rain_beyond(pos));
        vec2 g = pos.xy + fs_rain_offset;
        float pattern = fs_ground_pattern(g) + bias + fs_puddle_edge(g, 1.0);
        float p = fs_puddle_share(pattern + 0.06, th, 0.12) * reach;
        float moving = fs_rain_amount > 0.0 ? 1.0 : 0.0; // the rings
        vec2 ruv = (pos.xy - fs_puddle_ripple_rect.xy) / max(fs_puddle_ripple_rect.z, 1.0e-3);
        if (fs_puddle_ripple_rect.w > 0.0 && all(greaterThanEqual(ruv, vec2(0.0))) && all(lessThanEqual(ruv, vec2(1.0))))
        {
            moving = max(moving, smoothstep(0.0003, 0.002, abs(textureLod(fs_puddle_ripple_map, ruv, 0.0).r)));
        }
        mask = p * moving;
    }
    frag_color = vec4(mask);
}
