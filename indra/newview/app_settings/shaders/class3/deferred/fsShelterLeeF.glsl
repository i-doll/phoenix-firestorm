// Weather: the roof map's lee pass (fsshelter.cpp FSShelterMap::updateLee), one fragment per map texel. Bakes
// fs_lee_height (fsShelterF.glsl) at the texel's centre for the current wind: the height below which a drop arriving
// along the slant is blocked (agent z, FS_SHELTER_NONE when nothing blocks). Run when the map is redrawn, the wind's
// slant changes noticeably, or rain turns to snow; the drops (fsPrecipitationV.glsl) and the snow memory
// (fsSnowMemoryF.glsl) then read one texel instead of marching the map each.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform vec4 fs_lee_wind;        // xy where the wind blows to (unit, zero when calm), z the slope (fsweather::windSlope), w 1 for snow
uniform sampler2D fs_shelter_map; // fsShelterF.glsl
uniform mat4 fs_shelter_mat;

float fs_lee_height(vec2 xy, vec2 wind_dir, float slope, bool snow);

void main()
{
    ivec2 t = ivec2(gl_FragCoord.xy);
    vec2 size = vec2(textureSize(fs_shelter_map, 0));
    // the texel's centre in the map's clip space, back to agent xy (orthographic and axis aligned: fs_shelter_uv inverted)
    vec2 c = (vec2(t) + 0.5) / size * 2.0 - 1.0;
    vec2 xy = (c - vec2(fs_shelter_mat[3][0], fs_shelter_mat[3][1])) / vec2(fs_shelter_mat[0][0], fs_shelter_mat[1][1]);
    frag_color = vec4(fs_lee_height(xy, fs_lee_wind.xy, fs_lee_wind.z, fs_lee_wind.w > 0.5), 0.0, 0.0, 1.0);
}
