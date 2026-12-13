/**
 * @file class3/deferred/idCloudsCompositeF.glsl
 * @brief <ID> Volumetric clouds: premultiplied over onto the lit scene, before haze.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

// Blended with ONE, SRC_ALPHA. The haze pass runs after this one and fogs the whole pixel by the
// distance of the geometry behind the cloud, so the in-scatter is pre-compensated here: after that
// pass the pixel holds the cloud's own fogged in-scatter over the fogged scene.

out vec4 frag_color;

in vec2 vary_fragcoord;

uniform sampler2D idCloudScene;

uniform vec3  sun_dir;
uniform vec3  moon_dir;
uniform int   sun_up_factor;
uniform vec4  waterPlane;
uniform float sky_hdr_scale;
uniform int   id_haze_compensate;
uniform vec4  id_lightning;
uniform mat4  id_eye_to_world;

float getDepth(vec2 pos_screen);
vec4 getPositionWithDepth(vec2 pos_screen, float depth);
bool isFarDepth(float d);
void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 additive, out vec3 atten);
vec3 srgb_to_linear(vec3 c);

// As skyF's: brightest toward the strike at the cloud base's height, a faint flash all round.
vec3 idLightningGlow(vec3 dir)
{
    float flat_len = length(dir.xy);
    float toward = flat_len > 1e-4 ? max(dot(dir.xy / flat_len, id_lightning.xy), 0.0) : 0.0;
    float around = toward * toward * toward;
    float dz = (dir.z - id_lightning.z) / 0.3;
    float height = exp(-dz * dz);
    float above = smoothstep(-0.05, 0.08, dir.z);
    return vec3(0.78, 0.82, 1.0) * id_lightning.w * above * (around * height * 1.6 + 0.15);
}

void main()
{
    vec4 cloud = texelFetch(idCloudScene, ivec2(gl_FragCoord.xy), 0);
    if (cloud.a >= 1.0)
    {
        discard;
    }

    vec3 scatter = cloud.rgb;
    float trans = cloud.a;

    if (id_lightning.w > 0.001)
    {
        vec3 dir = normalize(mat3(id_eye_to_world) * getPositionWithDepth(vary_fragcoord.xy, 0.5).xyz);
        scatter += (1.0 - trans) * idLightningGlow(dir) * 0.6;
    }

    if (id_haze_compensate != 0)
    {
        vec2 tc = vary_fragcoord.xy;
        float depth = getDepth(tc);
        if (!isFarDepth(depth))
        {
            vec3 pos = getPositionWithDepth(tc, depth).xyz;
            if (waterPlane.w > 0.0 || dot(pos, waterPlane.xyz) + waterPlane.w > 0.0)
            {
                vec3 light_dir = (sun_up_factor == 1) ? sun_dir : moon_dir;
                vec3 sunlit;
                vec3 amblit;
                vec3 additive;
                vec3 atten;
                calcAtmosphericVarsLinear(pos, vec3(0.0, 0.0, 1.0), light_dir, sunlit, amblit, additive, atten);
                vec3 haze_add = srgb_to_linear(additive * 2.0) * sky_hdr_scale;
                scatter = (scatter - (1.0 - trans) * haze_add) / max(atten.r, 0.02);
            }
        }
    }

    scatter = mix(scatter, vec3(0.0), isnan(scatter));
    frag_color = vec4(clamp(scatter, vec3(-11.2), vec3(11.2)), trans);
}
