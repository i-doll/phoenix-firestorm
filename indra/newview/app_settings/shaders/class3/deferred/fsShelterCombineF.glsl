// Weather: the roof map's combine pass (fsshelter.cpp), one fragment per map texel. The map's pass leaves the solid
// surfaces' depth in its depth buffer and, from the alpha tested casters, which write no depth there, the nearest top
// of the porous ones (leaves, trees, grass) in its colour's red, of the whole ones (an opaque texture in alpha mask
// mode) in its green; this writes what the shaders sample (fsShelterF.glsl):
//   r  the solid surfaces' depth, the whole alpha tested ones' too: 0 at the map's top, 1 for nothing
//   g  the foliage's top over them, the same depth scale, 1 for none
//   b  how much foliage stands over a place, 0..1: the share of the texels around it with foliage more than
//      FS_FOLIAGE_ABOVE over their solid surface, a tent over about a metre each way (in two passes, x then y), so a canopy thins the snow and the
//      rain under it smoothly, densest under its middle, with no stencil of its leaves; low foliage (grass) lies under
//      the snow and counts for nothing

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D fs_shelter_depth;       // the pass's depth buffer
uniform sampler2D fs_shelter_foliage_top; // r: the nearest porous caster's depth, g: whole one's (1: none)
uniform float fs_shelter_depth_m;         // metres per unit of depth

const float FS_FOLIAGE_ABOVE = 1.0; // m
const int FS_FOLIAGE_RADIUS = 6;    // texels (6 x 15.6 cm), every second one sampled

float fs_foliage_at(ivec2 t, ivec2 size)
{
    t = clamp(t, ivec2(0), size - 1);
    vec2 masked = texelFetch(fs_shelter_foliage_top, t, 0).rg;
    float solid = min(texelFetch(fs_shelter_depth, t, 0).r, masked.g);
    float top = masked.r;
    return (top < 1.0 && (solid - top) * fs_shelter_depth_m > FS_FOLIAGE_ABOVE) ? 1.0 : 0.0;
}

uniform sampler2D fs_shelter_rows; // pass 1: the rows' tent (r), from pass 0
uniform int fs_shelter_pass;       // 0: the tent along x into fs_shelter_rows, 1: along y, and the map

// Twin of fsweather::foliageTentWeight: the tent's weight at an offset of -6..6 texels, every second one
float fs_tent(int o)
{
    return float(FS_FOLIAGE_RADIUS + 2 - abs(o));
}

void main()
{
    ivec2 t = ivec2(gl_FragCoord.xy);
    ivec2 size = textureSize(fs_shelter_depth, 0);
    float sum = 0.0;
    float wsum = 0.0;
    if (fs_shelter_pass == 0)
    {
        for (int i = -FS_FOLIAGE_RADIUS; i <= FS_FOLIAGE_RADIUS; i += 2)
        {
            sum += fs_tent(i) * fs_foliage_at(t + ivec2(i, 0), size);
            wsum += fs_tent(i);
        }
        frag_color = vec4(sum / wsum, 0.0, 0.0, 1.0);
        return;
    }
    // the tent is separable: along y over the rows' tents
    for (int j = -FS_FOLIAGE_RADIUS; j <= FS_FOLIAGE_RADIUS; j += 2)
    {
        sum += fs_tent(j) * texelFetch(fs_shelter_rows, clamp(t + ivec2(0, j), ivec2(0), size - 1), 0).r;
        wsum += fs_tent(j);
    }
    vec2 masked = texelFetch(fs_shelter_foliage_top, t, 0).rg;
    float solid = min(texelFetch(fs_shelter_depth, t, 0).r, masked.g);
    float top = masked.r;
    frag_color = vec4(solid, top < solid ? top : 1.0, sum / wsum, 1.0);
}
