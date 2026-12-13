/**
 * @file class1/deferred/idLightningF.glsl
 * @brief <ID> Weather: a lightning bolt's ribbon, soft across its width, added to the lit scene (Aurora object.wgsl LINE).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

in vec3 vary_lightning_world;
in vec2 vary_lightning_uv;
in vec4 vary_lightning_color;

uniform sampler2D depthMap;
uniform mat4 id_lightning_inv_proj;     // clip -> eye, for the depth buffer's convention
uniform vec3 id_lightning_cam;          // agent
uniform vec4 id_lightning_screen;       // w, h, 1/w, 1/h
uniform int id_lightning_mask;          // 1: only where the bolt covers the pixel, for FSR's mask

bool isFarDepth(float d);
float ndcZFromScreenDepth(float d);

bool idLightningHidden(float dist)
{
    ivec2 res = textureSize(depthMap, 0);
    float depth = texelFetch(depthMap, clamp(ivec2(gl_FragCoord.xy), ivec2(0), res - 1), 0).r;
    if (isFarDepth(depth))
    {
        return false;
    }
    vec2 suv = gl_FragCoord.xy * id_lightning_screen.zw;
    vec4 scene = id_lightning_inv_proj * vec4(suv * 2.0 - 1.0, ndcZFromScreenDepth(depth), 1.0);
    scene /= scene.w;
    return length(scene.xyz) < dist;
}

void main()
{
    float a = clamp(1.0 - abs(vary_lightning_uv.y * 2.0 - 1.0), 0.0, 1.0);
    float alpha = a * a * vary_lightning_color.a;
    if (alpha < 0.002 || idLightningHidden(distance(vary_lightning_world, id_lightning_cam)))
    {
        discard;
    }
    if (id_lightning_mask != 0)
    {
        frag_color = vec4(min(alpha * 25.0, 1.0));
        return;
    }
    frag_color = vec4(vary_lightning_color.rgb * alpha, 0.0);
}
