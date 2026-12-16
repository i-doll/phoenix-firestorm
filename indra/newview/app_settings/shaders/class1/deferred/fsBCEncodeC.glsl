/**
 * @file fsBCEncodeC.glsl
 * @brief FSRenderTextureCompress: one mip level of a texture encoded as BC1, BC3, BC5 or BC7 blocks, one thread a block.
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

// fstexturecompress.cpp builds this once a format:
//   BC1 (an RG32UI texel a block), BC3 (FS_BC_ALPHA, RGBA32UI: the BC4 alpha block, then the colour block),
//   BC5 (FS_BC_RG, RGBA32UI: two BC4 blocks), BC7 (FS_BC_BC7, RGBA32UI, opaque: metallic-roughness maps,
//   and PBR normal maps under FSRenderSpecularAA).
// The result is copied block for texel into the BC texture (glCopyImageSubData).
// Colour (BC1, BC3): the line the block's 16 colours lie along is their principal axis (power iteration on the
// covariance), its ends the colours' extremes along it; then up to two least squares passes move the ends to where
// the chosen palette entries fit the colours best (as squish's and stb_dxt's high quality modes). Quantized to 565
// each time and kept only while the error falls.
// BC7: the better of mode 6 (one line through all three channels, 16 levels, 7 bits and a p-bit an end) and mode 5
// rotated for the channel whose removal leaves the other two closest to a line (that channel on its own 8-bit line,
// the other two on a 7-bit line, 4 levels each), both fitted the same way. The rotations keep a channel that varies unlike the others (metallic
// edges over a roughness gradient) from pulling the shared line away from them.
// Alpha and BC5's channels: the block's minimum and maximum, the eight value mode.

layout(local_size_x = 8, local_size_y = 8) in;

uniform sampler2D fs_bc_src;
uniform int fs_bc_level;            // the level of fs_bc_src read
uniform ivec2 fs_bc_size;           // its size in texels
uniform int fs_bc_srgb;             // 1: fs_bc_src is sRGB, so texelFetch linearized it: back to the stored values
uniform ivec2 fs_bc_offset;         // where this level's blocks go in fs_bc_dst (a mip atlas)

#if FS_BC_ALPHA || FS_BC_RG || FS_BC_BC7
layout(rgba32ui) writeonly uniform uimage2D fs_bc_dst;
#else
layout(rg32ui) writeonly uniform uimage2D fs_bc_dst;
#endif

vec4 gTexel[16];    // the block, as stored (0..1)
vec3 gC[16];        // the colours the line fitters work on
vec3 gMean;         // principal_ends' last mean and axis (0: one colour)
vec3 gAxis;

vec3 to_srgb(vec3 c)
{
    c = clamp(c, 0.0, 1.0);
    return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
}

// One BC4 block (eight value mode, its ends the block's minimum and maximum): the 64 bits as two words
uvec2 bc4_block(float v[16])
{
    float lo = 1.0;
    float hi = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        lo = min(lo, v[i]);
        hi = max(hi, v[i]);
    }
    uint a0 = uint(round(hi * 255.0));
    uint a1 = uint(round(lo * 255.0));
    uint idx_lo = 0u;   // index bits 0..31 of the 48
    uint idx_hi = 0u;   // 32..47
    if (a0 > a1)
    {
        float f0 = float(a0) / 255.0;
        float f1 = float(a1) / 255.0;
        for (int i = 0; i < 16; ++i)
        {
            // 0..7 from the minimum to the maximum; the eight value mode's order: 0 is a0, 1 is a1, then a0 to a1
            int t = int(round(clamp((v[i] - f1) / (f0 - f1), 0.0, 1.0) * 7.0));
            uint idx = t == 7 ? 0u : (t == 0 ? 1u : uint(8 - t));
            int bit = 3 * i;
            if (bit < 32)
            {
                idx_lo |= idx << bit;
                if (bit > 29)
                {
                    idx_hi |= idx >> (32 - bit);
                }
            }
            else
            {
                idx_hi |= idx << (bit - 32);
            }
        }
    }
    return uvec2(a0 | (a1 << 8) | (idx_lo << 16), (idx_lo >> 16) | (idx_hi << 16));
}

// The ends of the line through gC: its principal axis through the mean, out to the colours' extremes along it
void principal_ends(out vec3 e0, out vec3 e1)
{
    vec3 mean = vec3(0.0);
    for (int i = 0; i < 16; ++i)
    {
        mean += gC[i];
    }
    mean *= 1.0 / 16.0;
    float xx = 0.0, xy = 0.0, xz = 0.0, yy = 0.0, yz = 0.0, zz = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        vec3 d = gC[i] - mean;
        xx += d.x * d.x;
        xy += d.x * d.y;
        xz += d.x * d.z;
        yy += d.y * d.y;
        yz += d.y * d.z;
        zz += d.z * d.z;
    }
    mat3 cov = mat3(xx, xy, xz, xy, yy, yz, xz, yz, zz);
    // start from the covariance's longest row: already pointing along the colours' spread. Not the row of the most
    // varying channel: a channel varying on its own (red ramp, green and blue moving together) has no covariance
    // with the others, and an axis started on it stays on it however often it is multiplied, though the pair
    // together varies more
    vec3 r0 = vec3(xx, xy, xz);
    vec3 r1 = vec3(xy, yy, yz);
    vec3 r2 = vec3(xz, yz, zz);
    float l0 = dot(r0, r0);
    float l1 = dot(r1, r1);
    float l2 = dot(r2, r2);
    vec3 axis = l0 >= l1 && l0 >= l2 ? r0 : (l1 >= l2 ? r1 : r2);
    gMean = mean;
    gAxis = vec3(0.0);
    if (dot(axis, axis) < 1e-14)
    {
        e0 = mean;      // one colour
        e1 = mean;
        return;
    }
    for (int k = 0; k < 8; ++k)
    {
        axis = cov * axis;
        float m = max(max(abs(axis.x), abs(axis.y)), abs(axis.z));
        if (m < 1e-20)
        {
            break;
        }
        axis /= m;
    }
    axis = normalize(axis);
    gAxis = axis;
    float tmin = 1e9;
    float tmax = -1e9;
    for (int i = 0; i < 16; ++i)
    {
        float t = dot(gC[i] - mean, axis);
        tmin = min(tmin, t);
        tmax = max(tmax, t);
    }
    e0 = clamp(mean + axis * tmax, 0.0, 1.0);
    e1 = clamp(mean + axis * tmin, 0.0, 1.0);
}

// Least squares ends for gC, given each colour's place on the line (beta: 0 at e0, 1 at e1). False: no single
// answer (all on one end).
bool fit_ends(float beta[16], out vec3 e0, out vec3 e1)
{
    float aa = 0.0, ab = 0.0, bb = 0.0;
    vec3 ax = vec3(0.0);
    vec3 bx = vec3(0.0);
    for (int i = 0; i < 16; ++i)
    {
        float a = 1.0 - beta[i];
        float b = beta[i];
        aa += a * a;
        ab += a * b;
        bb += b * b;
        ax += a * gC[i];
        bx += b * gC[i];
    }
    float det = aa * bb - ab * ab;
    if (abs(det) < 1e-6)
    {
        e0 = vec3(0.0);
        e1 = vec3(0.0);
        return false;
    }
    e0 = clamp((bb * ax - ab * bx) / det, 0.0, 1.0);
    e1 = clamp((aa * bx - ab * ax) / det, 0.0, 1.0);
    return true;
}

#if FS_BC_BC7

// BC7's weights (of 64): 4 levels 0, 21, 43, 64; 16 levels 0, 4, 9, 13, ... 60, 64 (both exactly these roundings)
int weight4(int k)
{
    return (k * 64 + 1) / 3;
}

int weight16(int k)
{
    return (k * 64 + 7) / 15;
}

// BC7's palette entry: ends as 8-bit values, weight of 64
vec3 interp3(ivec3 e0, ivec3 e1, int w)
{
    return vec3(((64 - w) * e0 + w * e1 + 32) >> 6) / 255.0;
}

// mode 6's end: 7 bits a channel and a p-bit shared by them, as the 8-bit value they decode to
ivec3 quant_p(vec3 v)
{
    ivec3 best = ivec3(0);
    float best_err = 1e9;
    for (int p = 0; p < 2; ++p)
    {
        ivec3 q = clamp(ivec3(round((v * 255.0 - float(p)) * 0.5)), ivec3(0), ivec3(127));
        ivec3 e = q * 2 + p;
        vec3 d = vec3(e) / 255.0 - v;
        float err = dot(d, d);
        if (err < best_err)
        {
            best_err = err;
            best = e;
        }
    }
    return best;
}

// mode 5's colour end: 7 bits a channel, expanded by repeating the top bit
ivec3 quant_7(vec3 v)
{
    ivec3 q = clamp(ivec3(round(v * 127.0)), ivec3(0), ivec3(127));
    return (q << 1) | (q >> 6);
}

// Index i of 16 four-bit indices packed in two words
uint idx16(uvec2 p, int i)
{
    return (i < 8 ? p.x >> (4 * i) : p.y >> (4 * (i - 8))) & 15u;
}

// Each colour of gC to its nearest of the 16 palette entries (found from its place along the line, then checked
// against its neighbours: the weights are near even): the error, the indices packed
float assign16(ivec3 e0, ivec3 e1, out uvec2 idx)
{
    vec3 p0 = vec3(e0) / 255.0;
    vec3 d = vec3(e1 - e0) / 255.0;
    float dd = dot(d, d);
    float scale = dd > 1e-12 ? 15.0 / dd : 0.0;
    idx = uvec2(0u);
    float err = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        int k = int(round(clamp(dot(gC[i] - p0, d) * scale, 0.0, 15.0)));
        float best = 1e9;
        uint bi = 0u;
        for (int j = -1; j <= 1; ++j)
        {
            int kk = clamp(k + j, 0, 15);
            vec3 diff = gC[i] - interp3(e0, e1, weight16(kk));
            float e = dot(diff, diff);
            if (e < best)
            {
                best = e;
                bi = uint(kk);
            }
        }
        if (i < 8)
        {
            idx.x |= bi << (4 * i);
        }
        else
        {
            idx.y |= bi << (4 * (i - 8));
        }
        err += best;
    }
    return err;
}

// Each colour of gC to its nearest of the 4 palette entries: the error, the indices packed two bits each
float assign4(ivec3 e0, ivec3 e1, out uint idx)
{
    vec3 pal[4];
    for (int k = 0; k < 4; ++k)
    {
        pal[k] = interp3(e0, e1, weight4(k));
    }
    idx = 0u;
    float err = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        float best = 1e9;
        uint bi = 0u;
        for (int k = 0; k < 4; ++k)
        {
            vec3 diff = gC[i] - pal[k];
            float e = dot(diff, diff);
            if (e < best)
            {
                best = e;
                bi = uint(k);
            }
        }
        idx |= bi << (2 * i);
        err += best;
    }
    return err;
}

// mode 6's line through gC: fitted, refined twice
float fit_line16(out ivec3 E0, out ivec3 E1, out uvec2 idx)
{
    vec3 a;
    vec3 b;
    principal_ends(a, b);
    float best = 1e9;
    E0 = ivec3(0);
    E1 = ivec3(0);
    idx = uvec2(0u);
    for (int it = 0; it < 3; ++it)
    {
        ivec3 q0 = quant_p(a);
        ivec3 q1 = quant_p(b);
        uvec2 ti;
        float err = assign16(q0, q1, ti);
        if (err >= best)
        {
            break;
        }
        best = err;
        E0 = q0;
        E1 = q1;
        idx = ti;
        if (it == 2)
        {
            break;
        }
        float beta[16];
        for (int i = 0; i < 16; ++i)
        {
            beta[i] = float(weight16(int(idx16(ti, i)))) / 64.0;
        }
        if (!fit_ends(beta, a, b))
        {
            break;
        }
    }
    return best;
}

// mode 5's colour line through gC: fitted, refined twice
float fit_line4(out ivec3 E0, out ivec3 E1, out uint idx)
{
    vec3 a;
    vec3 b;
    principal_ends(a, b);
    float best = 1e9;
    E0 = ivec3(0);
    E1 = ivec3(0);
    idx = 0u;
    for (int it = 0; it < 3; ++it)
    {
        ivec3 q0 = quant_7(a);
        ivec3 q1 = quant_7(b);
        uint ti;
        float err = assign4(q0, q1, ti);
        if (err >= best)
        {
            break;
        }
        best = err;
        E0 = q0;
        E1 = q1;
        idx = ti;
        if (it == 2)
        {
            break;
        }
        float beta[16];
        for (int i = 0; i < 16; ++i)
        {
            beta[i] = float(weight4(int((ti >> (2 * i)) & 3u))) / 64.0;
        }
        if (!fit_ends(beta, a, b))
        {
            break;
        }
    }
    return best;
}

// mode 5's lone channel: 8-bit ends, 4 levels; from the minimum and maximum, refined twice
float fit_scalar(float s[16], out int A0, out int A1, out uint idx)
{
    float lo = 1.0;
    float hi = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        lo = min(lo, s[i]);
        hi = max(hi, s[i]);
    }
    float a = hi;
    float b = lo;
    float best = 1e9;
    A0 = 0;
    A1 = 0;
    idx = 0u;
    for (int it = 0; it < 3; ++it)
    {
        int q0 = clamp(int(round(a * 255.0)), 0, 255);
        int q1 = clamp(int(round(b * 255.0)), 0, 255);
        float pal[4];
        for (int k = 0; k < 4; ++k)
        {
            pal[k] = float(((64 - weight4(k)) * q0 + weight4(k) * q1 + 32) >> 6) / 255.0;
        }
        uint ti = 0u;
        float err = 0.0;
        for (int i = 0; i < 16; ++i)
        {
            float bd = 1e9;
            uint bi = 0u;
            for (int k = 0; k < 4; ++k)
            {
                float d = s[i] - pal[k];
                if (d * d < bd)
                {
                    bd = d * d;
                    bi = uint(k);
                }
            }
            ti |= bi << (2 * i);
            err += bd;
        }
        if (err >= best)
        {
            break;
        }
        best = err;
        A0 = q0;
        A1 = q1;
        idx = ti;
        if (it == 2)
        {
            break;
        }
        float aa = 0.0, ab = 0.0, bb = 0.0, ax = 0.0, bx = 0.0;
        for (int i = 0; i < 16; ++i)
        {
            float wb = float(weight4(int((ti >> (2 * i)) & 3u))) / 64.0;
            float wa = 1.0 - wb;
            aa += wa * wa;
            ab += wa * wb;
            bb += wb * wb;
            ax += wa * s[i];
            bx += wb * s[i];
        }
        float det = aa * bb - ab * ab;
        if (abs(det) < 1e-6)
        {
            break;
        }
        a = clamp((bb * ax - ab * bx) / det, 0.0, 1.0);
        b = clamp((aa * bx - ab * ax) / det, 0.0, 1.0);
    }
    return best;
}

// n bits of v into the 128 at pos (n at most 8 here)
void put_bits(inout uvec4 blk, inout int pos, uint v, int n)
{
    v &= (1u << n) - 1u;
    int w = pos >> 5;
    int s = pos & 31;
    blk[w] |= v << s;
    if (s + n > 32)
    {
        blk[w + 1] |= v >> (32 - s);
    }
    pos += n;
}

uvec4 encode_mode6(out float err)
{
    ivec3 e0;
    ivec3 e1;
    uvec2 idx;
    err = fit_line16(e0, e1, idx);
    // the first index's top bit is implied 0: ends swapped and indices mirrored (15 - i) if it isn't (the weights
    // are symmetric)
    if ((idx.x & 8u) != 0u)
    {
        ivec3 t = e0; e0 = e1; e1 = t;
        idx = ~idx;
    }
    uvec4 blk = uvec4(0u);
    int pos = 0;
    put_bits(blk, pos, 1u << 6, 7);    // mode 6
    for (int c = 0; c < 3; ++c)
    {
        put_bits(blk, pos, uint(e0[c] >> 1), 7);
        put_bits(blk, pos, uint(e1[c] >> 1), 7);
    }
    put_bits(blk, pos, 127u, 7);        // alpha: opaque (254 or 255 with the p-bit; glTF gives it no use)
    put_bits(blk, pos, 127u, 7);
    put_bits(blk, pos, uint(e0.r & 1), 1);  // p-bits: the same in every channel of an end, as quant_p chose them
    put_bits(blk, pos, uint(e1.r & 1), 1);
    put_bits(blk, pos, idx16(idx, 0), 3);
    for (int i = 1; i < 16; ++i)
    {
        put_bits(blk, pos, idx16(idx, i), 4);
    }
    return blk;
}

// mode 5 with channel ch (0..2) on its own line: rotation ch + 1 swaps it back with alpha after decoding
uvec4 encode_mode5(int ch, out float err)
{
    float s[16];
    for (int i = 0; i < 16; ++i)
    {
        vec3 c = gTexel[i].rgb;
        s[i] = c[ch];
        c[ch] = 1.0;            // decodes as the alpha: opaque
        gC[i] = c;
    }
    ivec3 e0;
    ivec3 e1;
    uint ci;
    err = fit_line4(e0, e1, ci);
    int a0;
    int a1;
    uint ai;
    err += fit_scalar(s, a0, a1, ai);
    if ((ci & 2u) != 0u)
    {
        ivec3 t = e0; e0 = e1; e1 = t;
        ci = ~ci;               // 3 - i throughout
    }
    if ((ai & 2u) != 0u)
    {
        int t = a0; a0 = a1; a1 = t;
        ai = ~ai;
    }
    uvec4 blk = uvec4(0u);
    int pos = 0;
    put_bits(blk, pos, 1u << 5, 6);    // mode 5
    put_bits(blk, pos, uint(ch + 1), 2);
    for (int c = 0; c < 3; ++c)
    {
        put_bits(blk, pos, uint(e0[c] >> 1), 7);
        put_bits(blk, pos, uint(e1[c] >> 1), 7);
    }
    put_bits(blk, pos, uint(a0), 8);
    put_bits(blk, pos, uint(a1), 8);
    put_bits(blk, pos, ci, 1);
    for (int i = 1; i < 16; ++i)
    {
        put_bits(blk, pos, ci >> (2 * i), 2);
    }
    put_bits(blk, pos, ai, 1);
    for (int i = 1; i < 16; ++i)
    {
        put_bits(blk, pos, ai >> (2 * i), 2);
    }
    return blk;
}

#else

uint pack565(vec3 c)
{
    uvec3 q = uvec3(round(clamp(c, 0.0, 1.0) * vec3(31.0, 63.0, 31.0)));
    return (q.r << 11) | (q.g << 5) | q.b;
}

vec3 unpack565(uint v)
{
    return vec3(float((v >> 11) & 31u) / 31.0, float((v >> 5) & 63u) / 63.0, float(v & 31u) / 31.0);
}

// A four colour BC1 block from two ends: the error, the block in blk
float bc1_try(vec3 a, vec3 b, out uvec2 blk)
{
    uint c0 = pack565(a);
    uint c1 = pack565(b);
    if (c0 < c1)
    {
        uint t = c0; c0 = c1; c1 = t;
    }
    vec3 p0 = unpack565(c0);
    vec3 p1 = unpack565(c1);
    // equal ends: every entry the one colour, so index 0 throughout (the decoder's three colour mode otherwise)
    vec3 pal[4] = c0 == c1 ? vec3[4](p0, p0, p0, p0) : vec3[4](p0, p1, (2.0 * p0 + p1) / 3.0, (p0 + 2.0 * p1) / 3.0);
    uint indices = 0u;
    float err = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        float best = 1e9;
        uint idx = 0u;
        for (int k = 0; k < 4; ++k)
        {
            vec3 d = gC[i] - pal[k];
            float e = dot(d, d);
            if (e < best)
            {
                best = e;
                idx = uint(k);
            }
        }
        indices |= idx << (2 * i);
        err += best;
    }
    blk = uvec2(c0 | (c1 << 16), indices);
    return err;
}

uvec2 encode_bc1()
{
    vec3 a;
    vec3 b;
    principal_ends(a, b);
    uvec2 best;
    float best_err = bc1_try(a, b, best);
    for (int it = 0; it < 2; ++it)
    {
        // palette entries 0..3 sit at 0, 1, 1/3 and 2/3 of the way from the first end to the second
        float beta[16];
        for (int i = 0; i < 16; ++i)
        {
            uint k = (best.y >> (2 * i)) & 3u;
            beta[i] = k == 0u ? 0.0 : (k == 1u ? 1.0 : (k == 2u ? 1.0 / 3.0 : 2.0 / 3.0));
        }
        if (!fit_ends(beta, a, b))
        {
            break;
        }
        uvec2 blk;
        float err = bc1_try(a, b, blk);
        if (err >= best_err)
        {
            break;
        }
        best_err = err;
        best = blk;
    }
    return best;
}

#endif

void main()
{
    ivec2 block = ivec2(gl_GlobalInvocationID.xy);
    ivec2 blocks = (fs_bc_size + 3) / 4;
    if (block.x >= blocks.x || block.y >= blocks.y)
    {
        return;
    }

    for (int i = 0; i < 16; ++i)
    {
        ivec2 p = min(block * 4 + ivec2(i & 3, i >> 2), fs_bc_size - 1);
        vec4 t = texelFetch(fs_bc_src, p, fs_bc_level);
        if (fs_bc_srgb != 0)
        {
            t.rgb = to_srgb(t.rgb);
        }
        t = clamp(t, 0.0, 1.0);
        gTexel[i] = t;
        gC[i] = t.rgb;
    }

#if FS_BC_RG
    // BC5 for tangent space normal maps: x and y each as its own BC4 block; z is rebuilt where they are sampled
    float rv[16];
    float gv[16];
    for (int i = 0; i < 16; ++i)
    {
        rv[i] = gTexel[i].r;
        gv[i] = gTexel[i].g;
    }
    imageStore(fs_bc_dst, block + fs_bc_offset, uvec4(bc4_block(rv), bc4_block(gv)));
#elif FS_BC_BC7
    float err;
    uvec4 best = encode_mode6(err);
    // mode 5 with the channel whose removal leaves the two others closest to a line on their own: the pair shares
    // indices, the lone channel has its own. Each pair's error off its best line is the smaller eigenvalue of its
    // 2 x 2 covariance. Picking the channel furthest off mode 6's line chose wrong where one channel varied alone
    // and pulled that line onto itself (a roughness ramp beside occlusion and metallic that move together).
    float cxx = 0.0, cxy = 0.0, cxz = 0.0, cyy = 0.0, cyz = 0.0, czz = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        vec3 d = gTexel[i].rgb - gMean;
        cxx += d.x * d.x;
        cxy += d.x * d.y;
        cxz += d.x * d.z;
        cyy += d.y * d.y;
        cyz += d.y * d.z;
        czz += d.z * d.z;
    }
    // pair (g, b) for red alone, (r, b) for green, (r, g) for blue
    vec3 pa = vec3(cyy, cxx, cxx);
    vec3 pc = vec3(czz, czz, cyy);
    vec3 pb = vec3(cyz, cxz, cxy);
    vec3 pair_err = 0.5 * (pa + pc) - sqrt(0.25 * (pa - pc) * (pa - pc) + pb * pb);
    int ch = pair_err.r <= pair_err.g && pair_err.r <= pair_err.b ? 0 : (pair_err.g <= pair_err.b ? 1 : 2);
    float e5;
    uvec4 blk = encode_mode5(ch, e5);
    if (e5 < err)
    {
        best = blk;
    }
    imageStore(fs_bc_dst, block + fs_bc_offset, best);
#else
    uvec2 color_block = encode_bc1();
#if FS_BC_ALPHA
    float av[16];
    for (int i = 0; i < 16; ++i)
    {
        av[i] = gTexel[i].a;
    }
    imageStore(fs_bc_dst, block + fs_bc_offset, uvec4(bc4_block(av), color_block));
#else
    imageStore(fs_bc_dst, block + fs_bc_offset, uvec4(color_block, 0u, 0u));
#endif
#endif
}
