/**
 * @file fsprecipitation.h
 * @brief Weather: the rain and snow draw pass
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

#ifndef FS_PRECIPITATION_H
#define FS_PRECIPITATION_H

class LLGLSLShader;
class LLRenderTarget;

// Draws the rain, snow or dust FSWeather asks for: one instanced draw of procedural streaks, flakes
// or motes in a world fixed 44 x 44 x 30 m box around the camera, hidden where FSShelterMap says they
// are covered (fsPrecipitationV.glsl, fsPrecipitationF.glsl, fsShelterF.glsl). The haze that fades the
// scene with distance, down to about 45 m in the heaviest snow, with the fog and dust layer thick at the
// ground, is its own pass over the opaque scene before the alpha (renderHaze, fsWhiteoutF.glsl), and the
// forward alpha shaders apply the same haze to their own surfaces (fsWeatherHazeF.glsl, uploadHazeUniforms).
class FSPrecipitation
{
public:
    // The haze over the opaque scene, into the bound HDR screen, right after the sky haze and before the blended
    // alpha (LLPipeline::renderGeomPostDeferred). Main view only, as render(). Leaves the colour mask at
    // (true, alpha_writes_after) and the blend type at alpha, as the sky haze leaves them.
    static void renderHaze(bool alpha_writes_after);
    // The haze's uniforms on a forward alpha program (prepare_alpha_shader): this frame's haze in the main view,
    // none elsewhere (probes, water reflections, HUDs, impostors, shadows). Nothing at all while the weather's
    // shaders are not loaded.
    static void uploadHazeUniforms(LLGLSLShader& shader);
    // FS_WEATHER is among the global defines (set where the shader settings are decided)
    static void setHazeCompiled(bool compiled);

    // Into the HDR scene (gPipeline.mRT->screen) after the alpha objects and the TAA resolve, before
    // bloom, exposure and tone mapping: the lightning bolts, then the drops. Returns at once unless
    // FSWeather::active(), the camera is above water, and this is the main view (not a cube snapshot,
    // reflection or shadow pass).
    static void render();

    // Under FSR the drops are drawn after it, at window size, so it neither blends them into its history nor
    // softens them: render_scene() puts the bolts into the HDR scene (where render() puts all of it), and
    // render_display() the drops and splashes into the upscaled, tone mapped image, tone mapping them itself
    // (fsPrecipitationF.glsl's FS_PRECIP_DISPLAY). The haze is in the scene already (renderHaze).
    static void render_scene();
    static void render_display(LLRenderTarget& target);

    // Weather: the northern lights' uniforms on the sky program (skyF.glsl), set where the sky draws
    // (LLDrawPoolWLSky::renderSkyHazeDeferred): their strength (0 off, in probe captures and for the environment map)
    // and their clock. Without FS_WEATHER the program has no such uniform and this sets nothing.
    static void bindNorthernLights(LLGLSLShader& shader);

    // The quad's and the lightning bolts' vertex buffers (context loss, LLPipeline::releaseGLBuffers); made again when next drawn.
    static void release();

    // The camera the main G-buffer of this display() is drawn with: its view and projection (the usual OpenGL form;
    // reverse-Z and the TAA jitter are applied where the matrices reach the GPU) and the G-buffer's size. Taken right
    // before the G-buffer (FSViewerDisplay::beginGBuffer), for every display() call, so each tile of a tiled snapshot
    // has its own.
    static void captureSceneCamera();

    // For the weather passes that read the scene's depth after the G-buffer (the haze, the drops and bolts, the
    // ground layer, the puddle mask): while it lives, the GL matrix stack and the current matrices hold the camera
    // taken above, whatever earlier passes left there. Changes nothing when they already match, outside the view the
    // camera was taken for, or when none was taken this display().
    class SceneCameraScope
    {
    public:
        explicit SceneCameraScope(const char* pass);
        ~SceneCameraScope();
        SceneCameraScope(const SceneCameraScope&) = delete;
        SceneCameraScope& operator=(const SceneCameraScope&) = delete;
    private:
        bool mSwapped = false;
        F32 mView[16];
        F32 mProj[16];
    };
};

#endif // FS_PRECIPITATION_H
