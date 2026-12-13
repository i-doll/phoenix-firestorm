/**
 * @file llshadermgr.cpp
 * @brief Shader manager implementation.
 *
 * $LicenseInfo:firstyear=2005&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */

#include "linden_common.h"
#include "llshadermgr.h"
#include "llrender.h"
#include "llfile.h"
#include "lldir.h"
#include "llsdutil.h"
#include "llsdserialize.h"
#include "hbxxh.h"

#if LL_DARWIN
#include "OpenGL/OpenGL.h"
#endif

// Lots of STL stuff in here, using namespace std to keep things more readable
using std::vector;
using std::pair;
using std::make_pair;
using std::string;

LLShaderMgr * LLShaderMgr::sInstance = NULL;

LLShaderMgr::LLShaderMgr()
{
}


LLShaderMgr::~LLShaderMgr()
{
}

// static
LLShaderMgr * LLShaderMgr::instance()
{
    if(NULL == sInstance)
    {
        LL_ERRS("Shaders") << "LLShaderMgr should already have been instantiated by the application!" << LL_ENDL;
    }

    return sInstance;
}

bool LLShaderMgr::attachShaderFeatures(LLGLSLShader * shader)
{
    llassert_always(shader != NULL);
    LLShaderFeatures *features = & shader->mFeatures;

    if (features->attachNothing)
    {
        return true;
    }
    //////////////////////////////////////
    // Attach Vertex Shader Features First
    //////////////////////////////////////

    // NOTE order of shader object attaching is VERY IMPORTANT!!!
    if (features->calculatesAtmospherics || features->hasGamma || features->isDeferred)
    {
        if (!shader->attachVertexObject("windlight/atmosphericsVarsV.glsl"))
        {
            return false;
        }
    }

    if (features->calculatesLighting || features->calculatesAtmospherics)
    {
        if (!shader->attachVertexObject("windlight/atmosphericsHelpersV.glsl"))
        {
            return false;
        }
    }

    if (features->calculatesLighting)
    {
        if (features->isSpecular)
        {
            if (!shader->attachVertexObject("lighting/lightFuncSpecularV.glsl"))
            {
                return false;
            }

            if (!features->isAlphaLighting)
            {
                if (!shader->attachVertexObject("lighting/sumLightsSpecularV.glsl"))
                {
                    return false;
                }
            }

            if (!shader->attachVertexObject("lighting/lightSpecularV.glsl"))
            {
                return false;
            }
        }
        else
        {
            if (!shader->attachVertexObject("lighting/lightFuncV.glsl"))
            {
                return false;
            }

            if (!features->isAlphaLighting)
            {
                if (!shader->attachVertexObject("lighting/sumLightsV.glsl"))
                {
                    return false;
                }
            }

            if (!shader->attachVertexObject("lighting/lightV.glsl"))
            {
                return false;
            }
        }
    }

    // NOTE order of shader object attaching is VERY IMPORTANT!!!
    if (features->calculatesAtmospherics)
    {
        if (!shader->attachVertexObject("environment/srgbF.glsl")) // NOTE -- "F" suffix is superfluous here, there is nothing fragment specific in srgbF
        {
            return false;
        }

        if (!shader->attachVertexObject("windlight/atmosphericsFuncs.glsl")) {
            return false;
        }

        if (!shader->attachVertexObject("windlight/atmosphericsV.glsl"))
        {
            return false;
        }
    }

    if (features->hasSkinning)
    {
        if (!shader->attachVertexObject("avatar/avatarSkinV.glsl"))
        {
            return false;
        }
    }

    if (features->hasObjectSkinning)
    {
        shader->mRiggedVariant = shader;
        // <FS:Trish> FSPerfGPUDrivenRigged: the multi-draw programs read their palettes from a storage buffer
        //if (!shader->attachVertexObject("avatar/objectSkinV.glsl"))
        if (!shader->attachVertexObject(features->mFSGDDSkinning ? FS_GDD_SKIN_OBJECT : "avatar/objectSkinV.glsl"))
        // </FS:Trish>
        {
            return false;
        }
    }

    if (!shader->attachVertexObject("deferred/textureUtilV.glsl"))
    {
        return false;
    }

    ///////////////////////////////////////
    // Attach Fragment Shader Features Next
    ///////////////////////////////////////

    // NOTE order of shader object attaching is VERY IMPORTANT!!!

    if (!shader->attachFragmentObject("deferred/globalF.glsl"))
    {
        return false;
    }

    if (features->hasSrgb || features->hasAtmospherics || features->calculatesAtmospherics || features->isDeferred)
    {
        if (!shader->attachFragmentObject("environment/srgbF.glsl"))
        {
            return false;
        }
    }

    if(features->calculatesAtmospherics || features->hasGamma || features->isDeferred)
    {
        if (!shader->attachFragmentObject("windlight/atmosphericsVarsF.glsl"))
        {
            return false;
        }
    }

    if (features->calculatesLighting || features->calculatesAtmospherics)
    {
        if (!shader->attachFragmentObject("windlight/atmosphericsHelpersF.glsl"))
        {
            return false;
        }
    }

    // we want this BEFORE shadows and AO because those facilities use pos/norm access
    if (features->isDeferred || features->hasReflectionProbes)
    {
        if (!shader->attachFragmentObject("deferred/deferredUtil.glsl"))
        {
            return false;
        }
    }

    if (features->hasFullGBuffer)
    {
        if (!shader->attachFragmentObject("deferred/gbufferUtil.glsl"))
        {
            return false;
        }
    }

    if (features->hasScreenSpaceReflections || features->hasReflectionProbes)
    {
        if (!shader->attachFragmentObject("deferred/screenSpaceReflUtil.glsl"))
        {
            return false;
        }
    }

    // <ID:VolumetricClouds> shadowUtil.glsl and the deferred passes sample the cloud shadow; forward
    // shaders with reflection probes (alpha, materials, water) composite against the clouds even without shadows
    if (features->hasShadows || features->isDeferred || features->hasReflectionProbes)
    {
        if (!shader->attachFragmentObject("deferred/idCloudUtil.glsl"))
        {
            return false;
        }
    }
    // </ID:VolumetricClouds>

    if (features->hasShadows)
    {
        // <FS:Trish> Vulkanstorm aeb989bc58: a program with the PCSS_SHADOW permutation takes the PCSS build of
        // shadowUtil.glsl (compiled by the viewer's basic shaders under its own key)
        //if (!shader->attachFragmentObject("deferred/shadowUtil.glsl"))
        const char* shadow_util = shader->mDefines.count("PCSS_SHADOW") ? PCSS_SHADOW_UTIL_KEY : "deferred/shadowUtil.glsl";
        if (!shader->attachFragmentObject(shadow_util))
        // </FS:Trish>
        {
            return false;
        }

        // <FS:Trish> Smooth sun shadow fade: its helpers, compiled with the basic shaders while the
        // global define is set (LLViewerShaderMgr::loadBasicShaders)
        if (LLGLSLShader::sGlobalDefines.count("FS_SHADOW_EDGE_FADE") && !shader->attachFragmentObject("deferred/fsShadowFadeF.glsl"))
        {
            return false;
        }
        // </FS:Trish>
    }

    if (features->hasReflectionProbes)
    {
        if (!shader->attachFragmentObject("deferred/reflectionProbeF.glsl"))
        {
            return false;
        }
    }

    if (features->hasAmbientOcclusion)
    {
        if (!shader->attachFragmentObject("deferred/aoUtil.glsl"))
        {
            return false;
        }
    }

    if (features->hasGamma || features->isDeferred)
    {
        if (!shader->attachFragmentObject("windlight/gammaF.glsl"))
        {
            return false;
        }
    }

    if (features->hasAtmospherics || features->isDeferred)
    {
        if (!shader->attachFragmentObject("windlight/atmosphericsFuncs.glsl")) {
            return false;
        }

        if (!shader->attachFragmentObject("windlight/atmosphericsF.glsl"))
        {
            return false;
        }
    }

    if (features->isPBRTerrain)
    {
        if (!shader->attachFragmentObject("deferred/pbrterrainUtilF.glsl"))
        {
            return false;
        }
    }

    if (features->hasTonemap)
    {
        if (!shader->attachFragmentObject("deferred/tonemapUtilF.glsl"))
        {
            return false;
        }
    }

    // NOTE order of shader object attaching is VERY IMPORTANT!!!
    if (features->hasAtmospherics)
    {
        if (!shader->attachFragmentObject("environment/waterFogF.glsl"))
        {
            return false;
        }

        // <FS:Trish> Height fog, used by applySkyAndWaterFog and the haze pass, compiled with the
        // basic shaders while the global define is set (LLViewerShaderMgr::loadBasicShaders)
        if (LLGLSLShader::sGlobalDefines.count("FS_HEIGHT_FOG") && !shader->attachFragmentObject("deferred/fsHeightFogF.glsl"))
        {
            return false;
        }
        // </FS:Trish>
        // <ID:Weather>
        if (LLGLSLShader::sGlobalDefines.count("ID_WEATHER_FOG") && !shader->attachFragmentObject("deferred/idWeatherFogF.glsl"))
        {
            return false;
        }
        // </ID:Weather>

        // <FS:Trish> FSRenderAerialPerspectiveLUT: the haze from the main view's table, used by the haze pass and
        // the forward alpha in place of applySkyAndWaterFog's haze (LLViewerShaderMgr::loadBasicShaders)
        if (LLGLSLShader::sGlobalDefines.count("FS_AERIAL_LUT") && !shader->attachFragmentObject("deferred/fsAerialPerspectiveF.glsl"))
        {
            return false;
        }
        // </FS:Trish>
    }

    if (features->hasLighting)
    {
        if (features->mIndexedTextureChannels <= 1)
        {
            if (features->hasAlphaMask)
            {
                if (!shader->attachFragmentObject("lighting/lightAlphaMaskNonIndexedF.glsl"))
                {
                    return false;
                }
            }
            else
            {
                if (!shader->attachFragmentObject("lighting/lightNonIndexedF.glsl"))
                {
                    return false;
                }
            }
        }
        else
        {
            if (features->hasAlphaMask)
            {
                if (!shader->attachFragmentObject("lighting/lightAlphaMaskF.glsl"))
                {
                    return false;
                }
            }
            else
            {
                if (!shader->attachFragmentObject("lighting/lightF.glsl"))
                {
                    return false;
                }
            }
            shader->mFeatures.mIndexedTextureChannels = llmax(LLGLSLShader::sIndexedTextureChannels, 1);
        }
    }

    if (features->mIndexedTextureChannels <= 1)
    {
        if (!shader->attachVertexObject("objects/nonindexedTextureV.glsl"))
        {
            return false;
        }
    }
    else
    {
        if (!shader->attachVertexObject("objects/indexedTextureV.glsl"))
        {
            return false;
        }
    }

    return true;
}

