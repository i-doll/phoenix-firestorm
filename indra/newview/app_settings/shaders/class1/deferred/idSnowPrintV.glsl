/**
 * @file class1/deferred/idSnowPrintV.glsl
 * @brief <ID> Weather: one print pressed into the lying snow, as a quad over the trail map (Aurora env.wgsl vs_snow_print).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

uniform sampler2D id_snow_prints_map;   // two RGBA32F texels a print, as IDSnowPrint holds it
uniform int id_snow_print_first;        // the ring slot of instance 0
uniform vec4 id_snow_trail;             // xy map corner (agent), z extent (m), w fallen now
uniform vec4 id_wet_cover;

flat out vec4 vary_print_stamp;
flat out float vary_print_oval;
flat out float vary_print_sole;
flat out float vary_print_depth;
out vec2 vary_print_world;

float idShelterHeight(vec2 agent_xy);
float idRainSnowMemory(vec2 agent_xy);
float idRainTerrain(vec2 agent_xy);

const int ID_SNOW_PRINTS = 16384;
const int ID_SNOW_PRINTS_PER_ROW = 128;
const float ID_SNOW_PUSH_WIDE = 0.36;
const float ID_SNOW_PRINT_AGE = 240.0;

const vec2 ID_PRINT_CORNERS[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
                                         vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));

void main()
{
    int slot = (id_snow_print_first + gl_InstanceID) % ID_SNOW_PRINTS;
    ivec2 at = ivec2((slot % ID_SNOW_PRINTS_PER_ROW) * 2, slot / ID_SNOW_PRINTS_PER_ROW);
    vec4 a = texelFetch(id_snow_prints_map, at, 0);
    vec4 b = texelFetch(id_snow_prints_map, at + ivec2(1, 0), 0);

    float kept = exp(-max(id_snow_trail.w - b.y, 0.0) / ID_SNOW_PRINT_AGE);
    float depth = kept * clamp(b.z, 0.0, 1.0);
    float surface = idShelterHeight(a.xy);
    if (surface > -1.0e8 && b.x - surface > 0.45)
    {
        depth = 0.0;
    }
    if ((uint(id_wet_cover.z + 0.5) & 4u) != 0u && b.w > 0.0 && surface > -1.0e8 && depth > 0.0)
    {
        float under = surface - b.x <= 0.5 ? surface : idRainTerrain(a.xy);
        float stands = idRainSnowMemory(a.xy) * 0.25 * 0.8;
        if (stands > 0.01 && under > -1.0e8 && under - b.x <= 0.5)
        {
            float down = clamp((under + stands - b.x) / stands, 0.0, 1.0);
            depth = max(depth, down * kept);
        }
    }

    vec2 c = ID_PRINT_CORNERS[gl_VertexID % 6];
    vec2 along = vec2(cos(a.z), sin(a.z));
    vec2 side = vec2(-along.y, along.x);
    float half_len = max(a.w, 0.04);
    float past = ID_SNOW_PUSH_WIDE * 1.1;
    float half_wide = half_len * max(0.75, abs(b.w) * 1.25) + past;
    float reach = half_len * 1.25 + past;
    if (b.w < 0.0)
    {
        half_wide = max(a.w * -b.w, 0.03) * 1.1 + past;
        reach = a.w + half_wide;
    }
    vec2 xy = a.xy + along * c.x * reach + side * c.y * half_wide;

    vary_print_stamp = a;
    vary_print_oval = b.w;
    vary_print_sole = b.x;
    vary_print_depth = depth;
    vary_print_world = xy;
    vec2 uv = (xy - id_snow_trail.xy) / id_snow_trail.z;
    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, depth < 0.02 ? 0.0 : 1.0);
}
