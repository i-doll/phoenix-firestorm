/**
 * @file fsshadermgr.cpp
 * @brief Firestorm additions to LLShaderMgr, see fsshadermgr.h.
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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

#include "linden_common.h"

#include "fsshadermgr.h"

#include "llshadermgr.h"
#include "llrender.h"
#include "llgl.h"
#include "lltimer.h"
#include "llstring.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <set>

// Parallel shader compile: every object compiled while a batch runs. A failed batch must delete
// them, not detach them like the shared objects of earlier phases, although they are in the object maps too.
std::vector<GLuint> sFSBatchObjects;

void fsAddGlobalShaderDefines(GLchar** extra_code_text, GLuint& extra_code_count, std::map<std::string, std::string>* defines)
{
    // Shader binary cache hardening and rigged mesh defines (ad57913d7d1)
    if (LLRender::sGBufferNormHDR)
    {
        extra_code_text[extra_code_count++] = strdup("#define GBUFFER_NORM_HDR 1\n");
    }

    // Keep the PBR punctual-light scale and safety ceiling consistent across
    // separately compiled shader objects.
    extra_code_text[extra_code_count++] = strdup("#define PUNCTUAL_LIGHT_SCALE      3.0\n");
    extra_code_text[extra_code_count++] = strdup("#define MAX_PUNCTUAL_RADIANCE     65504.0\n");

    // Skinning helpers and their consumers are compiled as separate shader
    // objects. Supply the test defines to both without changing the scope of
    // the other global defines used to load basic shader dependencies.
    // FSRenderReverseZ: the depth convention reaches every object too (fsreversez.h)
    // Weather: FS_WEATHER too, so a program's own files (the soften, light, sky, cloud and alpha programs) see it; it is
    // a global define only, which the program files would not get otherwise
    for (const char* name : { "RIGGED_LOCAL_ORIGIN", "RIGGED_DIRECT_NORMALS", "RIGGED_PRECISE_MATH", "SKIN_PRECISE", "REVERSE_Z", "FS_WEATHER", "ID_VOLUMETRIC_CLOUDS" }) // <ID:VolumetricClouds/>
    {
        auto global = LLGLSLShader::sGlobalDefines.find(name);
        if (global != LLGLSLShader::sGlobalDefines.end() && (!defines || defines->count(name) == 0))
        {
            std::string define = "#define " + global->first + " " + global->second + "\n";
            extra_code_text[extra_code_count++] = (GLchar*)strdup(define.c_str());
        }
    }
}

void fsAddFeatureShaderCode(GLchar** extra_code_text, GLuint& extra_code_count, GLenum type, std::map<std::string, std::string>* defines, const std::string& filename)
{
    // Skin SSS (FSRenderSkinSSS): avatar g-buffer writers, the rigged variants
    // (HAS_SKIN) and the system avatar (AVATAR_CLOTH is only defined for it), bias their flag by
    // 0.05 so fsSkinSSSF.glsl can find avatar pixels. GET_GBUFFER_FLAG's 0.1 tolerance still
    // matches, so every other reader is unaffected.
    // Rigged batches that are no avatar skin (an animesh's ears, tails, wings, and with FSRenderSkinBakesOnly
    // everything but Bakes on Mesh faces) take the bias back off with FS_SKIN_EXCLUDE_VALUE at 1: the
    // fs_skin_exclude uniform, set per batch (LLRenderPass::fsApplySkinExclude), or in the GPU-driven
    // programs (FS_GDD, FS_GDD_MATERIAL, FS_GDD_LEGACY) the draw record's bit their vertex shader passes on.
    if (type == GL_FRAGMENT_SHADER && LLGLSLShader::sGlobalDefines.count("FS_SKIN_SSS"))
    {
        extra_code_text[extra_code_count++] = strdup("#if defined(HAS_SKIN)\n"
                                                     "#if defined(FS_GDD) || defined(FS_GDD_MATERIAL) || defined(FS_GDD_LEGACY)\n"
                                                     "flat in float fs_gdd_skin_exclude;\n"
                                                     "#define FS_SKIN_EXCLUDE_VALUE fs_gdd_skin_exclude\n"
                                                     "#else\n"
                                                     "uniform float fs_skin_exclude;\n"
                                                     "#define FS_SKIN_EXCLUDE_VALUE fs_skin_exclude\n"
                                                     "#endif\n"
                                                     "#undef GBUFFER_FLAG_HAS_ATMOS\n#define GBUFFER_FLAG_HAS_ATMOS (0.39 - 0.05 * FS_SKIN_EXCLUDE_VALUE)\n"
                                                     "#undef GBUFFER_FLAG_HAS_PBR\n#define GBUFFER_FLAG_HAS_PBR (0.72 - 0.05 * FS_SKIN_EXCLUDE_VALUE)\n"
                                                     "#elif defined(AVATAR_CLOTH)\n"
                                                     "#undef GBUFFER_FLAG_HAS_ATMOS\n#define GBUFFER_FLAG_HAS_ATMOS 0.39\n"
                                                     "#undef GBUFFER_FLAG_HAS_PBR\n#define GBUFFER_FLAG_HAS_PBR 0.72\n"
                                                     "#endif\n");
    }
    // Backlit foliage (FSRenderFoliage): alpha masked g-buffer writers (leaves, grass) bias their
    // flag by -0.05 through FS_MASK_FLAG so softenLightF.glsl can find them. Avatars keep the
    // skin marking above. Still within GET_GBUFFER_FLAG's 0.1 tolerance for every other reader.
    // Weather: also while the weather is loaded (FS_WEATHER): the lying snow finds foliage by it too
    if (type == GL_FRAGMENT_SHADER)
    {
        if (LLGLSLShader::sGlobalDefines.count("FS_FOLIAGE") || LLGLSLShader::sGlobalDefines.count("FS_WEATHER"))
        {
            extra_code_text[extra_code_count++] = strdup("#if defined(HAS_SKIN) || defined(AVATAR_CLOTH)\n"
                                                         "#define FS_MASK_FLAG(f, masked) (f)\n"
                                                         "#else\n"
                                                         "#define FS_MASK_FLAG(f, masked) ((masked) ? (f) - 0.05 : (f))\n"
                                                         "#endif\n");
        }
        else
        {
            extra_code_text[extra_code_count++] = strdup("#define FS_MASK_FLAG(f, masked) (f)\n");
        }
    }
    // Alpha test that holds up at a distance (FSRenderAlphaCoverage): mip filtering averages a
    // leaf's alpha down below the cutoff, so trees, grass and fences thin out with distance. The
    // alpha masked G-buffer and shadow shaders multiply the alpha they compare with the cutoff by
    // FS_ALPHA_SCALE(FS_ALPHA_LOD(texture, uv)), 1 + fs_alpha_coverage per mip level below the
    // top one (Golus 2017, after Castano 2010), so the full size mip tests as before. GLSL 4 asks
    // the hardware which mip it samples; GLSL 1.50/3.30 estimates it from the derivatives,
    // allowing for 16x anisotropic filtering. Macros and one uniform only: a function defined in
    // two shader objects of one program would not link.
    if (type == GL_FRAGMENT_SHADER && LLGLSLShader::sGlobalDefines.count("FS_ALPHA_COVERAGE"))
    {
        if (!defines || defines->count("FS_ALPHA_COVERAGE") == 0)
        {
            extra_code_text[extra_code_count++] = strdup("#define FS_ALPHA_COVERAGE 1\n");
        }
        extra_code_text[extra_code_count++] = strdup("uniform float fs_alpha_coverage;\n");
        extra_code_text[extra_code_count++] = strdup("#if __VERSION__ >= 400\n"
                                                     "#define FS_ALPHA_LOD(tex, uv) textureQueryLod(tex, uv).x\n"
                                                     "#else\n"
                                                     "#define FS_ALPHA_LOD_TEXELS(t) (0.5 * log2(max(max(min(dot(dFdx(t), dFdx(t)), dot(dFdy(t), dFdy(t))), "
                                                     "max(dot(dFdx(t), dFdx(t)), dot(dFdy(t), dFdy(t))) * (1.0 / 256.0)), 1e-8)))\n"
                                                     "#define FS_ALPHA_LOD(tex, uv) FS_ALPHA_LOD_TEXELS((uv) * vec2(textureSize(tex, 0)))\n"
                                                     "#endif\n"
                                                     "#define FS_ALPHA_SCALE(lod) (1.0 + fs_alpha_coverage * max((lod), 0.0))\n");
        // FSRenderAlphaHash: the G-buffer's alpha masked shaders (not the shadow ones, whose maps are cached) also
        // multiply the alpha they test by FS_ALPHA_HASH, 1 +- fs_alpha_hash.x / 2 from interleaved gradient noise
        // (Jimenez 2014) moved every frame by fs_alpha_hash.yz: hashed alpha testing (Wyman and McGuire 2017). Only
        // the soft band at a mask's edge, whose alpha the mips and filtering left near the cutoff, is affected; with
        // TAA or FSR the frames average it into a steady edge where a hard test flickered under the jitter (thin
        // wires, fences, leaves). 0 (no TAA or FSR) is the hard test.
        extra_code_text[extra_code_count++] = strdup("uniform vec3 fs_alpha_hash;\n"
                                                     "#define FS_ALPHA_HASH (1.0 + fs_alpha_hash.x * (fract(52.9829189 * fract(dot(gl_FragCoord.xy + "
                                                     "fs_alpha_hash.yz, vec2(0.06711056, 0.00583715)))) - 0.5))\n");
    }

    // Weather: the shelter map's alpha tests sample the texture this many levels finer
    // than the map's texel asks for (fs_shelter_lod_bias, set by FSShelterMap for its pass, 0 for
    // every other one): the hardware's mip filtering averages a canopy's leaf alpha below the cutoff
    // over a 15.6 cm texel, a point sample keeps the leaves' true coverage. Before the indexed
    // diffuseLookup below, which takes it too. Only while the weather is loaded (FS_WEATHER); otherwise
    // the names are constants the compiler folds away, and the shadow programs are as before.
    if (type == GL_FRAGMENT_SHADER)
    {
        const bool weather = LLGLSLShader::sGlobalDefines.count("FS_WEATHER") > 0;
        static const char* const shelter[] = { "deferred/shadowAlphaMaskF.glsl", "deferred/treeShadowF.glsl",
                                               "deferred/pbrShadowAlphaMaskF.glsl" };
        for (const char* name : shelter)
        {
            const size_t len = strlen(name);
            if (filename.size() >= len && filename.compare(filename.size() - len, len, name) == 0 &&
                (filename.size() == len || filename[filename.size() - len - 1] == '/'))
            {
                // fs_shelter_bias_add: raised by the shader to read a texture's mean alpha (its last mip) in the pass
                extra_code_text[extra_code_count++] = weather ?
                    strdup("uniform float fs_shelter_lod_bias;\n"
                           "float fs_shelter_bias_add = 0.0;\n"
                           "#define texture(s, c) texture((s), (c), fs_shelter_lod_bias + fs_shelter_bias_add)\n") :
                    strdup("#define fs_shelter_lod_bias 0.0\n"
                           "float fs_shelter_bias_add = 0.0;\n");
                break;
            }
        }
    }

    // FSRenderTAATextureBias: the material shaders sample their textures with the TAA
    // texture LOD bias (fs_taa_lod_bias, which LLRender::syncMatrices sets: the bias while the TAA
    // jitter is on, 0 for every other pass, see fstaajitter.h). Only these files: each samples only
    // 2D textures and cube maps with texture(sampler, coord), which takes a bias in a fragment shader,
    // so every call there can take it. Before the indexed diffuseLookup below, which takes it too.
    if (type == GL_FRAGMENT_SHADER && LLGLSLShader::sGlobalDefines.count("FS_TAA_LOD_BIAS"))
    {
        static const char* const biased[] = {
            "deferred/avatarF.glsl", "deferred/bumpF.glsl", "deferred/diffuseAlphaMaskF.glsl",
            "deferred/diffuseAlphaMaskIndexedF.glsl", "deferred/diffuseAlphaMaskNoColorF.glsl", "deferred/diffuseF.glsl",
            "deferred/diffuseIndexedF.glsl", "deferred/fullbrightF.glsl", "deferred/materialF.glsl", "deferred/pbropaqueF.glsl",
            "deferred/pbralphaF.glsl", "deferred/terrainF.glsl", "deferred/treeF.glsl", "deferred/alphaF.glsl",
            "gltf/pbrmetallicroughnessF.glsl" };
        bool bias = false;
        for (const char* name : biased)
        {
            const size_t len = strlen(name);
            if (filename.size() >= len && filename.compare(filename.size() - len, len, name) == 0 &&
                (filename.size() == len || filename[filename.size() - len - 1] == '/'))
            {
                bias = true;
                break;
            }
        }
        if (bias)
        {
            extra_code_text[extra_code_count++] = strdup("uniform float fs_taa_lod_bias;\n"
                                                         "#define texture(s, c) texture((s), (c), fs_taa_lod_bias)\n");
        }
    }
}

void fsAddDiffuseLookupLod(GLchar** extra_code_text, GLuint& extra_code_count, GLenum type, S32 texture_index_channels)
{
    // FSRenderAlphaCoverage: the mip level diffuseLookup samples, for FS_ALPHA_SCALE
    if (texture_index_channels > 0 && type == GL_FRAGMENT_SHADER && LLGLSLShader::sGlobalDefines.count("FS_ALPHA_COVERAGE"))
    {
        extra_code_text[extra_code_count++] = strdup("float fsDiffuseLookupLod(vec2 texcoord)\n{\n");
        if (texture_index_channels == 1)
        {
            extra_code_text[extra_code_count++] = strdup("\treturn FS_ALPHA_LOD(tex0, texcoord);\n");
        }
        else
        {
            for (S32 i = 0; i < texture_index_channels; ++i)
            {
                std::string if_string = llformat("\t%sif (vary_texture_index == %d) { return FS_ALPHA_LOD(tex%d, texcoord); }\n", i > 0 ? "else " : "", i, i);
                extra_code_text[extra_code_count++] = strdup(if_string.c_str());
            }
            extra_code_text[extra_code_count++] = strdup("\treturn 0.0;\n");
        }
        extra_code_text[extra_code_count++] = strdup("}\n");
    }
}

void fsCheckShaderCacheSupport(bool& mShaderCacheEnabled)
{
    // Shader binary cache hardening (ad57913d7d1)
    if (mShaderCacheEnabled)
    {
        GLint num_binary_formats = 0;
        glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &num_binary_formats);
        const bool have_entry_points = glProgramParameteri && glGetProgramBinary && glProgramBinary;
        if (!have_entry_points || num_binary_formats <= 0)
        {
            LL_WARNS("ShaderMgr") << "Disabling shader binary cache: "
                                   << (have_entry_points ? "driver reports " : "required entry point missing; driver reports ")
                                   << num_binary_formats << " program binary format(s)" << LL_ENDL;
            mShaderCacheEnabled = false;
        }
    }
}

void fsAddReservedUniforms(std::vector<std::string>& mReservedUniforms)
{
    // Coloured shadows
    mReservedUniforms.push_back("coloredShadowMap0");
    mReservedUniforms.push_back("coloredShadowMap1");
    // Water fog variation
    mReservedUniforms.push_back("fs_water_fog_noise");
    mReservedUniforms.push_back("fs_water_fog_vtw0");
    mReservedUniforms.push_back("fs_water_fog_vtw1");
    mReservedUniforms.push_back("fs_water_fog_vtw2");
    // Bent normals and screen-space indirect light
    mReservedUniforms.push_back("fs_indirect_gi");
    mReservedUniforms.push_back("fs_indirect_bent");
    mReservedUniforms.push_back("fs_indirect_gi_history");
    mReservedUniforms.push_back("fs_indirect_bent_history");
    mReservedUniforms.push_back("fs_fade_hide"); // fade-in
    mReservedUniforms.push_back("fs_hero_planar"); // planar mirror view
}

// Parallel shader compile (FSPerfParallelShaderCompile)
#ifndef GL_COMPLETION_STATUS_KHR
#define GL_COMPLETION_STATUS_KHR 0x91B1
#endif

bool LLShaderMgr::fsRunBatched(const std::function<bool()>& load_phase)
{
    if (!mFSParallelRequested || !gGLManager.mHasParallelShaderCompile || mFSBatching)
    {
        return load_phase();
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_SHADER;

    gGLManager.fsSetMaxShaderCompilerThreads();

    mFSBatching = true;
    mFSBatchFailed = false;
    sFSBatchObjects.clear();
    mFSPendingObjects.clear();
    mFSPendingPrograms.clear();
    mFSBatchPrograms.clear();

    // Submit: every compile and link of the phase goes to the driver without a status query
    bool success = load_phase();

    // Resolve: nothing below adds new work to the batch
    mFSBatching = false;

    // Shared objects (loadBasicShaders) are checked in submission order. Querying one blocks
    // only until that object is done; the driver keeps compiling the rest meanwhile.
    for (GLuint object : mFSPendingObjects)
    {
        GLint compiled = GL_FALSE;
        glGetShaderiv(object, GL_COMPILE_STATUS, &compiled);
        if (compiled != GL_TRUE)
        {
            success = false;
        }
    }

    // Programs are finished in the order the driver completes them, so the main thread maps
    // uniforms of finished programs while the driver threads still link the others.
    while (!mFSPendingPrograms.empty())
    {
        bool resolved_any = false;
        for (size_t i = 0; i < mFSPendingPrograms.size();)
        {
            LLGLSLShader* shader = mFSPendingPrograms[i];
            GLint done = GL_FALSE;
            glGetProgramiv(shader->mProgramObject, GL_COMPLETION_STATUS_KHR, &done);
            if (done == GL_TRUE)
            {
                mFSPendingPrograms.erase(mFSPendingPrograms.begin() + i);
                if (!shader->fsResolveShader())
                {
                    mFSBatchFailed = true;
                }
                resolved_any = true;
            }
            else
            {
                ++i;
            }
        }

        if (!resolved_any)
        {
            // Nothing finished yet: wait on the oldest (the link status query blocks)
            LLGLSLShader* shader = mFSPendingPrograms.front();
            mFSPendingPrograms.erase(mFSPendingPrograms.begin());
            if (!shader->fsResolveShader())
            {
                mFSBatchFailed = true;
            }
        }
    }

    success = success && !mFSBatchFailed;

    if (!success)
    {
        // Put the phase back to where it started and run it the classic way, so shader level
        // fallback, optional-program handling and the error logs are exactly the original ones
        LL_WARNS("ShaderLoading") << "Parallel shader compile: a shader in this phase failed; loading the phase again without batching" << LL_ENDL;
        // unload() deletes every shader object attached to the program. The shared objects of
        // earlier phases (objects/indexedTextureV.glsl, lighting/..., the basic shaders) stay in
        // mVertexShaderObjects/mFragmentShaderObjects and are attached again by the retry, so
        // detach them first: deleting them left dead handles behind, and the retry then failed
        // to link with "No function definition found" (seen on AMD).
        std::set<GLuint> shared_objects;
        for (const auto& entry : mVertexShaderObjects)
        {
            shared_objects.insert(entry.second);
        }
        for (const auto& entry : mFragmentShaderObjects)
        {
            shared_objects.insert(entry.second);
        }
        //for (GLuint object : mFSPendingObjects)
        for (GLuint object : sFSBatchObjects) // the programs' own objects too, not only the shared ones
        {
            shared_objects.erase(object); // compiled in this phase: deleted below, compiled again
        }
        for (LLGLSLShader* shader : mFSBatchPrograms)
        {
            if (shader->mProgramObject)
            {
                GLuint attached[1024];
                GLsizei count = 0;
                glGetAttachedShaders(shader->mProgramObject, 1024, &count, attached);
                for (GLsizei i = 0; i < count; ++i)
                {
                    if (shared_objects.count(attached[i]))
                    {
                        glDetachShader(shader->mProgramObject, attached[i]);
                    }
                }
            }
        }
        for (GLuint object : mFSPendingObjects)
        {
            glDeleteShader(object);
        }
        for (LLGLSLShader* shader : mFSBatchPrograms)
        {
            shader->unload();
        }
        ++mFSBatchRetries;
        mFSPendingObjects.clear();
        mFSBatchPrograms.clear();
        sFSBatchObjects.clear();
        mFSBatchFailed = false;
        return load_phase();
    }

    mFSPendingObjects.clear();
    mFSBatchPrograms.clear();
    sFSBatchObjects.clear();
    return true;
}

void LLShaderMgr::fsAddPendingProgram(LLGLSLShader* shader)
{
    mFSPendingPrograms.push_back(shader);
}

void LLShaderMgr::fsForgetPendingProgram(LLGLSLShader* shader)
{
    mFSPendingPrograms.erase(std::remove(mFSPendingPrograms.begin(), mFSPendingPrograms.end(), shader), mFSPendingPrograms.end());
}

bool LLShaderMgr::fsResolvePendingProgram(LLGLSLShader* shader)
{
    // A program used before the end of its batch (e.g. bound to set a sampler uniform)
    fsForgetPendingProgram(shader);
    const bool batching = mFSBatching;
    mFSBatching = false;
    const bool success = shader->fsResolveShader();
    mFSBatching = batching;
    if (!success)
    {
        mFSBatchFailed = true;
    }
    return success;
}

void LLShaderMgr::fsNoteProgramCreated(LLGLSLShader* shader, bool from_cache)
{
    if (from_cache)
    {
        ++mFSProgramsCached;
    }
    else
    {
        ++mFSProgramsCompiled;
    }

    if (mFSBatching && std::find(mFSBatchPrograms.begin(), mFSBatchPrograms.end(), shader) == mFSBatchPrograms.end())
    {
        mFSBatchPrograms.push_back(shader);
    }
}

void LLShaderMgr::fsBeginLoadStats(bool parallel_requested)
{
    mFSParallelRequested = parallel_requested;
    mFSProgramsCompiled = 0;
    mFSProgramsCached = 0;
    mFSObjectsCompiled = 0;
    mFSBatchRetries = 0;
    mFSLoadStart = LLTimer::getTotalSeconds();
}

void LLShaderMgr::fsEndLoadStats()
{
    const F64 seconds = LLTimer::getTotalSeconds() - mFSLoadStart;

    // Global defines reach every program's hash, so a changed one makes every program miss the
    // binary cache. Name them, so a full recompile can be traced to the setting behind it.
    std::string changed;
    if (!mFSLastGlobalDefines.empty())
    {
        const LLGLSLShader::defines_map_t& now = LLGLSLShader::sGlobalDefines;
        for (const auto& define : now)
        {
            auto old = mFSLastGlobalDefines.find(define.first);
            if (old == mFSLastGlobalDefines.end())
            {
                changed += " +" + define.first;
            }
            else if (old->second != define.second)
            {
                changed += " " + define.first + "(" + old->second + "->" + define.second + ")";
            }
        }
        for (const auto& define : mFSLastGlobalDefines)
        {
            if (!now.count(define.first))
            {
                changed += " -" + define.first;
            }
        }
    }
    mFSLastGlobalDefines = LLGLSLShader::sGlobalDefines;

    const bool parallel = mFSParallelRequested && gGLManager.mHasParallelShaderCompile;
    LL_INFOS("ShaderLoading") << "Shader load took " << llformat("%.3f", seconds) << " s: "
        << mFSProgramsCompiled << " programs compiled, " << mFSProgramsCached << " loaded from binary cache, "
        << mFSObjectsCompiled << " shader objects compiled; parallel compile "
        << (parallel ? "on" : (mFSParallelRequested ? "unavailable" : "off"))
        << ", batch retries " << mFSBatchRetries
        << "; global defines changed:" << (changed.empty() ? std::string(" none") : changed) << LL_ENDL;
}

// LLShaderMgr::attachShaderFeatures(), hasShadows: true when the program can't be built.
bool fsAttachShadowFadeFails(LLGLSLShader* shader)
{
    // Smooth sun shadow fade: its helpers, compiled with the basic shaders while the
    // global define is set (LLViewerShaderMgr::loadBasicShaders)
    if (LLGLSLShader::sGlobalDefines.count("FS_SHADOW_EDGE_FADE") && !shader->attachFragmentObject("deferred/fsShadowFadeF.glsl"))
    {
        return true;
    }
    return false;
}

// LLShaderMgr::attachShaderFeatures(), the water fog's helpers: true when the program can't be built.
bool fsAttachFogFails(LLGLSLShader* shader)
{
    // Height fog, used by applySkyAndWaterFog and the haze pass, compiled with the
    // basic shaders while the global define is set (LLViewerShaderMgr::loadBasicShaders)
    if (LLGLSLShader::sGlobalDefines.count("FS_HEIGHT_FOG") && !shader->attachFragmentObject("deferred/fsHeightFogF.glsl"))
    {
        return true;
    }

    // FSRenderAerialPerspectiveLUT: the haze from the main view's table, used by the haze pass and
    // the forward alpha in place of applySkyAndWaterFog's haze (LLViewerShaderMgr::loadBasicShaders)
    if (LLGLSLShader::sGlobalDefines.count("FS_AERIAL_LUT") && !shader->attachFragmentObject("deferred/fsAerialPerspectiveF.glsl"))
    {
        return true;
    }

    // Weather: the haze, applied by the forward alpha shaders under FS_WEATHER (fsWeatherHazeF.glsl), while the
    // weather is loaded (LLViewerShaderMgr::loadBasicShaders)
    if (LLGLSLShader::sGlobalDefines.count("FS_WEATHER") && !shader->attachFragmentObject("deferred/fsWeatherHazeF.glsl"))
    {
        return true;
    }
    return false;
}

// LLShaderMgr::loadShaderFile(): true when the object joins the open batch, its compile status read later.
bool LLShaderMgr::fsBatchShaderObject(GLenum error, GLuint ret)
{
    // Parallel shader compile: inside a batch the compile status is read later
    // (fsRunBatched), so the driver can keep compiling while we submit more work
    if (error == GL_NO_ERROR && ret && mFSBatching)
    {
        mFSPendingObjects.push_back(ret);
        sFSBatchObjects.push_back(ret);
        return true;
    }
    return false;
}