//============================================================================
// Load Shader

static std::string get_shader_log(GLuint ret)
{
    std::string res;

    //get log length
    GLint length;
    glGetShaderiv(ret, GL_INFO_LOG_LENGTH, &length);
    if (length > 0)
    {
        //the log could be any size, so allocate appropriately
        GLchar* log = new GLchar[length];
        glGetShaderInfoLog(ret, length, &length, log);
        res = std::string((char *)log);
        delete[] log;
    }
    // <FS:LO> Fix intel GLSL compiler spitting out "No errors." instead of an empty string like others do when there are no errors, causing log spam.
    if(!strcmp(res.c_str(),"No errors.\n"))
    {
        res = "";
    }
    // </FS:LO>
    return res;
}

static std::string get_program_log(GLuint ret)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_SHADER;
    std::string res;

    //get log length
    GLint length;
    glGetProgramiv(ret, GL_INFO_LOG_LENGTH, &length);
    if (length > 0)
    {
        //the log could be any size, so allocate appropriately
        GLchar* log = new GLchar[length];
        glGetProgramInfoLog(ret, length, &length, log);
        res = std::string((char*)log);
        delete[] log;
    }
    return res;
}

// get the info log for the given object, be it a shader or program object
// NOTE: ret MUST be a shader OR a program object
static std::string get_object_log(GLuint ret)
{
    if (glIsProgram(ret))
    {
        return get_program_log(ret);
    }
    else
    {
        llassert(glIsShader(ret));
        return get_shader_log(ret);
    }
}

//dump shader source for debugging
void LLShaderMgr::dumpShaderSource(U32 shader_code_count, GLchar** shader_code_text)
{
    char num_str[16]; // U32 = max 10 digits

    LL_SHADER_LOADING_WARNS() << "\n";

    for (U32 i = 0; i < shader_code_count; i++)
    {
        snprintf(num_str, sizeof(num_str), "%4d: ", i+1);
        std::string line_number(num_str);
        LL_CONT << line_number << shader_code_text[i];
    }
    LL_CONT << LL_ENDL;
}

void LLShaderMgr::dumpObjectLog(GLuint ret, bool warns, const std::string& filename)
{
    std::string log;
    log = get_object_log(ret);
    std::string fname = filename;
    if (filename.empty())
    {
        fname = "unknown shader file";
    }

    if (log.length() > 0)
    {
        LL_SHADER_LOADING_WARNS() << "Shader loading from " << fname << LL_ENDL;
        LL_SHADER_LOADING_WARNS() << "\n" << log << LL_ENDL;
    }
 }

// <FS:Trish> Parallel shader compile: every object compiled while a batch runs. A failed batch must delete
// them, not detach them like the shared objects of earlier phases, although they are in the object maps too.
static std::vector<GLuint> sFSBatchObjects;
// </FS:Trish>

