/**
 * @file class1/deferred/idLightningV.glsl
 * @brief <ID> Weather: a lightning bolt's segment as a camera-facing ribbon, its halo or its core (Aurora object.wgsl AXIS).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

uniform mat4 id_lightning_view_proj;    // agent -> clip, as the scene was rasterised
uniform vec3 id_lightning_cam;          // agent
uniform vec3 id_lightning_cam_right;    // agent
uniform vec4 id_lightning_screen;       // w, h, 1/w, 1/h
// Five RGBA32F texels a segment, one row each: a.xyz and the core's width, b.xyz, the core's linear rgb and alpha,
// the halo's linear rgb and alpha, the core's and the halo's glow
uniform sampler2D id_lightning_map;

out vec3 vary_lightning_world;
out vec2 vary_lightning_uv;
out vec4 vary_lightning_color;

const float ID_LIGHTNING_MIN_PX = 1.3;
const float ID_LIGHTNING_HALO = 7.0;

const vec2 ID_LIGHTNING_CORNERS[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
                                             vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));

void main()
{
    int segment = gl_InstanceID / 2;
    bool core = (gl_InstanceID & 1) != 0;
    vec4 a = texelFetch(id_lightning_map, ivec2(0, segment), 0);
    vec4 b = texelFetch(id_lightning_map, ivec2(1, segment), 0);
    vec4 shade = texelFetch(id_lightning_map, ivec2(core ? 2 : 3, segment), 0);
    vec4 glows = texelFetch(id_lightning_map, ivec2(4, segment), 0);

    vec3 axis = b.xyz - a.xyz;
    vec3 mid = (a.xyz + b.xyz) * 0.5;
    vec3 to_cam = normalize(id_lightning_cam - mid);
    vec3 side = cross(to_cam, axis / max(length(axis), 1e-6));
    vec3 right = dot(side, side) > 1e-6 ? normalize(side) : id_lightning_cam_right;

    vec4 clip0 = id_lightning_view_proj * vec4(mid, 1.0);
    vec4 clip1 = id_lightning_view_proj * vec4(mid + right, 1.0);
    float px_per_m = length((clip1.xy / max(clip1.w, 1e-3) - clip0.xy / max(clip0.w, 1e-3)) * id_lightning_screen.xy * 0.5);
    float real = core ? a.w : a.w * ID_LIGHTNING_HALO;
    float width = max(real, ID_LIGHTNING_MIN_PX / max(px_per_m, 1e-3));
    float coverage = clamp(real / max(width, 1e-6), 0.0, 1.0);

    vec2 c = ID_LIGHTNING_CORNERS[gl_VertexID % 6];
    vec3 world = mid + right * c.x * width * 0.5 + axis * 0.5 * c.y;
    float glow = core ? glows.x : glows.y;

    gl_Position = id_lightning_view_proj * vec4(world, 1.0);
    vary_lightning_world = world;
    vary_lightning_uv = vec2(0.5 - c.y * 0.5, 0.5 - c.x * 0.5);
    vary_lightning_color = vec4(shade.rgb * (1.0 + glow * 2.0), shade.a * coverage);
}
