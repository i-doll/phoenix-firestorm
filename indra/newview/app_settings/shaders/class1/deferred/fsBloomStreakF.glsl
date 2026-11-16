// Anamorphic streaks: a horizontal blur of the bloom's bright pass, run four times with a
// growing step (1, 3, 9 and 27 texels) so a bright point becomes a long, thin, tapering line, as
// the flare of an anamorphic cinema lens. The last run (step 0) adds the result, tinted, into
// the summed bloom, which the tonemap pass then adds to the scene.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

in vec2 vary_fragcoord;

uniform sampler2D diffuseRect;  // the bright pass, or the previous streak pass
uniform vec2 src_texel;         // one texel of diffuseRect
uniform float streak_step;      // tap spacing in texels, 0 for the final add
uniform vec3 streak_gain;       // tint times strength

void main()
{
    vec2 tc = vary_fragcoord.xy;

    // The final add (step 0): the nine taps below would all read this one place, and their
    // normalised sum is that one sample. A uniform branch, the same for every pixel.
    if (streak_step <= 0.0)
    {
        frag_color = vec4(texture(diffuseRect, tc).rgb * streak_gain, 1.0);
        return;
    }

    vec2 step_tc = vec2(streak_step * src_texel.x, 0.0);

    // Nine taps whose weight falls off with distance in texels, not in taps: with a per-tap
    // falloff the wide runs weigh their outer taps almost as much as the centre, which leaves
    // the streak in flat steps that end abruptly. Normalised, so each run only spreads.
    vec3 c = vec3(0.0);
    float total = 0.0;
    for (int k = -4; k <= 4; ++k)
    {
        float w = pow(0.97, streak_step * abs(float(k)));
        c += texture(diffuseRect, tc + step_tc * float(k)).rgb * w;
        total += w;
    }

    frag_color = vec4(c / total * streak_gain, 1.0);
}