GLuint LLShaderMgr::loadShaderFile(const std::string& filename, S32 & shader_level, GLenum type, std::map<std::string, std::string>* defines, S32 texture_index_channels)
{

// endsure work-around for missing GLSL funcs gets propogated to feature shader files (e.g. srgbF.glsl)
#if LL_DARWIN
    if (!gGLManager.mIsApple && defines)
    {
        (*defines)["OLD_SELECT"] = "1";
    }
#endif

    GLenum error = GL_NO_ERROR;

    error = glGetError();
    if (error != GL_NO_ERROR)
    {
        LL_SHADER_LOADING_WARNS() << "GL ERROR entering loadShaderFile(): " << error << " for file: " << filename << LL_ENDL;
    }

    if (filename.empty())
    {
        LL_WARNS("ShaderLoading") << "tried loading empty filename" << LL_ENDL;
        return 0;
    }


    //read in from file
    LLFILE* file = NULL;

    S32 try_gpu_class = shader_level;
    S32 gpu_class;

    std::string open_file_name;

#if 0  // WIP -- try to come up with a way to fallback to an error shader without needing debug stubs all over the place in the shader tree
    if (shader_level == -1)
    {
        // use "error" fallback
        if (type == GL_VERTEX_SHADER)
        {
            open_file_name = gDirUtilp->getExpandedFilename(LL_PATH_APP_SETTINGS, "shaders/errorV.glsl");
        }
        else
        {
            llassert(type == GL_FRAGMENT_SHADER);  // type must be vertex or fragment shader
            open_file_name = gDirUtilp->getExpandedFilename(LL_PATH_APP_SETTINGS, "shaders/errorF.glsl");
        }

        file = LLFile::fopen(open_file_name, LLFILE_MODE("r"));
    }
    else
#endif
    {
        //find the most relevant file
        for (gpu_class = try_gpu_class; gpu_class > 0; gpu_class--)
        {   //search from the current gpu class down to class 1 to find the most relevant shader
            std::stringstream fname;
            fname << getShaderDirPrefix();
            fname << gpu_class << gDirUtilp->getDirDelimiter() << filename;

            open_file_name = fname.str();

            /*
            Would be awesome, if we didn't have shaders that re-use files
            with different environments to say, add skinning, etc
            can't depend on cached version to have evaluate ifdefs identically...
            if we can define a deterministic hash for the shader based on
            all the inputs, maybe we can save some time here.
            if (mShaderObjects.count(filename) > 0)
            {
                return mShaderObjects[filename];
            }

            */

            LL_DEBUGS("ShaderLoading") << "Looking in " << open_file_name << LL_ENDL;
            file = LLFile::fopen(open_file_name, LLFILE_MODE("r")); /* Flawfinder: ignore */
            if (file)
            {
                LL_DEBUGS("ShaderLoading") << "Loading file: " << open_file_name << " (Want class " << gpu_class << ")" << LL_ENDL;
                break; // done
            }
        }
    }

    if (file == NULL)
    {
        if (gDirUtilp->fileExists(open_file_name))
        {
            LL_WARNS("ShaderLoading") << "GLSL Shader file failed to open: " << open_file_name << LL_ENDL;
        }
        else
        {
            LL_WARNS("ShaderLoading") << "GLSL Shader file not found: " << open_file_name << LL_ENDL;
        }
        return 0;
    }

    //we can't have any lines longer than 1024 characters
    //or any shaders longer than 4096 lines... deal - DaveP
    GLchar buff[1024];
    GLchar *extra_code_text[1024];
    GLchar *shader_code_text[4096 + LL_ARRAY_SIZE(extra_code_text)] = { NULL };
    GLuint extra_code_count = 0, shader_code_count = 0;
    BOOST_STATIC_ASSERT(LL_ARRAY_SIZE(extra_code_text) < LL_ARRAY_SIZE(shader_code_text));


    S32 major_version = gGLManager.mGLSLVersionMajor;
    S32 minor_version = gGLManager.mGLSLVersionMinor;

    if (major_version == 1 && minor_version < 30)
    {
        llassert(false); // GL 3.1 or later required
    }
    else
    {
        if (major_version >= 4)
        {
            //set version to 400 or 420
            if (minor_version >= 20)
            {
                shader_code_text[shader_code_count++] = strdup("#version 420\n");
            }
            else
            {
                shader_code_text[shader_code_count++] = strdup("#version 400\n");
            }
        }
        else if (major_version == 3)
        {
            if (minor_version <= 29)
            {
                // OpenGL 3.2 had GLSL version 1.50.  anything after that the version numbers match.
                // https://www.khronos.org/opengl/wiki/Core_Language_(GLSL)#OpenGL_and_GLSL_versions
                shader_code_text[shader_code_count++] = strdup("#version 150\n");
            }
            else
            {
                shader_code_text[shader_code_count++] = strdup("#version 330\n");
            }
        }
        else
        {
            // OpenGL 3.2 had GLSL version 1.50.  anything after that the version numbers match.
            if (type == GL_GEOMETRY_SHADER || minor_version >= 50)
            {
                //set version to 1.50
                shader_code_text[shader_code_count++] = strdup("#version 150\n");
                //some implementations of GLSL 1.30 require integer precision be explicitly declared
                extra_code_text[extra_code_count++] = strdup("precision mediump int;\n");
                extra_code_text[extra_code_count++] = strdup("precision highp float;\n");
            }
            else
            {
                //set version to 1.40
                shader_code_text[shader_code_count++] = strdup("#version 140\n");
                //some implementations of GLSL 1.30 require integer precision be explicitly declared
                extra_code_text[extra_code_count++] = strdup("precision mediump int;\n");
                extra_code_text[extra_code_count++] = strdup("precision highp float;\n");
            }
        }
    }

    if (type == GL_FRAGMENT_SHADER)
    {
        extra_code_text[extra_code_count++] = strdup("#define FRAGMENT_SHADER 1\n");
    }
    else
    {
        extra_code_text[extra_code_count++] = strdup("#define VERTEX_SHADER 1\n");
    }

    // Use alpha float to store bit flags
    // See: C++: addDeferredAttachment(), shader: frag_data[2]
    extra_code_text[extra_code_count++] = strdup("#define GBUFFER_FLAG_SKIP_ATMOS   0.0 \n"); // atmo kill
    extra_code_text[extra_code_count++] = strdup("#define GBUFFER_FLAG_HAS_ATMOS    0.34\n"); // bit 0
    extra_code_text[extra_code_count++] = strdup("#define GBUFFER_FLAG_HAS_PBR      0.67\n"); // bit 1
    extra_code_text[extra_code_count++] = strdup("#define GBUFFER_FLAG_HAS_HDRI      1.0\n");  // bit 2
    extra_code_text[extra_code_count++] = strdup("#define GET_GBUFFER_FLAG(data, flag)    (abs(data-flag)< 0.1)\n");

    // <FS:Trish> Shader binary cache hardening and rigged mesh defines (ad57913d7d1)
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
    // <FS:Trish> FSRenderReverseZ: the depth convention reaches every object too (fsreversez.h)
    for (const char* name : { "RIGGED_LOCAL_ORIGIN", "RIGGED_DIRECT_NORMALS", "RIGGED_PRECISE_MATH", "SKIN_PRECISE", "REVERSE_Z", "ID_VOLUMETRIC_CLOUDS" }) // <ID:VolumetricClouds/>
    // </FS:Trish>
    {
        auto global = LLGLSLShader::sGlobalDefines.find(name);
        if (global != LLGLSLShader::sGlobalDefines.end() && (!defines || defines->count(name) == 0))
        {
            std::string define = "#define " + global->first + " " + global->second + "\n";
            extra_code_text[extra_code_count++] = (GLchar*)strdup(define.c_str());
        }
    }
    // </FS:Trish>

    if (defines)
    {
        for (auto iter = defines->begin(); iter != defines->end(); ++iter)
        {
            std::string define = "#define " + iter->first + " " + iter->second + "\n";
            extra_code_text[extra_code_count++] = (GLchar *) strdup(define.c_str());
        }
    }

    // <FS:Trish> Skin SSS (FSRenderSkinSSS): avatar g-buffer writers, the rigged variants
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
    if (type == GL_FRAGMENT_SHADER)
    {
        if (LLGLSLShader::sGlobalDefines.count("FS_FOLIAGE"))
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
    // </FS:Trish>

    // <FS:Trish> FSRenderTAATextureBias: the material shaders sample their textures with the TAA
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
    // </FS:Trish>

    if( gGLManager.mIsAMD )
    {
        extra_code_text[extra_code_count++] = strdup( "#define IS_AMD_CARD 1\n" );
    }

    if (texture_index_channels > 0 && type == GL_FRAGMENT_SHADER)
    {
        //use specified number of texture channels for indexed texture rendering

        /* prepend shader code that looks like this:

        uniform sampler2D tex0;
        uniform sampler2D tex1;
        uniform sampler2D tex2;
        .
        .
        .
        uniform sampler2D texN;

        flat in int vary_texture_index;

        vec4 ret = vec4(1,0,1,1);

        vec4 diffuseLookup(vec2 texcoord)
        {
            switch (vary_texture_index)
            {
                case 0: ret = texture(tex0, texcoord); break;
                case 1: ret = texture(tex1, texcoord); break;
                case 2: ret = texture(tex2, texcoord); break;
                .
                .
                .
                case N: return texture(texN, texcoord); break;
            }

            return ret;
        }
        */

        extra_code_text[extra_code_count++] = strdup("#define HAS_DIFFUSE_LOOKUP\n");

        //uniform declartion
        for (S32 i = 0; i < texture_index_channels; ++i)
        {
            std::string decl = llformat("uniform sampler2D tex%d;\n", i);
            extra_code_text[extra_code_count++] = strdup(decl.c_str());
        }

        if (texture_index_channels > 1)
        {
            extra_code_text[extra_code_count++] = strdup("flat in int vary_texture_index;\n");
        }

        extra_code_text[extra_code_count++] = strdup("vec4 diffuseLookup(vec2 texcoord)\n");
        extra_code_text[extra_code_count++] = strdup("{\n");


        if (texture_index_channels == 1)
        { //don't use flow control, that's silly
            extra_code_text[extra_code_count++] = strdup("return texture(tex0, texcoord);\n");
            extra_code_text[extra_code_count++] = strdup("}\n");
        }
        else if (major_version > 1 || minor_version >= 30)
        {  //switches are supported in GLSL 1.30 and later
            if (gGLManager.mIsNVIDIA)
            { //switches are unreliable on some NVIDIA drivers
                for (S32 i = 0; i < texture_index_channels; ++i)
                {
                    std::string if_string = llformat("\t%sif (vary_texture_index == %d) { return texture(tex%d, texcoord); }\n", i > 0 ? "else " : "", i, i);
                    extra_code_text[extra_code_count++] = strdup(if_string.c_str());
                }
                extra_code_text[extra_code_count++] = strdup("\treturn vec4(1,0,1,1);\n");
                extra_code_text[extra_code_count++] = strdup("}\n");
            }
            else
            {
                extra_code_text[extra_code_count++] = strdup("\tvec4 ret = vec4(1,0,1,1);\n");
                extra_code_text[extra_code_count++] = strdup("\tswitch (vary_texture_index)\n");
                extra_code_text[extra_code_count++] = strdup("\t{\n");

                //switch body
                for (S32 i = 0; i < texture_index_channels; ++i)
                {
                    std::string case_str = llformat("\t\tcase %d: return texture(tex%d, texcoord);\n", i, i);
                    extra_code_text[extra_code_count++] = strdup(case_str.c_str());
                }

                extra_code_text[extra_code_count++] = strdup("\t}\n");
                extra_code_text[extra_code_count++] = strdup("\treturn ret;\n");
                extra_code_text[extra_code_count++] = strdup("}\n");
            }
        }
        else
        { //should never get here.  Indexed texture rendering requires GLSL 1.30 or later
            // (for passing integers between vertex and fragment shaders)
            LL_ERRS() << "Indexed texture rendering requires GLSL 1.30 or later." << LL_ENDL;
        }
    }

    // <FS:Trish> FSRenderAlphaCoverage: the mip level diffuseLookup samples, for FS_ALPHA_SCALE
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
    // </FS:Trish>

    // Master definition can be found in deferredUtil.glsl
    // <FS:Trish> Alchemy PBR port (af229ee18e3): geometric normal
    //extra_code_text[extra_code_count++] = strdup("struct GBufferInfo { vec4 albedo; vec4 specular; vec3 normal; vec4 emissive; float gbufferFlag; float envIntensity; };\n");
    extra_code_text[extra_code_count++] = strdup("struct GBufferInfo { vec4 albedo; vec4 specular; vec3 normal; vec3 geoNormal; vec4 emissive; float gbufferFlag; float envIntensity; };\n");
    // </FS:Trish>

    //copy file into memory
    enum {
          flag_write_to_out_of_extra_block_area = 0x01
        , flag_extra_block_marker_was_found = 0x02
    };

    unsigned char flags = flag_write_to_out_of_extra_block_area;

    GLuint out_of_extra_block_counter = 0, start_shader_code = shader_code_count, file_lines_count = 0;

#define TOUCH_SHADERS 0

#if TOUCH_SHADERS
    const char* marker = "// touched";
    bool touched = false;
#endif

    while(NULL != fgets((char *)buff, 1024, file)
          && shader_code_count < (LL_ARRAY_SIZE(shader_code_text) - LL_ARRAY_SIZE(extra_code_text)))
    {
        file_lines_count++;

        bool extra_block_area_found = NULL != strstr((const char*)buff, "[EXTRA_CODE_HERE]");

#if TOUCH_SHADERS
        if (NULL != strstr((const char*)buff, marker))
        {
            touched = true;
        }
#endif

        if(extra_block_area_found && !(flag_extra_block_marker_was_found & flags))
        {
            if(!(flag_write_to_out_of_extra_block_area & flags))
            {
                //shift
                for(GLuint to = start_shader_code, from = extra_code_count + start_shader_code;
                    from < shader_code_count; ++to, ++from)
                {
                    shader_code_text[to] = shader_code_text[from];
                }

                shader_code_count -= extra_code_count;
            }

            //copy extra code
            for(GLuint n = 0; n < extra_code_count
                && shader_code_count < (LL_ARRAY_SIZE(shader_code_text) - LL_ARRAY_SIZE(extra_code_text)); ++n)
            {
                shader_code_text[shader_code_count++] = extra_code_text[n];
            }

            extra_code_count = 0;

            flags &= ~flag_write_to_out_of_extra_block_area;
            flags |= flag_extra_block_marker_was_found;
        }
        else
        {
            shader_code_text[shader_code_count] = (GLchar *)strdup((char *)buff);

            if(flag_write_to_out_of_extra_block_area & flags)
            {
                shader_code_text[extra_code_count + start_shader_code + out_of_extra_block_counter]
                    = shader_code_text[shader_code_count];
                out_of_extra_block_counter++;

                if(out_of_extra_block_counter == extra_code_count)
                {
                    shader_code_count += extra_code_count;
                    flags &= ~flag_write_to_out_of_extra_block_area;
                }
            }

            ++shader_code_count;
        }
    } //while

    if(!(flag_extra_block_marker_was_found & flags))
    {
        for(GLuint n = start_shader_code; n < extra_code_count + start_shader_code; ++n)
        {
            shader_code_text[n] = extra_code_text[n - start_shader_code];
        }

        if (file_lines_count < extra_code_count)
        {
            shader_code_count += extra_code_count;
        }

        extra_code_count = 0;
    }

#if TOUCH_SHADERS
    if (!touched)
    {
        fprintf(file, "\n%s\n", marker);
    }
#endif

    fclose(file);

    //create shader object
    GLuint ret = glCreateShader(type);

    error = glGetError();
    if (error != GL_NO_ERROR)
    {
        LL_WARNS("ShaderLoading") << "GL ERROR in glCreateShader: " << error << " for file: " << open_file_name << LL_ENDL;
        if (ret)
        {
            glDeleteShader(ret); //no longer need handle
            ret = 0;
        }
    }

    //load source
    if (ret)
    {
        LL_DEBUGS("ShaderLoading") << "glCreateShader done" << LL_ENDL;
        glShaderSource(ret, shader_code_count, (const GLchar**)shader_code_text, NULL);

        error = glGetError();
        if (error != GL_NO_ERROR)
        {
            LL_WARNS("ShaderLoading") << "GL ERROR in glShaderSource: " << error << " for file: " << open_file_name << LL_ENDL;
            glDeleteShader(ret); //no longer need handle
            ret = 0;
        }
    }

    //compile source
    if (ret)
    {
        LL_DEBUGS("ShaderLoading") << "glShaderSource done" << U32(ret) << LL_ENDL;
        glCompileShader(ret);

        error = glGetError();
        if (error != GL_NO_ERROR)
        {
            LL_WARNS("ShaderLoading") << "GL ERROR in glCompileShader: " << error << " for file: " << open_file_name << LL_ENDL;
            glDeleteShader(ret); //no longer need handle
            ret = 0;
        }
    }

    // <FS:Trish> Parallel shader compile: inside a batch the compile status is read later
    // (fsRunBatched), so the driver can keep compiling while we submit more work
    if (error == GL_NO_ERROR && ret && mFSBatching)
    {
        mFSPendingObjects.push_back(ret);
        sFSBatchObjects.push_back(ret);
    }
    else
    // </FS:Trish>
    if (error == GL_NO_ERROR)
    {
        //check for errors
        LL_DEBUGS("ShaderLoading") << "glCompileShader done" << U32(ret) << LL_ENDL;
        GLint success = GL_TRUE;
        glGetShaderiv(ret, GL_COMPILE_STATUS, &success);

        error = glGetError();
        if (error != GL_NO_ERROR || success == GL_FALSE)
        {
            //an error occured, print log
            LL_WARNS("ShaderLoading") << "GLSL Compilation Error:" << LL_ENDL;
            dumpObjectLog(ret, true, open_file_name);
            dumpShaderSource(shader_code_count, shader_code_text);
            glDeleteShader(ret); //no longer need handle
            ret = 0;
        }
    }
    else
    {
        LL_DEBUGS("ShaderLoading") << "loadShaderFile() completed, ret: " << U32(ret) << LL_ENDL;
        ret = 0;
    }
    stop_glerror();

    //free memory
    for (GLuint i = 0; i < shader_code_count; i++)
    {
        free(shader_code_text[i]);
    }

    //successfully loaded, save results
    if (ret)
    {
        ++mFSObjectsCompiled; // <FS:Trish/>
        // Add shader file to map
        if (type == GL_VERTEX_SHADER) {
            mVertexShaderObjects[filename] = ret;
        }
        else if (type == GL_FRAGMENT_SHADER) {
            mFragmentShaderObjects[filename] = ret;
        }
        shader_level = try_gpu_class;
    }
    else
    {
        if (shader_level > 1)
        {
            shader_level--;
            return loadShaderFile(filename, shader_level, type, defines, texture_index_channels);
        }
        LL_WARNS("ShaderLoading") << "Failed to load " << filename << LL_ENDL;
    }

    LL_DEBUGS("ShaderLoading") << "loadShaderFile() completed, ret: " << U32(ret) << LL_ENDL;
    return ret;
}

bool LLShaderMgr::linkProgramObject(GLuint obj, bool suppress_errors)
{
    //check for errors
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_SHADER("glLinkProgram");
        glLinkProgram(obj);
    }

    GLint success = GL_TRUE;

    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_SHADER("glsl check link status");
        glGetProgramiv(obj, GL_LINK_STATUS, &success);
        if (!suppress_errors && success == GL_FALSE)
        {
            //an error occured, print log
            LL_SHADER_LOADING_WARNS() << "GLSL Linker Error:" << LL_ENDL;
            dumpObjectLog(obj, true, "linker");
            return success;
        }
    }

    std::string log = get_program_log(obj);
    LLStringUtil::toLower(log);
    if (log.find("software") != std::string::npos)
    {
        LL_SHADER_LOADING_WARNS() << "GLSL Linker: Running in Software:" << LL_ENDL;
        success = GL_FALSE;
        suppress_errors = false;
    }
    return success;
}

