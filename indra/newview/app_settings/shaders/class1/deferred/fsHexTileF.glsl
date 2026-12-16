// Hex tiling (Mikkelsen 2022, "Practical Real-Time Hex-Tiling", JCGT 11(2)), shared by the terrain anti-tiling
// (fsTerrainAntiTilingF.glsl, mode 2) and the lying snow's detail (softenLightF.glsl). The texture is laid out on a
// grid of hexagonal cells, each with its own random offset (and rotation); the caller blends the three cells around
// a pixel with fsHexWeights, sharpened by a value it picks (colour luminance, height), so the seams follow the
// texture's features. Every fetch uses the derivatives of the original coordinate (textureGrad, rotated with the
// cell), so the mip level is the one the plain fetch would have picked and nothing seams at cell borders.
// Plain values only across the interface: NVIDIA's linker rejects a struct declared in two linked objects.
// No extra textures: the noise is hashed from the cell.

// Hashes without sin(): stable for the large coordinates far out in a region
float fsATHash12(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec3 fsATHash32(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yxz + 33.33);
    return fract((p3.xxy + p3.yzz) * p3.zyx);
}

const float FS_AT_HEX_CONTRAST = 0.6;   // how much the steering value (luminance, height) steers the cell weights
const float FS_AT_HEX_SHARPNESS = 7.0;  // exponent on the barycentric weights

// fsHexFetch (after fsHexCells below): fetch tex in the three hex cells around uv. ddx, ddy: uv's screen derivatives, taken by the caller in uniform
// control flow. strength 0-1: 0 samples the original coordinate in every cell (the plain fetch). rotate: 1 turns the
// cells at random (0 for textures with a direction, such as paving or planks). st_scale: uv to the lattice's
// coordinate per axis; Mikkelsen's regular cells are vec2(2 sqrt 3), about 3.5 cell centres per texture tile, and a
// smaller value gives larger cells. period: (0, 0) for none; else the cell ids (x, y) repeat after (period.x, 0) and
// (-period.y / 2, period.y), the steps the lattice takes for whole periods of uv along x and y (st_scale.x must make
// a uv period whole in skewed x, st_scale.y in skewed y; see the snow's caller), so the hashes, and with them the
// cells, repeat with the texture. c0-c2: the raw fetches; rot0-rot2: the cells' rotations (turn a fetched tangent
// space xy back with xy * rot); bary: the cells' barycentric weights for fsHexWeights.
// fsHexCells: the cells alone, without the fetches (the same arguments as fsHexFetch): uv0-uv2 each cell's coordinate
// for textureGrad, with rot0-rot2 turning the derivatives (rot * ddx). A caller fetching two textures at the same uv
// (the snow's normal and colour) works the cells out once and fetches both with fsHexFetchCells.
void fsHexCells(vec2 uv, float strength, float rotate, vec2 st_scale, vec2 period,
                out vec2 uv0, out vec2 uv1, out vec2 uv2, out mat2 rot0, out mat2 rot1, out mat2 rot2, out vec3 bary)
{
    // The triangle grid whose vertices are the hex cell centres (Mikkelsen's TriangleGrid)
    vec2 st = uv * st_scale;
    vec2 skewed = vec2(st.x - 0.57735027 * st.y, 1.15470054 * st.y);
    vec2 base_id = floor(skewed);
    vec3 temp = vec3(fract(skewed), 0.0);
    temp.z = 1.0 - temp.x - temp.y;
    float s = step(0.0, -temp.z);
    float s2 = 2.0 * s - 1.0;
    bary = vec3(-temp.z * s2, s - temp.y * s2, s - temp.x * s2);
    vec2 vtx[3];
    vtx[0] = base_id + vec2(s, s);
    vtx[1] = base_id + vec2(s, 1.0 - s);
    vtx[2] = base_id + vec2(1.0 - s, s);

    vec2 cell_uv[3];
    mat2 cell_rot[3];
    for (int i = 0; i < 3; ++i)
    {
        // the id the hashes see: wrapped into one period, the centre below keeps the unwrapped one
        vec2 id = vtx[i];
        if (period.y > 0.0)
        {
            float k = floor(id.y / period.y);
            id = vec2(mod(id.x + 0.5 * period.y * k, period.x), id.y - period.y * k);
        }
        float angle = (fsATHash12(id + vec2(7.13, 3.71)) * 2.0 - 1.0) * 3.14159265 * rotate;
        mat2 rot = mat2(cos(angle), sin(angle), -sin(angle), cos(angle));
        rot = mat2(mix(vec2(1.0, 0.0), rot[0], strength), mix(vec2(0.0, 1.0), rot[1], strength));
        // the cell vertex back from the skewed grid to texture space
        vec2 centre = vec2(vtx[i].x + 0.5 * vtx[i].y, vtx[i].y * (1.0 / 1.15470054)) / st_scale;
        cell_uv[i] = rot * (uv - centre) + centre + fsATHash32(id).xy * 4.0 * strength;
        cell_rot[i] = rot;
    }
    uv0 = cell_uv[0];
    uv1 = cell_uv[1];
    uv2 = cell_uv[2];
    rot0 = cell_rot[0];
    rot1 = cell_rot[1];
    rot2 = cell_rot[2];
}

// Fetch tex in the three cells fsHexCells worked out; ddx, ddy as for fsHexFetch
void fsHexFetchCells(sampler2D tex, vec2 ddx, vec2 ddy, vec2 uv0, vec2 uv1, vec2 uv2, mat2 rot0, mat2 rot1, mat2 rot2,
                     out vec4 c0, out vec4 c1, out vec4 c2)
{
    c0 = textureGrad(tex, uv0, rot0 * ddx, rot0 * ddy);
    c1 = textureGrad(tex, uv1, rot1 * ddx, rot1 * ddy);
    c2 = textureGrad(tex, uv2, rot2 * ddx, rot2 * ddy);
}

void fsHexFetch(sampler2D tex, vec2 uv, vec2 ddx, vec2 ddy, float strength, float rotate, vec2 st_scale, vec2 period,
                out vec4 c0, out vec4 c1, out vec4 c2, out mat2 rot0, out mat2 rot1, out mat2 rot2, out vec3 bary)
{
    vec2 uv0, uv1, uv2;
    fsHexCells(uv, strength, rotate, st_scale, period, uv0, uv1, uv2, rot0, rot1, rot2, bary);
    fsHexFetchCells(tex, ddx, ddy, uv0, uv1, uv2, rot0, rot1, rot2, c0, c1, c2);
}

// The three cells' blend weights (sum 1): the barycentric weights sharpened, steered by a value per cell (higher wins)
vec3 fsHexWeights(vec3 bary, vec3 steer)
{
    vec3 dw = mix(vec3(1.0), steer, FS_AT_HEX_CONTRAST);
    vec3 w = dw * pow(max(bary, vec3(0.0)), vec3(FS_AT_HEX_SHARPNESS));
    return w / max(w.x + w.y + w.z, 1e-6);
}
