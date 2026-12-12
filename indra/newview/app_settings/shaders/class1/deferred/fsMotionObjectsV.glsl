/**
 * @file fsMotionObjectsV.glsl
 * @brief FSRenderMotionVectorsObjects: moving objects and avatars, where they are and where they were.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

// fsmotionobjects.cpp draws, after the G-buffer, every draw that moved since the last frame: a draw with a
// model matrix that changed (moving objects, attachments, vehicles) and every rigged draw whose palette
// changed. FS_MVO_RIGGED: the vertex is skinned twice, with this frame's palette and last frame's (the
// blend of avatar/objectSkinV.glsl, without its skin-once and palette buffer paths: the palettes are this
// program's own uniforms). FS_MVO_AVATAR: the classic avatar body (avatar/avatarSkinV.glsl's blend of two of
// 15 joints), whose palettes hold the view already: this frame's gives this frame's eye space, last frame's
// last frame's, so last frame's unjittered projection finishes it (the skirt's wind is left out).

#ifdef FS_MVO_FLEXI
#extension GL_ARB_shader_storage_buffer_object : require
#endif

in vec3 position;

uniform mat4 fs_mvo_modelview;          // this frame: view * model (view alone without a model matrix)
uniform mat4 fs_mvo_prev_modelview;     // this frame's view * last frame's model
uniform mat4 fs_mvo_depth_proj;         // the projection the G-buffer was drawn with (jitter, depth convention)
uniform mat4 fs_mvo_proj;               // this frame's projection, unjittered
uniform mat4 fs_mvo_eye_to_prev_clip;   // this frame's eye space -> last frame's clip space, unjittered

out vec4 v_cur;                         // clip space, unjittered
out vec4 v_prev;                        // last frame's clip space, unjittered
out float v_eye_depth;                  // -z in this frame's eye space

#ifdef FS_MVO_ALPHA
// Blended surfaces (hair, sheer clothing, blended leaves): they aren't in the depth, so the fragment shader tests
// their alpha instead (texture, vertex colour and material factor) and only rejects what is behind the G-buffer's surface
in vec2 texcoord0;
in vec4 diffuse_color;
uniform mat4 fs_mvo_tex_matrix;         // the draw's texture matrix (identity without one)
out vec2 vary_texcoord0;
out float vary_alpha;
#endif

#ifdef FS_MVO_AVATAR
in vec4 weight;

uniform vec4 fs_mvo_av[45];             // rows of 15 joints at 0, 15 and 30, as matrixPalette (avatarSkinV.glsl)
uniform vec4 fs_mvo_av_prev[45];
uniform mat4 fs_mvo_prev_proj;          // last frame's projection, unjittered

vec4 avatarEye(vec4 r0a, vec4 r0b, vec4 r1a, vec4 r1b, vec4 r2a, vec4 r2b, float x, vec4 p)
{
    return vec4(dot(mix(r0a, r0b, x), p), dot(mix(r1a, r1b, x), p), dot(mix(r2a, r2b, x), p), 1.0);
}
#endif

#ifdef FS_MVO_IMPOSTOR
// An avatar's impostor card (LLVOAvatar::renderImpostor): last frame's centre and half width and height along its axes.
// A texcoord (u, v) sits at centre + left (1 - 2u) + up (2v - 1) on both cards, so each pixel of the picture is found
// where it was.
in vec2 texcoord0;
uniform vec3 fs_mvo_imp_prev[3];
out vec2 vary_texcoord0;
#endif

#ifdef FS_MVO_FLEXI
// Flexible prims: their vertices are rebuilt on the CPU as they sway. Last frame's positions of this draw's vertex
// range, from fs_mvo_flexi_first on, as the last motion pass copied them (vec4, the vertex buffer's layout).
layout(std430) readonly buffer FSMotionFlexiPrev
{
    vec4 fs_mvo_flexi_prev[];
};
uniform int fs_mvo_flexi_first;
#endif

#ifdef FS_MVO_RIGGED
in vec4 weight4;

// Both palettes in one uniform block (fsmotionobjects.cpp, binding 12): as plain uniforms they took about 660 vec4,
// more than some drivers give a vertex shader. std140 mat3x4: three vec4 columns, as glUniformMatrix3x4fv reads them.
layout(std140) uniform FSMotionPalettes
{
    mat3x4 fs_mvo_palette[MAX_JOINTS_PER_MESH_OBJECT];
    mat3x4 fs_mvo_prev_palette[MAX_JOINTS_PER_MESH_OBJECT];
};
uniform int fs_mvo_palette_size;        // both palettes are of the same skin: the same size
uniform vec3 fs_mvo_skin_origin;
uniform vec3 fs_mvo_prev_skin_origin;

// As getSkinBlend (objectSkinV.glsl): the same clamping and the same fallback for broken weights
void skinWeights(out ivec4 idx, out vec4 w)
{
    w = fract(weight4);
    vec4 index = floor(weight4);
    int last = min(max(fs_mvo_palette_size - 1, 0), MAX_JOINTS_PER_MESH_OBJECT - 1);
    index = clamp(index, vec4(0.0), vec4(float(last)));
    float sum = w.x + w.y + w.z + w.w;
    if (sum <= 0.00001)
    {
        w = vec4(1.0, 0.0, 0.0, 0.0);
        index = vec4(0.0);
        sum = 1.0;
    }
    w *= 1.0 / sum;
    idx = ivec4(index);
}

vec3 skinWith(mat3x4 j1, mat3x4 j2, mat3x4 j3, mat3x4 j4, vec4 w, vec3 p)
{
    mat3 m = mat3(j1) * w.x + mat3(j2) * w.y + mat3(j3) * w.z + mat3(j4) * w.w;
    vec3 t = vec3(j1[0].w, j1[1].w, j1[2].w) * w.x + vec3(j2[0].w, j2[1].w, j2[2].w) * w.y
           + vec3(j3[0].w, j3[1].w, j3[2].w) * w.z + vec3(j4[0].w, j4[1].w, j4[2].w) * w.w;
    return m * p + t;
}
#endif

void main()
{
#ifdef FS_MVO_AVATAR
    int i = clamp(int(floor(weight.x)), 0, 14);
    int n = min(i + 1, 14);
    float x = fract(weight.x);
    vec4 p = vec4(position, 1.0);
    vec4 cur_eye = avatarEye(fs_mvo_av[i], fs_mvo_av[n], fs_mvo_av[i + 15], fs_mvo_av[n + 15], fs_mvo_av[i + 30], fs_mvo_av[n + 30], x, p);
    vec4 prev_eye = avatarEye(fs_mvo_av_prev[i], fs_mvo_av_prev[n], fs_mvo_av_prev[i + 15], fs_mvo_av_prev[n + 15],
                              fs_mvo_av_prev[i + 30], fs_mvo_av_prev[n + 30], x, p);
    gl_Position = fs_mvo_depth_proj * cur_eye;
    v_cur = fs_mvo_proj * cur_eye;
    v_prev = fs_mvo_prev_proj * prev_eye;
    v_eye_depth = -cur_eye.z;
#else
#ifdef FS_MVO_RIGGED
    ivec4 i;
    vec4 w;
    skinWeights(i, w);
    vec3 cur_pos = skinWith(fs_mvo_palette[i.x], fs_mvo_palette[i.y], fs_mvo_palette[i.z], fs_mvo_palette[i.w], w, position)
                 + fs_mvo_skin_origin;
    vec3 prev_pos = skinWith(fs_mvo_prev_palette[i.x], fs_mvo_prev_palette[i.y], fs_mvo_prev_palette[i.z], fs_mvo_prev_palette[i.w], w, position)
                  + fs_mvo_prev_skin_origin;
#elif defined(FS_MVO_IMPOSTOR)
    vec3 cur_pos = position;
    vec3 prev_pos = fs_mvo_imp_prev[0] + fs_mvo_imp_prev[1] * (1.0 - 2.0 * texcoord0.x) + fs_mvo_imp_prev[2] * (2.0 * texcoord0.y - 1.0);
    vary_texcoord0 = texcoord0;
#elif defined(FS_MVO_FLEXI)
    vec3 cur_pos = position;
    vec3 prev_pos = fs_mvo_flexi_prev[gl_VertexID - fs_mvo_flexi_first].xyz;
#else
    vec3 cur_pos = position;
    vec3 prev_pos = position;
#endif
    vec4 cur_eye = fs_mvo_modelview * vec4(cur_pos, 1.0);
    vec4 prev_eye = fs_mvo_prev_modelview * vec4(prev_pos, 1.0);
    gl_Position = fs_mvo_depth_proj * cur_eye;
    v_cur = fs_mvo_proj * cur_eye;
    v_prev = fs_mvo_eye_to_prev_clip * prev_eye;
    v_eye_depth = -cur_eye.z;
#ifdef FS_MVO_ALPHA
    vary_texcoord0 = (fs_mvo_tex_matrix * vec4(texcoord0, 0.0, 1.0)).xy;
    vary_alpha = diffuse_color.a;
#endif
#endif
}