bool LLShaderMgr::validateProgramObject(GLuint obj)
{
    //check program validity against current GL
    glValidateProgram(obj);
    GLint success = GL_TRUE;
    glGetProgramiv(obj, GL_LINK_STATUS, &success);
    if (success == GL_FALSE)
    {
        LL_SHADER_LOADING_WARNS() << "GLSL program not valid: " << LL_ENDL;
        dumpObjectLog(obj);
    }
    else
    {
        dumpObjectLog(obj, false);
    }

    return success;
}

void LLShaderMgr::initShaderCache(bool enabled, const LLUUID& old_cache_version, const LLUUID& current_cache_version, bool second_instance)
{
    LL_PROFILE_ZONE_SCOPED;
    LL_INFOS("ShaderMgr") << "Initializing shader cache" << LL_ENDL;

    mShaderCacheEnabled = gGLManager.mGLVersion >= 4.09 && enabled;
    // <FS:Trish> Shader binary cache hardening (ad57913d7d1)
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
    // </FS:Trish>

    // <FS:Trish> Shader binary cache hardening (ad57913d7d1)
    //if(!mShaderCacheEnabled || mShaderCacheVersion.notNull())
    if (!mShaderCacheEnabled || mShaderCacheVersion == current_cache_version)
    // </FS:Trish>
        return;

    // <FS:Trish> Shader binary cache hardening (ad57913d7d1)
    // Source edits can change the version during an in-process shader reload.
    mShaderBinaryCache.clear();
    // </FS:Trish>
    mShaderCacheVersion = current_cache_version;

    mShaderCacheDir = gDirUtilp->getExpandedFilename(LL_PATH_CACHE, "shader_cache");
    LLFile::mkdir(mShaderCacheDir);
    {
        std::string meta_out_path = gDirUtilp->add(mShaderCacheDir, "shaderdata.llsd");
        if (gDirUtilp->fileExists(meta_out_path))
        {
            LL_PROFILE_ZONE_NAMED("shader_cache");
            LL_INFOS("ShaderMgr") << "Loading shader cache metadata" << LL_ENDL;

            llifstream instream(meta_out_path, std::ifstream::in | std::ifstream::binary);
            LLSD in_data;
            try
            {
                LLSDSerialize::fromBinary(in_data, instream, LLSDSerialize::SIZE_UNLIMITED);
            }
            catch( std::bad_alloc& )
            {
                // Try to get a bit more memory back before we try to clear the cache.
                in_data.clear();
                // Just in case it was somehow the cause, clear cache.
                clearShaderCache();
                // If user run out of memory this early in init,
                // we don't want to keep going just to crash again.
                // Notify user and close.
                LLError::LLUserWarningMsg::showOutOfMemory();
                LL_ERRS("ShaderMgr") << "Failed to parse shader cache metadata, potentially due to size. Purged cache." << LL_ENDL;
                return;
            }
            instream.close();

            if (old_cache_version == current_cache_version
                && in_data["version"].asUUID() == current_cache_version)
            {
                for (const auto& data_pair : llsd::inMap(in_data["shaders"]))
                {
                    ProgramBinaryData binary_info = ProgramBinaryData();
                    binary_info.mBinaryFormat = data_pair.second["binary_format"].asInteger();
                    binary_info.mBinaryLength = data_pair.second["binary_size"].asInteger();
                    binary_info.mLastUsedTime = (F32)data_pair.second["last_used"].asReal();
                    mShaderBinaryCache.insert_or_assign(LLUUID(data_pair.first), binary_info);
                }
            }
            else if (!second_instance)
            {
                LL_INFOS("ShaderMgr") << "Shader cache version mismatch detected. Purging." << LL_ENDL;
                clearShaderCache();
            }
            else
            {
                LL_INFOS("ShaderMgr") << "Shader cache version mismatch detected." << LL_ENDL;
            }
        }
    }
}

