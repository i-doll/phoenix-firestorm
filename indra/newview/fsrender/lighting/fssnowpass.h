/**
 * @file fssnowpass.h
 * @brief Weather: the rain's and the lying cover's material change, worked out once per pixel before the lighting
 *
 * $LicenseInfo:firstyear=2026:license=fsviewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, Trish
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

#ifndef FS_SNOWPASS_H
#define FS_SNOWPASS_H

#include "llrendertarget.h"
#include "llsingleton.h"

class LLGLSLShader;
class LLVertexBuffer;

// The weather's material change, one full-screen draw (fsSnowPassF.glsl) at the start of each lighting pass
// (LLPipeline::renderDeferredLighting: the main view, reflection probe faces with the cheap cover, mirrors), over the
// G-buffer as drawn (deep snow included): the rain's wetness, puddles and ripple rings, and the lying snow or sand. It
// reads the G-buffer and writes a compact layer of its own (fsWeatherLayerF.glsl), so the G-buffer itself is never
// changed (no feedback loop, and screen-space reflections and the rest still read it bare):
//   0 (RGBA8):  rgb the cover's colour (linear), a its roughness
//   1 (RGBA16): xy the changed normal (octahedral), z the cover and the puddle, w the wetness and the ripple crest
// 12 bytes a pixel, about 100 MB at 4K (a covered copy of the G-buffer took about 230 MB). Target 1 is cleared to 0 and
// the pass writes only pixels the weather changes (never the sky), so a dry, bare pixel reads as unchanged.
// The sun pass (softenLightF.glsl) and every local light pass read it after their G-buffer read (fs_wx_fetch,
// fs_weather_gbuffer), so the sun and every lamp light the same wet, puddled or covered surface. With screen-space
// reflections on, the main view's pass is drawn just before their trace instead (renderBeforeSSR), which reads it too.
// One layer per G-buffer drawn into (main view, probe faces, mirrors), sized as it is. Nothing is drawn or allocated
// while the ground is dry and bare.
class FSSnowPass : public LLSingleton<FSSnowPass>
{
    LLSINGLETON_EMPTY_CTOR(FSSnowPass);

public:
    // The pass over gPipeline.mRT's G-buffer, before the sun pass. Not drawn (dry and bare, no program, a failed
    // allocation): the sun and light passes show no weather on the ground this lighting pass.
    void render(LLVertexBuffer* screen_tri);
    // The same pass drawn early, just before the screen-space reflections are traced (LLPipeline::renderSSRTrace), so
    // the trace reads the layer too and puddles reflect the scene along their own normal and roughness. The lighting
    // pass's render() this frame then keeps this layer instead of drawing it again.
    void renderBeforeSSR(LLVertexBuffer* screen_tri);
    // The same, unless it was drawn already this frame for this G-buffer: before FSVRS::prepareLighting, whose tile check
    // (FSRenderVRSLighting) splits coarse blocks where the layer changes. render() later this pass keeps it.
    void renderEarly(LLVertexBuffer* screen_tri);
    // The sun pass: the layer on unit and unit + 1 (fs_wx_layer_c, fs_wx_layer_m) and fs_wx_on 1; false when the pass
    // did not draw this lighting pass (then nothing is bound: see unbindLayer)
    bool bindLayer(LLGLSLShader& shader, S32 unit);
    // No layer: fs_wx_on 0 and both samplers on unit (a 2D sampler's, so no unit holds two sampler types)
    static void unbindLayer(LLGLSLShader& shader, S32 unit);
    // A local light pass, after bindDeferredShader: the layer on the units past the program's own and the clustered
    // and projector lights' extra ones; fs_wx_on 0 when not drawn or no unit is left
    void bindLight(LLGLSLShader& shader);
    // After the local lights: this lighting pass's layer done
    void endLighting();
    // The GL objects (dry and bare, context loss); allocated when next drawn
    void release();

private:
    struct Slot
    {
        const LLRenderTarget* mKey = nullptr; // the G-buffer this layer goes with
        LLRenderTarget mLayer;                // attachment 0 the colour, 1 the rest
        // the size this slot's allocation failed at (0 x 0: none): not tried again for this G-buffer until its size
        // changes, so a short video memory does not allocate and free the layer every frame
        U32 mFailedWidth = 0;
        U32 mFailedHeight = 0;
    };
    Slot* slotFor(const LLRenderTarget& gbuffer);

    static constexpr U32 SLOTS = 3;
    // Frames in a row the pass ran with nothing to draw (no roof map, the snow memory not ready) before the layers
    // are released: they come back the first frame something draws
    static constexpr U32 IDLE_RELEASE_FRAMES = 120;
    Slot mSlots[SLOTS];
    Slot* mActive = nullptr;         // drawn for this lighting pass
    const LLRenderTarget* mEarlyKey = nullptr; // renderBeforeSSR drew for this G-buffer ...
    U32 mEarlyFrame = 0;                       // ... in this frame
    U32 mIdleFrames = 0;             // passes in a row with nothing to draw, see IDLE_RELEASE_FRAMES
    bool mAllocated = false;
};

#endif // FS_SNOWPASS_H
