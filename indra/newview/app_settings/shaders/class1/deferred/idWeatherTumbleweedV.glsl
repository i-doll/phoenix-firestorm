/**
 * @file class1/deferred/idWeatherTumbleweedV.glsl
 * @brief <ID> Weather: a tumbleweed's twigs into the G-buffer, or (ID_TW_MOTION) its motion since the last frame.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

in vec3 position;
in vec3 normal;

uniform mat4 id_tw_modelview;           // this frame's view * model
uniform mat4 id_tw_proj;                // the projection the G-buffer is drawn with (depth convention, jitter)

#ifdef ID_TW_MOTION
uniform mat4 id_tw_prev_modelview;      // this frame's view * last frame's model
uniform mat4 id_tw_unjittered;          // this frame's projection, unjittered
uniform mat4 id_tw_eye_to_prev_clip;    // this frame's eye space -> last frame's clip space, unjittered
out vec4 v_cur;
out vec4 v_prev;
out float v_eye_depth;
#else
out vec3 vary_normal;
out vec3 vary_position;
#endif

void main()
{
    vec4 eye = id_tw_modelview * vec4(position, 1.0);
    gl_Position = id_tw_proj * eye;
#ifdef ID_TW_MOTION
    v_cur = id_tw_unjittered * eye;
    v_prev = id_tw_eye_to_prev_clip * (id_tw_prev_modelview * vec4(position, 1.0));
    v_eye_depth = -eye.z;
#else
    vary_normal = mat3(id_tw_modelview) * normal;
    vary_position = eye.xyz;
#endif
}