void LLShaderMgr::clearShaderCache()
{
    std::string shader_cache = gDirUtilp->getExpandedFilename(LL_PATH_CACHE, "shader_cache");
    LL_INFOS("ShaderMgr") << "Removing shader cache at " << shader_cache << LL_ENDL;
    const std::string mask = "*";
    gDirUtilp->deleteFilesInDir(shader_cache, mask);
    mShaderBinaryCache.clear();
}

void LLShaderMgr::persistShaderCacheMetadata()
{
    if(!mShaderCacheEnabled) return;
    if (mShaderCacheVersion.isNull())
    {
        LL_WARNS("ShaderMgr") << "Attempted to save shader cache with no version set" << LL_ENDL;
        return;
    }

    if (mShaderCacheDir.empty() || !LLFile::isdir(mShaderCacheDir))
    {
        LL_WARNS("ShaderMgr") << "Invalid shader cache directory: " << mShaderCacheDir << LL_ENDL;
        return;
    }

    size_t total_entries = mShaderBinaryCache.size();
    LL_INFOS("ShaderMgr") << "Persisting shader " << (S32)total_entries << " cache metadata entries to disk" << LL_ENDL;

    LLSD out;
    // Settings and shader cache get saved at different time, thus making
    // RenderShaderCacheVersion unreliable when running multiple viewer
    // instances, or for cases where viewer crashes before saving settings.
    // Duplicate version to the cache itself.
    out["version"] = mShaderCacheVersion;
    out["shaders"] = LLSD::emptyMap();
    LLSD &shaders = out["shaders"];

    size_t removed = 0;

    static const F32 LRU_TIME = (60.f * 60.f) * 24.f * 7.f; // 14 days
    const F32 current_time = (F32)LLTimer::getTotalSeconds();
    for (auto it = mShaderBinaryCache.begin(); it != mShaderBinaryCache.end();)
    {
        const ProgramBinaryData& shader_metadata = it->second;
        if ((shader_metadata.mLastUsedTime + LRU_TIME) < current_time)
        {
            std::string shader_path = gDirUtilp->add(mShaderCacheDir, it->first.asString() + ".shaderbin");
            LLFile::remove(shader_path, ENOENT);
            it = mShaderBinaryCache.erase(it);
            removed++;
        }
        else
        {
            LLSD data = LLSD::emptyMap();
            data["binary_format"] = LLSD::Integer(shader_metadata.mBinaryFormat);
            data["binary_size"] = LLSD::Integer(shader_metadata.mBinaryLength);
            data["last_used"] = LLSD::Real(shader_metadata.mLastUsedTime);
            shaders[it->first.asString()] = data;
            ++it;
        }
    }

    std::string meta_out_path = gDirUtilp->add(mShaderCacheDir, "shaderdata.llsd");
    if (shaders.size() == 0)
    {
        LL_WARNS("ShaderMgr") << "No shader cache entries to persist, removing cache metadata file" << LL_ENDL;
        LLFile::remove(meta_out_path);
        return;
    }

    llofstream outstream(meta_out_path, std::ios_base::out | std::ios_base::binary);
    if (!outstream.is_open())
    {
        LL_WARNS("ShaderMgr") << "Failed to open file. Unable to save shader cache to: " << mShaderCacheDir << LL_ENDL;
        return;
    }

    LLSDSerialize::toBinary(out, outstream);
    if (outstream.fail())
    {
        LL_WARNS("ShaderMgr") << "Failed to serialize shader cache metadata" << LL_ENDL;
        outstream.close();
        LLFile::remove(meta_out_path); // Clean up partial write
        return;
    }
    outstream.close();

    LL_INFOS("ShaderMgr") << "Persisted " << (S32)shaders.size()
        << " entries. Removed " << (S32)removed << " entries." << LL_ENDL;
}

bool LLShaderMgr::loadCachedProgramBinary(LLGLSLShader* shader)
{
    if (!mShaderCacheEnabled) return false;

    // <FS:Trish> Shader binary cache hardening (ad57913d7d1)
    if (!shader || shader->mProgramObject == 0)
    {
        return false;
    }
    // </FS:Trish>

    glProgramParameteri(shader->mProgramObject, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);

    auto binary_iter = mShaderBinaryCache.find(shader->mShaderHash);
    if (binary_iter != mShaderBinaryCache.end())
    {
        std::string in_path = gDirUtilp->add(mShaderCacheDir, shader->mShaderHash.asString() + ".shaderbin");
        auto& shader_info = binary_iter->second;

        try
        {
            constexpr GLsizei MAX_SHADER_BINARY_SIZE = 1024 * 1024; // 1 MB, normally around 10KB
            if (shader_info.mBinaryLength > 0 && shader_info.mBinaryLength <= MAX_SHADER_BINARY_SIZE)
            {
                std::vector<U8> in_data;
                in_data.resize(shader_info.mBinaryLength);

                std::error_code ec;
                LLFile filep = LLFile(in_path, LLFile::in | LLFile::binary, ec);
                if (!ec && (bool)filep)
                {
                    size_t result = filep.read(in_data.data(), in_data.size(), ec);
                    filep.close();

                    if (result == in_data.size())
                    {
                        GLenum error = glGetError(); // Clear current error
                        glProgramBinary(shader->mProgramObject, shader_info.mBinaryFormat, in_data.data(), shader_info.mBinaryLength);

                        error = glGetError();
                        GLint success = GL_TRUE;
                        glGetProgramiv(shader->mProgramObject, GL_LINK_STATUS, &success);
                        if (error == GL_NO_ERROR && success == GL_TRUE)
                        {
                            binary_iter->second.mLastUsedTime = (F32)LLTimer::getTotalSeconds();
                            LL_INFOS() << "Loaded cached binary for shader: " << shader->mName << LL_ENDL;
                            return true;
                        }
                    }
                    else
                    {
                        LL_WARNS("ShaderMgr") << "Incomplete read of shader binary. Expected: "
                            << in_data.size() << ", read: " << result << LL_ENDL;
                    }
                }
            }
        }
        catch (const std::bad_alloc&)
        {
            LL_WARNS("ShaderMgr") << "Failed to allocate memory for shader binary ("
                << shader_info.mBinaryLength << " bytes) for: "
                << shader->mName << LL_ENDL;
        }
        catch (const std::exception& err)
        {
            LL_WARNS("ShaderMgr") << "Caught exception " << err.what() << " while loading shader binary for: " << shader->mName << LL_ENDL;
        }

        //an error occured, normally we would print log but in this case it means the shader needs recompiling.
        LL_INFOS() << "Failed to load cached binary for shader: " << shader->mName << " falling back to compilation" << LL_ENDL;
        LLFile::remove(in_path);
        mShaderBinaryCache.erase(binary_iter);
    }
    return false;
}

