# Weather sounds

The rain loops and thunder clips the viewer plays in the weather (`fsweathersound.cpp`).
Field recordings from Freesound, cut, cleaned and levelled, as Ogg Vorbis.

| File | Recording | Author | Source | Licence |
|---|---|---|---|---|
| `rain-light.ogg` | Light Rain | Jeffreys2 | https://freesound.org/people/Jeffreys2/sounds/137022/ | CC0 1.0 |
| `rain-roof.ogg` | Rain Indoor Cabin (loop) | PhilllChabbb | https://freesound.org/people/PhilllChabbb/sounds/232731/ | CC0 1.0 |
| `thunder-crack-1.ogg` | Three mighty thunders in row | Nimlos | https://freesound.org/people/Nimlos/sounds/522025/ | CC0 1.0 |
| `thunder-crack-2.ogg` | Three mighty thunders in row | Nimlos | https://freesound.org/people/Nimlos/sounds/522025/ | CC0 1.0 |
| `thunder-double.ogg` | Three mighty thunders in row | Nimlos | https://freesound.org/people/Nimlos/sounds/522025/ | CC0 1.0 |
| `thunder-roll.ogg` | Three mighty thunders in row | Nimlos | https://freesound.org/people/Nimlos/sounds/522025/ | CC0 1.0 |
| `thunder-far.ogg` | Three mighty thunders in row | Nimlos | https://freesound.org/people/Nimlos/sounds/522025/ | CC0 1.0 |
| `puddle-step-1..4.ogg` | Walking through puddle | NachtmahrTV | https://freesound.org/people/NachtmahrTV/sounds/553238/ | CC0 1.0 |
| `wet-step-1..3.ogg` | Footsteps / walking on wet gravel (3 of 3) | Dominik_W | https://freesound.org/people/Dominik_W/sounds/398686/ | CC0 1.0 |
| `snow-hush.ogg` | Snowfall Ambience, City | Kinoton | https://freesound.org/people/Kinoton/sounds/719961/ | CC0 1.0 |

Every sound here is CC0 1.0. There is no heavy rain loop or snow footstep for now: the first ones were under licences
that need credit or forbid redistribution, so they were taken out. The viewer plays the light loop for heavy rain too
and the normal footstep in snow. Replacements must be CC0.

Changes: each recording was cut, cleaned and levelled. The rain loops are 48 kHz stereo and loop without a seam; the
viewer plays the light and roof loops 6.2 dB lower (a heavy loop, when one is added, should sit 6.2 dB below them). The five
thunder clips are pieces of the one recording, 48 kHz mono, with the background wind taken out and faded out at
their ends.

Footsteps and hush: the step recordings are cut into single steps at their original sample rate, mono, each from
15 ms before the step to where it dies away, with a 3 ms fade-in, a fade-out to silence (80 ms, shorter on short steps) and 30 ms of silence
after, at most 0.6 s. Puddle: 4 steps starting at 4.105, 4.755, 8.885 and 11.715 s. Wet gravel: 3 steps starting at 7.765, 26.515 and 28.215 s. Each kind is levelled with one gain (loudest step at -3 dBFS), so its steps keep their relative
loudness. The hush is 45 s of stereo taken from 33.0 s of the 180 s recording (the calmest stretch), looped without a
seam by a 1.5 s equal-power crossfade of its end into its start, normalised to a peak of -1 dBFS without limiting. All are Ogg Vorbis, quality 5.
