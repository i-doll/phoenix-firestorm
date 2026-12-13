/**
 * @file class3/deferred/idCloudLightCacheF.glsl
 * @brief <ID> Volumetric clouds: one slice of the light cache, the sun and sky optical depth that the
 * march would otherwise gather past its first few metres of each light ray.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform vec3  id_camera_global;
uniform int   id_light_cache_slice;
uniform int   id_light_cache_slices;
uniform int   id_light_cache_res;   // texels across
uniform vec2  id_light_cache_z;     // altitude of the bottom and top of the volume
uniform float id_light_cache_size;  // metres across; the texture repeats every this many metres
uniform vec3  id_light_cache_dir;   // toward the light

float idCloudDensityAll(vec3 world_pos, float footprint_m, bool cheap);
float idCloudSigma(float density);

// The march takes the first two steps of its doubling light ray (63.5 m, 127 m) and the first 60 m
// of the sky ray itself; these are the rest of both rays, with the same step lengths.
const float ID_SUN_STEPS[4] = float[4](254.0, 508.0, 1016.0, 2032.0);
const float ID_SKY_STEPS[2] = float[2](180.0, 480.0);

void main()
{
    // The volume spans one full 40960 m weather tile, so every texel maps directly to world xy.
    vec2 xy = (floor(gl_FragCoord.xy) + 0.5) * (id_light_cache_size / float(id_light_cache_res));
    float z = mix(id_light_cache_z.x, id_light_cache_z.y, (float(id_light_cache_slice) + 0.5) / float(id_light_cache_slices));
    vec3 p = vec3(xy, z);

    float sun = 0.0;
    float dist = 0.0;
    for (int j = 0; j < 4; ++j)
    {
        float len = ID_SUN_STEPS[j];
        vec3 s = p + id_light_cache_dir * (dist + 0.5 * len);
        dist += len;
        if (s.z >= id_light_cache_z.y && id_light_cache_dir.z >= 0.0)
        {
            break;
        }
        sun += idCloudSigma(idCloudDensityAll(s, len, true)) * len;
    }

    float sky = 0.0;
    dist = 0.0;
    for (int j = 0; j < 2; ++j)
    {
        float len = ID_SKY_STEPS[j];
        vec3 s = p + vec3(0.0, 0.0, dist + 0.5 * len);
        dist += len;
        if (s.z >= id_light_cache_z.y || sky >= 12.0)
        {
            break;
        }
        sky += idCloudSigma(idCloudDensityAll(s, len, true)) * len;
    }

    frag_color = vec4(sun, sky, 0.0, 1.0);
}