bool LLShaderMgr::saveCachedProgramBinary(LLGLSLShader* shader)
{
    if (!mShaderCacheEnabled) return true;

    // <FS:Trish> Shader binary cache hardening (ad57913d7d1)
    if (!shader || shader->mProgramObject == 0)
    {
        return false;
    }
    // </FS:Trish>

    ProgramBinaryData binary_info = ProgramBinaryData();
    glGetProgramiv(shader->mProgramObject, GL_PROGRAM_BINARY_LENGTH, &binary_info.mBinaryLength);
    if (binary_info.mBinaryLength > 0)
    {
        std::vector<U8> program_binary;
        program_binary.resize(binary_info.mBinaryLength);

        GLenum error = glGetError(); // Clear current error
        glGetProgramBinary(shader->mProgramObject, static_cast<GLsizei>(program_binary.size() * sizeof(U8)), nullptr, &binary_info.mBinaryFormat, program_binary.data());
        error = glGetError();
        if (error == GL_NO_ERROR)
        {
            std::string out_path = gDirUtilp->add(mShaderCacheDir, shader->mShaderHash.asString() + ".shaderbin");
            std::error_code ec;
            LLFile filep = LLFile(out_path, LLFile::out | LLFile::binary, ec);
            if (filep)
            {
                filep.write(program_binary.data(), program_binary.size(), ec);
                filep.close();

                binary_info.mLastUsedTime = (F32)LLTimer::getTotalSeconds();

                mShaderBinaryCache.insert_or_assign(shader->mShaderHash, binary_info);
                return true;
            }
        }
    }
    return false;
}

// <FS:Trish> Parallel shader compile (FSPerfParallelShaderCompile)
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
    sFSBatchObjects.clear(); // <FS:Trish/>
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
        //for (GLuint object : mFSPendingObjects) // <FS:Trish/>
        for (GLuint object : sFSBatchObjects) // <FS:Trish/> the programs' own objects too, not only the shared ones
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
        sFSBatchObjects.clear(); // <FS:Trish/>
        mFSBatchFailed = false;
        return load_phase();
    }

    mFSPendingObjects.clear();
    mFSBatchPrograms.clear();
    sFSBatchObjects.clear(); // <FS:Trish/>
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

bool LLShaderMgr::fsCheckLinkStatus(GLuint program)
{
    // Same test as linkProgramObject(), minus the logs: a failure re-runs the phase the
    // classic way, which logs it.
    GLint success = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &success);
    if (success != GL_TRUE)
    {
        return false;
    }

    std::string log = get_program_log(program);
    LLStringUtil::toLower(log);
    if (log.find("software") != std::string::npos)
    {
        return false;
    }
    return true;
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
// </FS:Trish>

