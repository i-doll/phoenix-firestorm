// High quality lens flare (FSRenderLensFlareHQ): keep the strongest of the lights the pick pass
// found, one per column of an 8 x 2 target (the same layout as the pick target). A light that only
// just makes the cut fades by how far it is ahead of the first one left out, so two lights of
// about the same strength trading places do not pop their flares on and off.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D diffuseRect;  // the pick target, 32 x 2

const int PICKS = 32;
const int KEEP = 8;

void main()
{
    int k = int(gl_FragCoord.x);
    int row = int(gl_FragCoord.y);

    float energy[PICKS];
    vec2 place[PICKS];
    for (int i = 0; i < PICKS; ++i)
    {
        vec4 pick = texelFetch(diffuseRect, ivec2(i, 0), 0);
        energy[i] = pick.z;
        place[i] = pick.xy;
    }
    // One light once: a lamp on a tile corner was every touching tile's peak, and the refinement (which may cross
    // into the next tile) placed them all on the same texel, so it took up to four of the eight slots and its flare
    // was drawn four times over. The strongest keeps it, ties to the lower index.
    for (int i = 0; i < PICKS; ++i)
    {
        for (int j = 0; j < PICKS; ++j)
        {
            if (j != i && energy[j] > 0.0 && (energy[j] > energy[i] || (energy[j] == energy[i] && j < i)) &&
                all(lessThan(abs(place[j] - place[i]), vec2(1e-4))))
            {
                energy[i] = 0.0;
            }
        }
    }

    // The rank of every pick (ties go to the lower index), the one ranked k and the first left out
    int chosen = -1;
    float first_out = 0.0;
    for (int i = 0; i < PICKS; ++i)
    {
        int rank = 0;
        for (int j = 0; j < PICKS; ++j)
        {
            rank += (energy[j] > energy[i] || (energy[j] == energy[i] && j < i)) ? 1 : 0;
        }
        if (rank == k)
        {
            chosen = i;
        }
        if (rank == KEEP)
        {
            first_out = energy[i];
        }
    }

    vec4 result = vec4(0.0);
    if (chosen >= 0 && energy[chosen] > 0.0)
    {
        result = texelFetch(diffuseRect, ivec2(chosen, row), 0);
        if (row == 0)
        {
            // Eased only at the cutoff: the last kept fades as the first left out closes on it, so they trade places
            // without a pop. Each rank above it is a full step clear: with nine equal lights every kept one's lead
            // was 0 and all eight vanished.
            float lead = (energy[chosen] - first_out) / max(0.5 * energy[chosen], 1e-6) + float(KEEP - 1 - k);
            result.z *= clamp(lead, 0.0, 1.0);
        }
    }
    frag_color = result;
}
