// Weather: lightning bolts (fsprecipitation.cpp). Emissive, added to the HDR scene; the light also goes into the
// screen's alpha, which is glow. Hidden behind anything the scene drew (its depth); no depth write.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

in vec3 vary_pos;
in vec4 vary_color;
in float vary_across;

uniform sampler2D depthMap;
uniform mat4 fs_inv_proj;   // inverse of the projection the depth was written with
uniform vec2 screen_res;

// View space depth (negative) of the scene at uv, as fsPrecipitationF.glsl
float sceneViewZ(vec2 uv)
{
    float d = textureLod(depthMap, uv, 0.0).r;
#ifdef REVERSE_Z
    if (d <= 0.0)
    {
        return -1.0e9; // sky
    }
    float ndc_z = d;
#else
    if (d >= 1.0)
    {
        return -1.0e9; // sky
    }
    float ndc_z = 2.0 * d - 1.0;
#endif
    vec4 p = fs_inv_proj * vec4(uv * 2.0 - 1.0, ndc_z, 1.0);
    return p.z / p.w;
}

void main()
{
    if (vary_pos.z < sceneViewZ(gl_FragCoord.xy / screen_res))
    {
        discard; // behind the scene
    }
    float x = 1.0 - vary_across * vary_across;
    float a = vary_color.a * x * x; // soft toward the ribbon's edges
    frag_color = vec4(vary_color.rgb * a, a);
}