//virtual
void LLShaderMgr::initAttribsAndUniforms()
{
    //MUST match order of enum in LLVertexBuffer.h
    mReservedAttribs.push_back("position");
    mReservedAttribs.push_back("normal");
    mReservedAttribs.push_back("texcoord0");
    mReservedAttribs.push_back("texcoord1");
    mReservedAttribs.push_back("texcoord2");
    mReservedAttribs.push_back("texcoord3");
    mReservedAttribs.push_back("diffuse_color");
    mReservedAttribs.push_back("emissive");
    mReservedAttribs.push_back("tangent");
    mReservedAttribs.push_back("weight");
    mReservedAttribs.push_back("weight4");
    mReservedAttribs.push_back("clothing");
    mReservedAttribs.push_back("joint");
    mReservedAttribs.push_back("texture_index");

    //matrix state
    mReservedUniforms.push_back("modelview_matrix");
    mReservedUniforms.push_back("projection_matrix");
    mReservedUniforms.push_back("inv_proj");
    mReservedUniforms.push_back("modelview_projection_matrix");
    mReservedUniforms.push_back("inv_modelview");
    mReservedUniforms.push_back("identity_matrix");
    mReservedUniforms.push_back("normal_matrix");
    mReservedUniforms.push_back("texture_matrix0");
    mReservedUniforms.push_back("texture_matrix1");
    mReservedUniforms.push_back("texture_matrix2");
    mReservedUniforms.push_back("texture_matrix3");
    mReservedUniforms.push_back("object_plane_s");
    mReservedUniforms.push_back("object_plane_t");

    mReservedUniforms.push_back("texture_base_color_transform"); // (GLTF)
    mReservedUniforms.push_back("texture_normal_transform"); // (GLTF)
    mReservedUniforms.push_back("texture_metallic_roughness_transform"); // (GLTF)
    mReservedUniforms.push_back("texture_occlusion_transform"); // (GLTF)
    mReservedUniforms.push_back("texture_emissive_transform"); // (GLTF)
    mReservedUniforms.push_back("base_color_texcoord"); // (GLTF)
    mReservedUniforms.push_back("emissive_texcoord"); // (GLTF)
    mReservedUniforms.push_back("normal_texcoord"); // (GLTF)
    mReservedUniforms.push_back("metallic_roughness_texcoord"); // (GLTF)
    mReservedUniforms.push_back("occlusion_texcoord"); // (GLTF)
    mReservedUniforms.push_back("gltf_node_id"); // (GLTF)
    mReservedUniforms.push_back("gltf_material_id"); // (GLTF)

    mReservedUniforms.push_back("terrain_texture_transforms"); // (GLTF)

    llassert(mReservedUniforms.size() == LLShaderMgr::TERRAIN_TEXTURE_TRANSFORMS +1);

    mReservedUniforms.push_back("viewport");

    mReservedUniforms.push_back("light_position");
    mReservedUniforms.push_back("light_direction");
    mReservedUniforms.push_back("light_attenuation");
    mReservedUniforms.push_back("light_deferred_attenuation");
    mReservedUniforms.push_back("light_diffuse");
    mReservedUniforms.push_back("light_ambient");
    mReservedUniforms.push_back("light_count");
    mReservedUniforms.push_back("light");
    mReservedUniforms.push_back("light_col");
    mReservedUniforms.push_back("far_z");

    llassert(mReservedUniforms.size() == LLShaderMgr::MULTI_LIGHT_FAR_Z+1);

    //NOTE: MUST match order in eGLSLReservedUniforms
    mReservedUniforms.push_back("proj_mat");
    mReservedUniforms.push_back("proj_near");
    mReservedUniforms.push_back("proj_p");
    mReservedUniforms.push_back("proj_n");
    mReservedUniforms.push_back("proj_origin");
    mReservedUniforms.push_back("proj_range");
    mReservedUniforms.push_back("proj_ambiance");
    mReservedUniforms.push_back("proj_shadow_idx");
    mReservedUniforms.push_back("shadow_fade");
    mReservedUniforms.push_back("proj_focus");
    mReservedUniforms.push_back("proj_lod");
    mReservedUniforms.push_back("proj_ambient_lod");

    llassert(mReservedUniforms.size() == LLShaderMgr::PROJECTOR_AMBIENT_LOD+1);

    mReservedUniforms.push_back("color");
    mReservedUniforms.push_back("emissiveColor");
    mReservedUniforms.push_back("metallicFactor");
    mReservedUniforms.push_back("roughnessFactor");
    mReservedUniforms.push_back("mirror_flag");
    mReservedUniforms.push_back("clipPlane");
    mReservedUniforms.push_back("clipSign");

    mReservedUniforms.push_back("diffuseMap");
    mReservedUniforms.push_back("altDiffuseMap");
    mReservedUniforms.push_back("specularMap");
    mReservedUniforms.push_back("metallicRoughnessMap");
    mReservedUniforms.push_back("normalMap");
    mReservedUniforms.push_back("occlusionMap");
    mReservedUniforms.push_back("emissiveMap");
    mReservedUniforms.push_back("bumpMap");
    mReservedUniforms.push_back("bumpMap2");
    mReservedUniforms.push_back("environmentMap");
    mReservedUniforms.push_back("sceneMap");
    mReservedUniforms.push_back("sceneDepth");
    mReservedUniforms.push_back("reflectionProbes");
    // <FS:Trish> Probe irradiance as SH coefficients (6b6821cb4c9)
    //mReservedUniforms.push_back("irradianceProbes");
    mReservedUniforms.push_back("shCoeffs");
    // </FS:Trish>
    mReservedUniforms.push_back("heroProbes");
    mReservedUniforms.push_back("cloud_noise_texture");
    mReservedUniforms.push_back("cloud_noise_texture_next");
    mReservedUniforms.push_back("lightnorm");
    mReservedUniforms.push_back("sunlight_color");
    mReservedUniforms.push_back("ambient_color");
    mReservedUniforms.push_back("sky_hdr_scale");
    mReservedUniforms.push_back("sky_sunlight_scale");
    mReservedUniforms.push_back("sky_ambient_scale");
    mReservedUniforms.push_back("classic_mode");
    mReservedUniforms.push_back("blue_horizon");
    mReservedUniforms.push_back("blue_density");
    mReservedUniforms.push_back("haze_horizon");
    mReservedUniforms.push_back("haze_density");
    mReservedUniforms.push_back("cloud_shadow");
    mReservedUniforms.push_back("density_multiplier");
    mReservedUniforms.push_back("distance_multiplier");
    mReservedUniforms.push_back("max_y");
    mReservedUniforms.push_back("glow");
    mReservedUniforms.push_back("cloud_color");
    mReservedUniforms.push_back("cloud_pos_density1");
    mReservedUniforms.push_back("cloud_pos_density2");
    mReservedUniforms.push_back("cloud_scale");
    mReservedUniforms.push_back("gamma");
    mReservedUniforms.push_back("scene_light_strength");

    llassert(mReservedUniforms.size() == LLShaderMgr::SCENE_LIGHT_STRENGTH+1);

    mReservedUniforms.push_back("center");
    mReservedUniforms.push_back("size");
    mReservedUniforms.push_back("falloff");

    mReservedUniforms.push_back("box_center");
    mReservedUniforms.push_back("box_size");


    mReservedUniforms.push_back("minLuminance");
    mReservedUniforms.push_back("maxExtractAlpha");
    mReservedUniforms.push_back("lumWeights");
    mReservedUniforms.push_back("warmthWeights");
    mReservedUniforms.push_back("warmthAmount");
    mReservedUniforms.push_back("glowStrength");
    mReservedUniforms.push_back("glowDelta");
    mReservedUniforms.push_back("glowNoiseMap");

    llassert(mReservedUniforms.size() == LLShaderMgr::GLOW_NOISE_MAP+1);


    mReservedUniforms.push_back("minimum_alpha");
    mReservedUniforms.push_back("emissive_brightness");

    // Deferred
    mReservedUniforms.push_back("shadow_matrix");
    mReservedUniforms.push_back("env_mat");
    mReservedUniforms.push_back("shadow_clip");
    mReservedUniforms.push_back("sun_wash");
    mReservedUniforms.push_back("shadow_noise");
    mReservedUniforms.push_back("blur_size");
    mReservedUniforms.push_back("ssao_radius");
    mReservedUniforms.push_back("ssao_max_radius");
    mReservedUniforms.push_back("ssao_factor");
    mReservedUniforms.push_back("ssao_factor_inv");
    mReservedUniforms.push_back("ssao_effect_mat");
    mReservedUniforms.push_back("screen_res");
    mReservedUniforms.push_back("near_clip");
    mReservedUniforms.push_back("shadow_offset");
    mReservedUniforms.push_back("shadow_bias");
    mReservedUniforms.push_back("spot_shadow_bias");
    mReservedUniforms.push_back("spot_shadow_offset");
    mReservedUniforms.push_back("sun_dir");
    mReservedUniforms.push_back("moon_dir");
    mReservedUniforms.push_back("shadow_res");
    mReservedUniforms.push_back("proj_shadow_res");
    mReservedUniforms.push_back("depth_cutoff");
    mReservedUniforms.push_back("norm_cutoff");
    mReservedUniforms.push_back("shadow_target_width");
    mReservedUniforms.push_back("shadow_light_size"); // <FS:Trish/> Vulkanstorm aeb989bc58: PCSS

    // <FS:Trish> Vulkanstorm aeb989bc58: PCSS
    //llassert(mReservedUniforms.size() == LLShaderMgr::DEFERRED_SHADOW_TARGET_WIDTH + 1);
    llassert(mReservedUniforms.size() == LLShaderMgr::DEFERRED_SHADOW_LIGHT_SIZE + 1);
    // </FS:Trish>

    mReservedUniforms.push_back("iterationCount");
    // <FS:Trish> GCP
    //mReservedUniforms.push_back("rayStep");
    //mReservedUniforms.push_back("distanceBias");
    //mReservedUniforms.push_back("depthRejectBias");
    mReservedUniforms.push_back("maxThickness");
    mReservedUniforms.push_back("depthBias");
    // </FS:Trish>
    mReservedUniforms.push_back("glossySampleCount");
    mReservedUniforms.push_back("noiseSine");
    // <FS:Trish> GCP
    //mReservedUniforms.push_back("adaptiveStepMultiplier");
    mReservedUniforms.push_back("maxZDepth");
    mReservedUniforms.push_back("maxRoughness");
    // </FS:Trish>

    mReservedUniforms.push_back("modelview_delta");
    mReservedUniforms.push_back("inv_modelview_delta");
    mReservedUniforms.push_back("cube_snapshot");

    mReservedUniforms.push_back("tc_scale");
    mReservedUniforms.push_back("rcp_screen_res");
    mReservedUniforms.push_back("rcp_frame_opt");
    mReservedUniforms.push_back("rcp_frame_opt2");

    mReservedUniforms.push_back("focal_distance");
    mReservedUniforms.push_back("blur_constant");
    mReservedUniforms.push_back("tan_pixel_angle");
    mReservedUniforms.push_back("magnification");
    mReservedUniforms.push_back("max_cof");
    mReservedUniforms.push_back("res_scale");
    mReservedUniforms.push_back("dof_width");
    mReservedUniforms.push_back("dof_height");

    mReservedUniforms.push_back("depthMap");
    mReservedUniforms.push_back("shadowMap0");
    mReservedUniforms.push_back("shadowMap1");
    mReservedUniforms.push_back("shadowMap2");
    mReservedUniforms.push_back("shadowMap3");
    mReservedUniforms.push_back("shadowMap4");
    mReservedUniforms.push_back("shadowMap5");

    llassert(mReservedUniforms.size() == LLShaderMgr::DEFERRED_SHADOW5+1);

    // <FS:Trish> Vulkanstorm 0df59c8a39: PCSS
    mReservedUniforms.push_back("shadowDepth0");
    mReservedUniforms.push_back("shadowDepth1");
    mReservedUniforms.push_back("shadowDepth4");
    mReservedUniforms.push_back("shadowDepth5");

    llassert(mReservedUniforms.size() == LLShaderMgr::DEFERRED_SHADOW_DEPTH5+1);
    // </FS:Trish>

    mReservedUniforms.push_back("positionMap");
    mReservedUniforms.push_back("diffuseRect");
    mReservedUniforms.push_back("specularRect");
    mReservedUniforms.push_back("emissiveRect");
    mReservedUniforms.push_back("exposureMap");
    mReservedUniforms.push_back("brdfLut");
    mReservedUniforms.push_back("noiseMap");
    // <FS:Trish> Legacy Blinn-Phong LUT replaced by an analytic lobe (293e46686bb)
    //mReservedUniforms.push_back("lightFunc");
    // </FS:Trish>
    mReservedUniforms.push_back("lightMap");
    mReservedUniforms.push_back("bloomMap");
    mReservedUniforms.push_back("projectionMap");
    mReservedUniforms.push_back("norm_mat");

    mReservedUniforms.push_back("specular_color");
    mReservedUniforms.push_back("env_intensity");

    mReservedUniforms.push_back("matrixPalette");
    mReservedUniforms.push_back("translationPalette");
    // <FS:Trish> Rigged mesh skinning rewrite (ad57913d7d1)
    mReservedUniforms.push_back("matrixPaletteSize");
    mReservedUniforms.push_back("skin_origin");
    // </FS:Trish>

// <FS:CR> Import Vignette from Exodus
    mReservedUniforms.push_back("vignette");
// </FS:CR> Import Vignette from Exodus

    mReservedUniforms.push_back("screenTex");
    mReservedUniforms.push_back("screenDepth");
    mReservedUniforms.push_back("refTex");
    mReservedUniforms.push_back("exclusionTex");
    mReservedUniforms.push_back("eyeVec");
    mReservedUniforms.push_back("time");
    mReservedUniforms.push_back("waveDir1");
    mReservedUniforms.push_back("waveDir2");
    mReservedUniforms.push_back("lightDir");
    mReservedUniforms.push_back("specular");
    mReservedUniforms.push_back("lightExp");
    mReservedUniforms.push_back("waterFogColor");
    mReservedUniforms.push_back("waterFogColorLinear");
    mReservedUniforms.push_back("waterFogDensity");
    mReservedUniforms.push_back("waterFogKS");
    mReservedUniforms.push_back("refScale");
    mReservedUniforms.push_back("waterHeight");
    mReservedUniforms.push_back("waterPlane");
    mReservedUniforms.push_back("normScale");
    mReservedUniforms.push_back("fresnelScale");
    mReservedUniforms.push_back("fresnelOffset");
    mReservedUniforms.push_back("blurMultiplier");
    mReservedUniforms.push_back("sunAngle");
    mReservedUniforms.push_back("scaledAngle");
    mReservedUniforms.push_back("sunAngle2");

    mReservedUniforms.push_back("camPosLocal");
// [RLVa:KB] - @setsphere
    mReservedUniforms.push_back("rlvEffectMode");
    mReservedUniforms.push_back("rlvEffectParam1");
    mReservedUniforms.push_back("rlvEffectParam2");
    mReservedUniforms.push_back("rlvEffectParam3");
    mReservedUniforms.push_back("rlvEffectParam4");
    mReservedUniforms.push_back("rlvEffectParam5");
// [/RLV:KB]

    mReservedUniforms.push_back("gWindDir");
    mReservedUniforms.push_back("gSinWaveParams");
    mReservedUniforms.push_back("gGravity");

    mReservedUniforms.push_back("detail_0");
    mReservedUniforms.push_back("detail_1");
    mReservedUniforms.push_back("detail_2");
    mReservedUniforms.push_back("detail_3");

    mReservedUniforms.push_back("alpha_ramp");
    mReservedUniforms.push_back("paint_map");

    mReservedUniforms.push_back("detail_0_base_color");
    mReservedUniforms.push_back("detail_1_base_color");
    mReservedUniforms.push_back("detail_2_base_color");
    mReservedUniforms.push_back("detail_3_base_color");
    mReservedUniforms.push_back("detail_0_normal");
    mReservedUniforms.push_back("detail_1_normal");
    mReservedUniforms.push_back("detail_2_normal");
    mReservedUniforms.push_back("detail_3_normal");
    mReservedUniforms.push_back("detail_0_metallic_roughness");
    mReservedUniforms.push_back("detail_1_metallic_roughness");
    mReservedUniforms.push_back("detail_2_metallic_roughness");
    mReservedUniforms.push_back("detail_3_metallic_roughness");
    mReservedUniforms.push_back("detail_0_emissive");
    mReservedUniforms.push_back("detail_1_emissive");
    mReservedUniforms.push_back("detail_2_emissive");
    mReservedUniforms.push_back("detail_3_emissive");

    mReservedUniforms.push_back("baseColorFactors");
    mReservedUniforms.push_back("metallicFactors");
    mReservedUniforms.push_back("roughnessFactors");
    mReservedUniforms.push_back("emissiveColors");
    mReservedUniforms.push_back("minimum_alphas");

    mReservedUniforms.push_back("region_scale");

    mReservedUniforms.push_back("origin");
    mReservedUniforms.push_back("display_gamma");

    mReservedUniforms.push_back("inscatter");
    mReservedUniforms.push_back("sun_size");
    mReservedUniforms.push_back("fog_color");

    mReservedUniforms.push_back("transmittance_texture");
    mReservedUniforms.push_back("scattering_texture");
    mReservedUniforms.push_back("single_mie_scattering_texture");
    mReservedUniforms.push_back("irradiance_texture");
    mReservedUniforms.push_back("blend_factor");
    mReservedUniforms.push_back("moisture_level");
    mReservedUniforms.push_back("droplet_radius");
    mReservedUniforms.push_back("ice_level");
    mReservedUniforms.push_back("rainbow_map");
    mReservedUniforms.push_back("halo_map");
    mReservedUniforms.push_back("moon_brightness");
    mReservedUniforms.push_back("cloud_variance");
    mReservedUniforms.push_back("reflection_probe_ambiance");
    mReservedUniforms.push_back("max_probe_lod");
    mReservedUniforms.push_back("probe_strength");

    mReservedUniforms.push_back("sh_input_r");
    mReservedUniforms.push_back("sh_input_g");
    mReservedUniforms.push_back("sh_input_b");

    mReservedUniforms.push_back("sun_moon_glow_factor");
    mReservedUniforms.push_back("water_edge");
    mReservedUniforms.push_back("sun_up_factor");
    mReservedUniforms.push_back("moonlight_color");

    mReservedUniforms.push_back("debug_normal_draw_length");

    mReservedUniforms.push_back("edgesTex");
    mReservedUniforms.push_back("areaTex");
    mReservedUniforms.push_back("searchTex");
    mReservedUniforms.push_back("blendTex");
    // <FS:Beq> reserved uniforms for snapshot frame
    mReservedUniforms.push_back("border_color");
    mReservedUniforms.push_back("border_thickness");
    mReservedUniforms.push_back("frame_rect");
    // </FS:Beq>
    // <FS:Trish> Coloured shadows
    mReservedUniforms.push_back("coloredShadowMap0");
    mReservedUniforms.push_back("coloredShadowMap1");
    // </FS:Trish>
    // <FS:Trish> Water fog variation
    mReservedUniforms.push_back("fs_water_fog_noise");
    mReservedUniforms.push_back("fs_water_fog_vtw0");
    mReservedUniforms.push_back("fs_water_fog_vtw1");
    mReservedUniforms.push_back("fs_water_fog_vtw2");
    // </FS:Trish>
    // <FS:Trish> Bent normals and screen-space indirect light
    mReservedUniforms.push_back("fs_indirect_gi");
    mReservedUniforms.push_back("fs_indirect_bent");
    mReservedUniforms.push_back("fs_indirect_gi_history");
    mReservedUniforms.push_back("fs_indirect_bent_history");
    // </FS:Trish>
    mReservedUniforms.push_back("fs_fade_hide"); // <FS:Trish/> fade-in
    mReservedUniforms.push_back("fs_hero_planar"); // <FS:Trish/> planar mirror view

    mReservedUniforms.push_back("tonyMcMapfaceLut");

    // <ID:VolumetricClouds>
    mReservedUniforms.push_back("idCloudNoiseBase");
    mReservedUniforms.push_back("idCloudNoiseDetail");
    mReservedUniforms.push_back("idCloudWeather");
    mReservedUniforms.push_back("idCloudShadow");
    mReservedUniforms.push_back("idCloudScene");
    mReservedUniforms.push_back("idCloudDepth");
    mReservedUniforms.push_back("idCloudHistory");
    mReservedUniforms.push_back("idCloudHistoryDepth");
    mReservedUniforms.push_back("idCloudFroxel");
    mReservedUniforms.push_back("idCloudNoiseWisp");
    mReservedUniforms.push_back("idCloudLightCache");
    mReservedUniforms.push_back("idCloudNoiseCurl");
    // </ID:VolumetricClouds>
    mReservedUniforms.push_back("id_shelter_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_rain_scene_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_wet_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_ground_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_snow_detail_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_snow_color_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_snow_rough_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_snow_trail_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_snow_prints_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_lightning_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_aurora_across"); // <ID:Weather/>
    mReservedUniforms.push_back("id_aurora_slope"); // <ID:Weather/>
    mReservedUniforms.push_back("id_aurora_slow"); // <ID:Weather/>
    mReservedUniforms.push_back("id_aurora_light"); // <ID:Weather/>
    mReservedUniforms.push_back("id_aurora_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_avatar_snow_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_snow_base_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_snow_points_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_snow_point_ground_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_snow_cells_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_snow_pillow_map"); // <ID:Weather/>
    mReservedUniforms.push_back("id_snow_bank_map"); // <ID:Weather/>

    llassert(mReservedUniforms.size() == END_RESERVED_UNIFORMS);

    std::set<std::string> dupe_check;

    for (U32 i = 0; i < mReservedUniforms.size(); ++i)
    {
        if (dupe_check.find(mReservedUniforms[i]) != dupe_check.end())
        {
            LL_ERRS() << "Duplicate reserved uniform name found: " << mReservedUniforms[i] << LL_ENDL;
        }
        dupe_check.insert(mReservedUniforms[i]);
    }
}
