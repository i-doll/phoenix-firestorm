/**
 * @file fsmotionobjects.cpp
 * @brief FSRenderMotionVectorsObjects: the motion of moving objects and avatars over the camera motion.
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

// After the camera motion (fsmotionvectors.cpp, same frame point, later order), every draw of the main view's
// opaque G-buffer passes that moved since the last frame is drawn again into the motion target
// (fsMotionObjectsV/F.glsl), writing its own motion where it is the visible surface:
//  - draws with a model matrix (active drawables: moving objects, vehicles, attachments) whose matrix changed;
//  - rigged draws whose palette was rebuilt (MatrixPaletteCache::mFSBuildSerial: joints moved) or whose
//    model matrix changed, skinned with this frame's palette and last frame's.
// Last frame's state is kept here per model matrix (the drawable's, by address) and per avatar and skin, for
// the draws seen in the last frame; a draw seen for the first time keeps the camera motion for a frame.
// The draws come from the cull result's render maps, so it doesn't matter whether the G-buffer drew them the
// stock way, with skin-once, the palette buffer or the GPU-driven multi-draws: this program doesn't ask for
// object skinning (LLGLSLShader::mFeatures), so none of those paths touch its draws.
//  - the classic avatar body (LLViewerJointMesh::drawShape): its draws and palettes are recorded while the
//    main view's G-buffer draws them (noteAvatarPalette, noteAvatarDraw) and drawn again with last frame's
//    palette of the same mesh. Its palettes hold the view, so last frame's lands in last frame's eye space.
//  - blended draws (the culled alpha groups' PASS_ALPHA and PASS_ALPHA_RIGGED lists: hair, sheer clothing, blended
//    leaves), every frame whether they moved or not, last: not in the depth, so the camera motion under them is the
//    background's. Where their diffuse alpha is at least half and they aren't behind the G-buffer's surface
//    (FS_MVO_ALPHA).
//  - flexible prims (LLDrawInfo::mFSFlexi): their vertices are rebuilt on the CPU as they sway, under a model matrix
//    that needn't change. After each motion pass their position range is copied into a buffer of their own; the
//    next frame reads it by gl_VertexID as last frame's positions (FS_MVO_FLEXI). The first frame a flexi draw is
//    seen (or its vertex buffer or range changed) it keeps the camera motion.
//  - avatar impostor cards (LLVOAvatar::renderImpostor), recorded while the G-buffer draws them (noteImpostorDraw) and
//    drawn again with last frame's card (FS_MVO_IMPOSTOR): every frame, as the card also turns with the camera.
// Trees and grass need nothing: neither moves after it is built (LLVOTree's trunk bend is never updated, grass is
// rebuilt only with its terrain patch). Not covered yet: the classic skirt's wind, particles.

#include "llviewerprecompiledheaders.h"

#include "fsrender/gbuffer/fsmotionvectors.h"

#include "fsrender/core/fsframedata.h"
#include "fsrender/core/fsgpu.h"
#include "fsrender/core/fsframehooks.h"
#include "fsrender/core/fsrenderlifecycle.h"
#include "fsrender/core/fstargetutil.h"
#include "fsrender/post/fsfsr.h"
#include "fsrender/post/fstaa.h"

#include "lldrawpool.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llskinningutil.h"
#include "llspatialpartition.h"
#include "llvertexbuffer.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"
#include "llviewertexture.h"
#include "llvoavatar.h"
#include "llcontrolavatar.h"
#include "llvovolume.h"
#include "llappviewer.h"
#include "llfetchedgltfmaterial.h"
#include "pipeline.h"

#include "glm/gtc/type_ptr.hpp"

#include <cstring>
#include <unordered_map>

namespace
{
    // The opaque G-buffer pass types; each one's rigged type is the next
    const U32 OPAQUE_TYPES[] = {
        LLRenderPass::PASS_SIMPLE,
        LLRenderPass::PASS_FULLBRIGHT,
        LLRenderPass::PASS_FULLBRIGHT_SHINY,
        LLRenderPass::PASS_SHINY,
        LLRenderPass::PASS_BUMP,
        LLRenderPass::PASS_MATERIAL,
        LLRenderPass::PASS_MATERIAL_ALPHA_MASK,
        LLRenderPass::PASS_MATERIAL_ALPHA_EMISSIVE,
        LLRenderPass::PASS_SPECMAP,
        LLRenderPass::PASS_SPECMAP_MASK,
        LLRenderPass::PASS_SPECMAP_EMISSIVE,
        LLRenderPass::PASS_NORMMAP,
        LLRenderPass::PASS_NORMMAP_MASK,
        LLRenderPass::PASS_NORMMAP_EMISSIVE,
        LLRenderPass::PASS_NORMSPEC,
        LLRenderPass::PASS_NORMSPEC_MASK,
        LLRenderPass::PASS_NORMSPEC_EMISSIVE,
        LLRenderPass::PASS_ALPHA_MASK,
        LLRenderPass::PASS_FULLBRIGHT_ALPHA_MASK,
        LLRenderPass::PASS_GLTF_PBR,
        LLRenderPass::PASS_GLTF_PBR_ALPHA_MASK,
    };

    struct Program
    {
        LLGLSLShader mShader;
        bool mTried = false;
        GLint mLocPaletteSize = -1;
        GLint mLocSkinOrigin = -1;
        GLint mLocPrevSkinOrigin = -1;
        GLint mLocAvatar = -1;
        GLint mLocAvatarPrev = -1;
        GLint mLocPrevProj = -1;
        GLint mLocImpPrev = -1;         // impostors: last frame's card
        GLint mLocImpDepth = -1;        // impostors: as impostorF.glsl's fs_imp_depth
        GLint mLocImpDepthMap = -1;
    };
    enum Kind { KIND_STATIC, KIND_RIGGED, KIND_AVATAR, KIND_ALPHA_STATIC, KIND_ALPHA_RIGGED, KIND_FLEXI, KIND_ALPHA_FLEXI,
                KIND_ALPHA_RIGGED_MASK, KIND_IMPOSTOR };
    Program sStatic;
    Program sRigged;
    Program sAvatar;
    Program sAlphaStatic;   // blended draws (FS_MVO_ALPHA): their diffuse alpha instead of the depth match
    Program sAlphaRigged;
    Program sFlexi;         // flexible prims: last frame's positions from their history buffer (FS_MVO_FLEXI)
    Program sAlphaFlexi;
    // How much of each pixel rigged alpha that wrote its own motion covers (FSMotionVectors::riggedAlphaMask, R8): its
    // draws again with FS_MVO_MASK, their coverage blended together. FSR's reactive mask and TAA leave the pixels it
    // covers nearly whole to the history their motion vectors describe; soft edges stay reactive.
    Program sAlphaRiggedMask;
    Program sImpostor;      // avatar impostor cards (FS_MVO_IMPOSTOR)
    LLRenderTarget* sAlphaMask = nullptr;
    U32 sAlphaMaskFrame = 0;

    // ---- flexible prims: last frame's positions ----
    constexpr GLuint FLEXI_BINDING = 7;     // storage buffer binding, bound for the flexi draws only
    LLStaticHashedString sFlexiFirst("fs_mvo_flexi_first");
    struct FlexiKey
    {
        const LLVertexBuffer* mVB;
        U32 mStart;
        U64 mOwner;
        bool operator==(const FlexiKey& o) const { return mVB == o.mVB && mStart == o.mStart && mOwner == o.mOwner; }
    };
    struct FlexiKeyHash
    {
        size_t operator()(const FlexiKey& k) const
        {
            return std::hash<const void*>()(k.mVB) ^ ((size_t)k.mStart * 0x9E3779B1u) ^ (size_t)(k.mOwner * 0x9E3779B97F4A7C15ull);
        }
    };
    struct FlexiState
    {
        FSGPUBuffer mBuffer;    // the positions (vec4) of mStart..mEnd as the last motion pass saw them
        GLsizeiptr mCapacity = 0;
        U32 mEnd = 0;
        U32 mFrame = 0;         // the frame they are of; 0: none yet
        U32 mSeen = 0;          // the last frame this draw was seen
    };
    std::unordered_map<FlexiKey, FlexiState, FlexiKeyHash> sFlexis;

    void release_flexis()
    {
        for (auto& f : sFlexis)
        {
            f.second.mBuffer.release();
        }
        sFlexis.clear();
    }

    // The rigged programs' two palettes: one uniform buffer, orphaned for each skin drawn and written with only the
    // joints that skin has (the shader indexes no others), not the whole maximum for both halves
    constexpr GLuint PALETTE_BINDING = 12;  // past LLGLSLShader's UB_* blocks (0 to 4), below the fork's (13 to 15)
    FSGPUBuffer sPaletteBuffer;

    void upload_palettes(const std::vector<F32>& cur, const std::vector<F32>& prev)
    {
        const size_t joint_floats = 12;
        const size_t max_joints = (size_t)LLSkinningUtil::getMaxJointCount();
        const size_t half = max_joints * joint_floats;
        sPaletteBuffer.allocate(half * 2 * sizeof(F32), FSGPU::BUFFER_UNIFORM | FSGPU::BUFFER_UPLOAD, nullptr, GL_STREAM_DRAW);
        const size_t cur_floats = llmin(cur.size(), half);
        const size_t prev_floats = llmin(prev.size(), half);
        if (cur_floats)
        {
            sPaletteBuffer.upload(0, cur_floats * sizeof(F32), cur.data());
        }
        if (prev_floats)
        {
            sPaletteBuffer.upload(half * sizeof(F32), prev_floats * sizeof(F32), prev.data());
        }
        glBindBufferBase(GL_UNIFORM_BUFFER, PALETTE_BINDING, sPaletteBuffer.name());
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
    }

    LLStaticHashedString sModelView("fs_mvo_modelview");
    LLStaticHashedString sPrevModelView("fs_mvo_prev_modelview");
    LLStaticHashedString sDepthProj("fs_mvo_depth_proj");
    LLStaticHashedString sProj("fs_mvo_proj");
    LLStaticHashedString sEyeToPrevClip("fs_mvo_eye_to_prev_clip");
    LLStaticHashedString sInvDepthProj("fs_mvo_inv_depth_proj");
    LLStaticHashedString sSize("fs_mvo_size");
    LLStaticHashedString sTexMatrix("fs_mvo_tex_matrix");
    LLStaticHashedString sAlphaFactor("fs_mvo_alpha_factor");

    // A blended draw's texture matrix and material alpha, for its alpha test
    void set_alpha_inputs(LLGLSLShader& shader, LLDrawInfo& params)
    {
        const glm::mat4 tex = params.mTextureMatrix ? glm::make_mat4((const F32*)params.mTextureMatrix->mMatrix) : glm::mat4(1.f);
        shader.uniformMatrix4fv(sTexMatrix, 1, GL_FALSE, glm::value_ptr(tex));
        const F32 factor = params.mGLTFMaterial.notNull() ? params.mGLTFMaterial->mBaseColor.mV[VW] : 1.f;
        shader.uniform1f(sAlphaFactor, factor);
    }

    // ---- last frame's state ----
    struct ModelState
    {
        glm::mat4 mCur{ 1.f };
        glm::mat4 mPrev{ 1.f };
        U32 mFrame = 0;         // FSFrameData::mFrame of mCur
        bool mHasPrev = false;  // mPrev is the last frame's
    };
    // By the model matrix's address and its batch's owner (LLDrawInfo::mFSOwner): an address reused by another object
    // starts without history
    struct ModelKey
    {
        const LLMatrix4* mMatrix;
        U64 mOwner;
        bool operator==(const ModelKey& o) const { return mMatrix == o.mMatrix && mOwner == o.mOwner; }
    };
    struct ModelKeyHash
    {
        size_t operator()(const ModelKey& k) const { return std::hash<const void*>()(k.mMatrix) ^ (size_t)(k.mOwner * 0x9E3779B97F4A7C15ull); }
    };
    std::unordered_map<ModelKey, ModelState, ModelKeyHash> sModels;

    // By the avatar's id, not its address: a new avatar can be allocated where one that left was
    struct SkinKey
    {
        LLUUID mAvatar;
        U64 mHash;
        bool operator==(const SkinKey& o) const { return mAvatar == o.mAvatar && mHash == o.mHash; }
    };
    struct SkinKeyHash
    {
        size_t operator()(const SkinKey& k) const
        {
            return (size_t)k.mAvatar.getDigest64() ^ (size_t)(k.mHash * 0x9E3779B97F4A7C15ull);
        }
    };

    // A move this long in one frame is a teleport of the object (or something reusing an address with the same owner
    // id): no motion, the camera's stands.
    constexpr F32 MAX_FRAME_MOVE = 20.f;    // metres
    struct SkinState
    {
        std::vector<F32> mCur;      // 12 floats a joint, as uploaded (MatrixPaletteCache::mGLMp)
        std::vector<F32> mPrev;
        LLVector3 mCurOrigin;
        LLVector3 mPrevOrigin;
        U32 mCurSerial = 0;
        U32 mPrevSerial = 0;
        U32 mFrame = 0;
        bool mHasPrev = false;
    };
    std::unordered_map<SkinKey, SkinState, SkinKeyHash> sSkins;

    // ---- the classic avatar body, recorded during the G-buffer ----
    constexpr size_t AV_FLOATS = 45 * 4;
    struct AvatarDraw
    {
        const void* mMesh;
        U64 mAvatar;
        LLPointer<LLVertexBuffer> mVB;
        U32 mStart, mEnd, mCount, mOffset;
        size_t mPalette;            // index of its palette in sAvPalettes, in AV_FLOATS
    };
    std::vector<F32> sAvPalettes;   // this frame's, AV_FLOATS each
    std::vector<AvatarDraw> sAvDraws;
    S64 sAvCurrent = -1;            // the palette the next weighted draws use
    U32 sAvFrame = 0;               // the frame being recorded
    U32 sAvClosed = 0;              // the frame whose motion pass ran: nothing more is recorded for it
    struct AvatarState
    {
        std::vector<F32> mCur;
        std::vector<F32> mPrev;
        U32 mFrame = 0;
        bool mHasPrev = false;
    };
    struct AvatarKey
    {
        const void* mMesh;
        U64 mAvatar;    // the avatar's id: a mesh address reused by another avatar starts without history
        bool operator==(const AvatarKey& o) const { return mMesh == o.mMesh && mAvatar == o.mAvatar; }
    };
    struct AvatarKeyHash
    {
        size_t operator()(const AvatarKey& k) const { return std::hash<const void*>()(k.mMesh) ^ (size_t)(k.mAvatar * 0x9E3779B97F4A7C15ull); }
    };
    std::unordered_map<AvatarKey, AvatarState, AvatarKeyHash> sAvStates;

    // ---- impostor cards, recorded during the G-buffer ----
    struct ImpostorDraw
    {
        LLPointer<LLVOAvatar> mAvatar;
        LLVector3 mCentre, mLeft, mUp;  // LLVOAvatar::fsImpostorCard
        bool mWithDepth;
    };
    std::vector<ImpostorDraw> sImpDraws;    // of sAvFrame
    struct ImpostorState
    {
        LLVector3 mCentre, mLeft, mUp;
        U32 mFrame = 0;
    };
    std::unordered_map<LLUUID, ImpostorState> sImpStates;

    bool enabled()
    {
        static LLCachedControl<bool> on(gSavedSettings, "FSRenderMotionVectorsObjects", true);
        return on && FSMotionVectors::enabled();
    }

    // The main view's G-buffer of this frame is being drawn, before its motion pass
    bool recording_avatars()
    {
        const FSFrameData& f = FSFrameData::get();
        if (!f.mActive || f.mFrame == sAvClosed || !enabled() || !FSFrameData::isScenePass() ||
            !LLPipeline::sRenderDeferred || LLPipeline::isAvatarOnlyRender())
        {
            return false;
        }
        if (f.mFrame != sAvFrame)
        {
            sAvFrame = f.mFrame;
            sAvPalettes.clear();
            sAvDraws.clear();
            sImpDraws.clear();
            sAvCurrent = -1;
        }
        return true;
    }

    void reset_program(Program& prog)
    {
        prog.mShader.unload();
        prog.mTried = false;
        prog.mLocPaletteSize = -1;
        prog.mLocSkinOrigin = prog.mLocPrevSkinOrigin = -1;
        prog.mLocAvatar = prog.mLocAvatarPrev = prog.mLocPrevProj = -1;
        prog.mLocImpPrev = prog.mLocImpDepth = prog.mLocImpDepthMap = -1;
    }

    void unload_programs()
    {
        reset_program(sStatic);
        reset_program(sRigged);
        reset_program(sAvatar);
        reset_program(sAlphaStatic);
        reset_program(sAlphaRigged);
        reset_program(sFlexi);
        reset_program(sAlphaFlexi);
        reset_program(sAlphaRiggedMask);
        reset_program(sImpostor);
    }

    bool sHeld = false;     // the pass ran with motion vectors on: its targets, buffers and caches may hold memory

    void release_gl()
    {
        sHeld = false;
        unload_programs();
        sModels.clear();
        sSkins.clear();
        sAvStates.clear();
        sAvDraws.clear();
        sAvPalettes.clear();
        sAvCurrent = -1;
        sImpDraws.clear();
        sImpStates.clear();
        release_flexis();
        fsDeleteTarget(sAlphaMask);
        sAlphaMaskFrame = 0;
        sPaletteBuffer.release();
    }

    // Built on first use, after each shader load: the global defines (REVERSE_Z) are those of the G-buffer
    bool ensure(Program& prog, Kind kind)
    {
        const bool rigged = kind == KIND_RIGGED || kind == KIND_ALPHA_RIGGED || kind == KIND_ALPHA_RIGGED_MASK;
        const bool alpha = kind == KIND_ALPHA_STATIC || kind == KIND_ALPHA_RIGGED || kind == KIND_ALPHA_FLEXI || kind == KIND_ALPHA_RIGGED_MASK;
        const bool flexi = kind == KIND_FLEXI || kind == KIND_ALPHA_FLEXI;
        if (prog.mTried)
        {
            return prog.mShader.isComplete();
        }
        prog.mTried = true;
        LLGLSLShader& shader = prog.mShader;
        shader.mName = kind == KIND_ALPHA_RIGGED_MASK ? "FS Motion Vectors Rigged Alpha Mask" : kind == KIND_ALPHA_RIGGED ? "FS Motion Vectors Rigged Alpha" : kind == KIND_ALPHA_STATIC ? "FS Motion Vectors Objects Alpha"
                     : kind == KIND_ALPHA_FLEXI ? "FS Motion Vectors Flexi Alpha" : kind == KIND_FLEXI ? "FS Motion Vectors Flexi"
                     : rigged ? "FS Motion Vectors Rigged" : kind == KIND_AVATAR ? "FS Motion Vectors Avatars"
                     : kind == KIND_IMPOSTOR ? "FS Motion Vectors Impostors" : "FS Motion Vectors Objects";
        shader.mShaderFiles.clear();
        shader.clearPermutations();
        shader.mShaderFiles.push_back(std::make_pair("deferred/fsMotionObjectsV.glsl", GL_VERTEX_SHADER));
        shader.mShaderFiles.push_back(std::make_pair("deferred/fsMotionObjectsF.glsl", GL_FRAGMENT_SHADER));
        if (rigged)
        {
            shader.addPermutation("FS_MVO_RIGGED", "1");
            // the shader manager defines it only for programs with object skinning, which this one isn't
            shader.addPermutation("MAX_JOINTS_PER_MESH_OBJECT", std::to_string(LLSkinningUtil::getMaxJointCount()));
        }
        else if (kind == KIND_AVATAR)
        {
            shader.addPermutation("FS_MVO_AVATAR", "1");
        }
        else if (flexi)
        {
            shader.addPermutation("FS_MVO_FLEXI", "1");
        }
        else if (kind == KIND_IMPOSTOR)
        {
            shader.addPermutation("FS_MVO_IMPOSTOR", "1");
        }
        if (alpha)
        {
            shader.addPermutation("FS_MVO_ALPHA", "1");
            // Rigged alpha (hair, clothing layers) writes its depth down to almost no alpha (the stock rigged pass, the
            // OIT depth pass), and FSR takes each pixel's motion from the nearest depth around it: its motion must cover
            // the same pixels, or a soft hair edge (depth: the hair, motion: the background swinging past as the avatar
            // turns) jumped and shook. Other blended draws write no depth: where mostly opaque, as before.
            shader.addPermutation("FS_MVO_ALPHA_CUT", (kind == KIND_ALPHA_RIGGED || kind == KIND_ALPHA_RIGGED_MASK) ? "0.05" : "0.5");
        }
        if (kind == KIND_ALPHA_RIGGED_MASK)
        {
            shader.addPermutation("FS_MVO_MASK", "1");
        }
        else if (kind == KIND_ALPHA_RIGGED)
        {
            shader.addPermutation("FS_MVO_MASK_OUT", "1"); // the rigged alpha mask with the motion, when attached
        }
        shader.mShaderLevel = LLViewerShaderMgr::instance()->getShaderLevel(LLViewerShaderMgr::SHADER_DEFERRED);
        if (!shader.createShader())
        {
            LL_WARNS("ShaderLoading") << shader.mName << " failed to build, "
                                      << (kind == KIND_STATIC || kind == KIND_ALPHA_STATIC ? "moving objects keep"
                                          : flexi ? "flexible prims keep" : kind == KIND_IMPOSTOR ? "impostors keep" : "avatars keep")
                                      << " the camera motion" << LL_ENDL;
            shader.unload();
            return false;
        }
        if (rigged)
        {
            const GLuint block = glGetUniformBlockIndex(shader.mProgramObject, "FSMotionPalettes");
            if (block != GL_INVALID_INDEX)
            {
                glUniformBlockBinding(shader.mProgramObject, block, PALETTE_BINDING);
            }
            prog.mLocPaletteSize = glGetUniformLocation(shader.mProgramObject, "fs_mvo_palette_size");
            prog.mLocSkinOrigin = glGetUniformLocation(shader.mProgramObject, "fs_mvo_skin_origin");
            prog.mLocPrevSkinOrigin = glGetUniformLocation(shader.mProgramObject, "fs_mvo_prev_skin_origin");
        }
        else if (flexi)
        {
            const GLuint block = glGetProgramResourceIndex(shader.mProgramObject, GL_SHADER_STORAGE_BLOCK, "FSMotionFlexiPrev");
            if (block != GL_INVALID_INDEX)
            {
                glShaderStorageBlockBinding(shader.mProgramObject, block, FLEXI_BINDING);
            }
        }
        else if (kind == KIND_AVATAR)
        {
            prog.mLocAvatar = glGetUniformLocation(shader.mProgramObject, "fs_mvo_av");
            prog.mLocAvatarPrev = glGetUniformLocation(shader.mProgramObject, "fs_mvo_av_prev");
            prog.mLocPrevProj = glGetUniformLocation(shader.mProgramObject, "fs_mvo_prev_proj");
        }
        else if (kind == KIND_IMPOSTOR)
        {
            prog.mLocImpPrev = glGetUniformLocation(shader.mProgramObject, "fs_mvo_imp_prev");
            prog.mLocImpDepth = glGetUniformLocation(shader.mProgramObject, "fs_imp_depth");
            prog.mLocImpDepthMap = glGetUniformLocation(shader.mProgramObject, "fs_impostor_depth");
        }
        return true;
    }

    // This frame's and last frame's matrix of a model matrix; the first visit of a frame moves it on
    const ModelState& visit_model(const LLMatrix4* m, U64 owner, U32 frame)
    {
        ModelState& s = sModels[ModelKey{ m, owner }];
        if (s.mFrame != frame)
        {
            s.mHasPrev = s.mFrame != 0 && s.mFrame + 1 == frame;
            s.mPrev = s.mCur;
            s.mCur = glm::make_mat4((const F32*)m->mMatrix);
            s.mFrame = frame;
            if (s.mHasPrev && glm::length(glm::vec3(s.mCur[3]) - glm::vec3(s.mPrev[3])) > MAX_FRAME_MOVE)
            {
                s.mHasPrev = false;
            }
        }
        return s;
    }

    bool model_moved(const ModelState& s)
    {
        return s.mHasPrev && std::memcmp(&s.mCur, &s.mPrev, sizeof(glm::mat4)) != 0;
    }

    // As visit_model, for a skin's palette (built this frame by the G-buffer's draws)
    const SkinState* visit_skin(LLVOAvatar* avatar, const LLMeshSkinInfo* skin, U32 frame)
    {
        const LLVOAvatar::MatrixPaletteCache& mpc = avatar->updateSkinInfoMatrixPalette(skin);
        const size_t count = mpc.mMatrixPalette.size();
        if (count == 0 || mpc.mGLMp.size() < count * 12)
        {
            return nullptr;
        }
        SkinState& s = sSkins[SkinKey{ avatar->getID(), skin->mHash }];
        if (s.mFrame != frame)
        {
            s.mHasPrev = s.mFrame != 0 && s.mFrame + 1 == frame;
            s.mPrev.swap(s.mCur);
            s.mPrevOrigin = s.mCurOrigin;
            s.mPrevSerial = s.mCurSerial;
            s.mCur.assign(mpc.mGLMp.begin(), mpc.mGLMp.begin() + count * 12);
            s.mCurOrigin = mpc.mSkinOrigin;
            s.mCurSerial = mpc.mFSBuildSerial;
            s.mFrame = frame;
            if (s.mPrev.size() != s.mCur.size())
            {
                s.mHasPrev = false;
            }
        }
        return &s;
    }

    // Drops what wasn't seen in the last two frames, now and then
    void prune(U32 frame)
    {
        if ((frame & 127) != 0)
        {
            return;
        }
        for (auto it = sModels.begin(); it != sModels.end();)
        {
            it = (it->second.mFrame + 2 < frame) ? sModels.erase(it) : std::next(it);
        }
        for (auto it = sSkins.begin(); it != sSkins.end();)
        {
            it = (it->second.mFrame + 2 < frame) ? sSkins.erase(it) : std::next(it);
        }
    }

    void set_common(LLGLSLShader& shader, const FSMotionVectors::Matrices& mx, LLRenderTarget& gbuffer)
    {
        shader.uniformMatrix4fv(sDepthProj, 1, GL_FALSE, glm::value_ptr(mx.mDepthProj));
        shader.uniformMatrix4fv(sProj, 1, GL_FALSE, glm::value_ptr(mx.mProj));
        shader.uniformMatrix4fv(sEyeToPrevClip, 1, GL_FALSE, glm::value_ptr(mx.mEyeToPrevClip));
        shader.uniformMatrix4fv(sInvDepthProj, 1, GL_FALSE, glm::value_ptr(mx.mInvDepthProj));
        shader.uniform2f(sSize, (F32)gbuffer.getWidth(), (F32)gbuffer.getHeight());
        shader.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &gbuffer, true, LLTexUnit::TFO_POINT);
    }

    // model null: the draw's vertices are in agent space (view alone)
    void set_model(LLGLSLShader& shader, const FSMotionVectors::Matrices& mx, const ModelState* model)
    {
        const glm::mat4 cur = model ? mx.mView * model->mCur : mx.mView;
        const glm::mat4 prev = model ? mx.mView * (model->mHasPrev ? model->mPrev : model->mCur) : mx.mView;
        shader.uniformMatrix4fv(sModelView, 1, GL_FALSE, glm::value_ptr(cur));
        shader.uniformMatrix4fv(sPrevModelView, 1, GL_FALSE, glm::value_ptr(prev));
    }

    void draw(LLDrawInfo& params)
    {
        params.mVertexBuffer->setBuffer();
        params.mVertexBuffer->drawRange(LLRender::TRIANGLES, params.mStart, params.mEnd, params.mCount, params.mOffset);
    }

    // Each draw of the opaque render maps, or (alpha) of the culled alpha groups' blended lists
    template <typename F>
    void for_each_draw(LLPipeline& pipe, bool rigged, bool alpha, F&& fn)
    {
        if (alpha)
        {
            // postSort lists the groups with rigged blended draws apart (pushRiggedAlphaGroup): the alpha groups hold
            // only those that also have unrigged ones, and hair in any other group wrote no motion of its own
            const U32 type = rigged ? LLRenderPass::PASS_ALPHA_RIGGED : LLRenderPass::PASS_ALPHA;
            const LLCullResult::sg_iterator first = rigged ? pipe.beginRiggedAlphaGroups() : pipe.beginAlphaGroups();
            const LLCullResult::sg_iterator last = rigged ? pipe.endRiggedAlphaGroups() : pipe.endAlphaGroups();
            for (LLCullResult::sg_iterator i = first, end = last; i != end; ++i)
            {
                LLSpatialGroup* group = *i;
                if (!group || group->isDead())
                {
                    continue;
                }
                auto draws = group->mDrawMap.find(type);
                if (draws == group->mDrawMap.end())
                {
                    continue;
                }
                for (LLDrawInfo* params : draws->second)
                {
                    if (params)
                    {
                        fn(*params);
                    }
                }
            }
            return;
        }
        for (U32 type : OPAQUE_TYPES)
        {
            const U32 t = rigged ? type + 1 : type;
            auto* end = pipe.endRenderMap(t);
            for (LLCullResult::drawinfo_iterator i = pipe.beginRenderMap(t); i != end;)
            {
                LLDrawInfo* params = *i;
                LLCullResult::increment_iterator(i, end);
                if (params)
                {
                    fn(*params);
                }
            }
        }
    }

    // A blended draw's diffuse texture, whose alpha decides where it is the surface seen; null: no test possible
    LLViewerTexture* alpha_texture(LLDrawInfo& params)
    {
        if (params.mTexture.notNull())
        {
            return params.mTexture.get();
        }
        if (params.mGLTFMaterial.notNull() && params.mGLTFMaterial->mBaseColorTexture.notNull())
        {
            return params.mGLTFMaterial->mBaseColorTexture.get();
        }
        return nullptr;
    }

    // Whether the camera moved since the last frame (not only turned): then a point's motion on screen depends on its
    // depth. A tenth of a millimetre: below that the difference is far under a pixel.
    bool camera_translated()
    {
        const FSFrameData& f = FSFrameData::get();
        if (!f.mHasPrevCamera || f.mOriginShifted || f.mCameraCut)
        {
            return true;
        }
        return dist_vec_squared(f.mCamera.mOrigin, f.mPrevCamera.mOrigin) > 1e-8f;
    }

    void draw_objects(LLPipeline& pipe, Program& prog, bool alpha, bool skip_flexi, const FSMotionVectors::Matrices& mx,
                      LLRenderTarget& gbuffer, U32 frame)
    {
        LLGLSLShader& shader = prog.mShader;
        shader.bind();
        set_common(shader, mx, gbuffer);
        const LLMatrix4* last_matrix = nullptr;
        bool have_matrix = false;
        // Only a camera that moved makes the motion depend on depth: turning on the spot (or holding still) moves
        // every point on screen the same, so the camera motion under a blended draw is its own then
        const bool camera_moved = alpha && camera_translated();
        for_each_draw(pipe, false, alpha, [&](LLDrawInfo& params)
        {
            if (!params.mCount || !params.mVertexBuffer || (skip_flexi && params.mFSFlexi))
            {
                return;     // flexi: draw_flexis
            }
            // Opaque draws that didn't move (no model matrix: static, its vertices are where they were) have the
            // camera motion of their own depth already. Blended draws aren't in that depth: the camera motion under
            // them is the surface behind's, which differs from theirs whenever the camera moves sideways (turning
            // around your avatar), and frame generation's in-between frame then swung blended leaves and alpha
            // attachments with the background and back. So a blended draw writes its own, moved or not, whenever
            // the camera moved.
            const ModelState* model = params.mModelMatrix ? &visit_model(params.mModelMatrix, params.mFSOwner, frame) : nullptr;
            const bool moved = model && model_moved(*model);
            if (!moved && !(alpha && camera_moved))
            {
                return;
            }
            LLViewerTexture* tex = alpha ? alpha_texture(params) : nullptr;
            if (alpha && !tex)
            {
                return;
            }
            if (!have_matrix || params.mModelMatrix != last_matrix)
            {
                have_matrix = true;
                last_matrix = params.mModelMatrix;
                set_model(shader, mx, model);
            }
            if (tex)
            {
                shader.bindTexture(LLShaderMgr::DIFFUSE_MAP, tex);
                set_alpha_inputs(shader, params);
            }
            draw(params);
        });
        if (alpha)
        {
            shader.unbindTexture(LLShaderMgr::DIFFUSE_MAP);
        }
        shader.unbindTexture(LLShaderMgr::DEFERRED_DEPTH);
    }

    // Flexible prims: this frame's positions against the ones the last motion pass copied. Returns the draws whose
    // positions are to be copied once every program is done (copy_flexis).
    struct FlexiCopy
    {
        FlexiState* mState;
        U32 mSrcBuffer;
        U32 mSrcOffset;
        U32 mEnd;
        GLsizeiptr mBytes;
    };
    void draw_flexis(LLPipeline& pipe, Program& prog, bool alpha, const FSMotionVectors::Matrices& mx, LLRenderTarget& gbuffer,
                     U32 frame, std::vector<FlexiCopy>& copies)
    {
        LLGLSLShader& shader = prog.mShader;
        shader.bind();
        set_common(shader, mx, gbuffer);
        bool bound = false;
        for_each_draw(pipe, false, alpha, [&](LLDrawInfo& params)
        {
            if (!params.mFSFlexi || !params.mCount || !params.mVertexBuffer || params.mEnd < params.mStart)
            {
                return;
            }
            U32 src_buffer = 0;
            U32 src_offset = 0;
            params.mVertexBuffer->fsAttributeLocation(LLVertexBuffer::TYPE_VERTEX, src_buffer, src_offset);
            if (!src_buffer)
            {
                return;
            }
            FlexiState& st = sFlexis[FlexiKey{ params.mVertexBuffer.get(), params.mStart, params.mFSOwner }];
            if (st.mSeen == frame)
            {
                return;     // drawn already this frame (one batch in two passes' lists)
            }
            st.mSeen = frame;
            const U32 stride = LLVertexBuffer::sTypeSize[LLVertexBuffer::TYPE_VERTEX];
            copies.push_back({ &st, src_buffer, src_offset + params.mStart * stride, params.mEnd,
                               (GLsizeiptr)(params.mEnd - params.mStart + 1) * stride });
            const bool have_prev = st.mFrame != 0 && st.mFrame + 1 == frame && st.mEnd == params.mEnd;
            if (!have_prev)
            {
                return;     // the camera motion this frame
            }
            LLViewerTexture* tex = alpha ? alpha_texture(params) : nullptr;
            if (alpha && !tex)
            {
                return;
            }
            const ModelState* model = params.mModelMatrix ? &visit_model(params.mModelMatrix, params.mFSOwner, frame) : nullptr;
            set_model(shader, mx, model);
            shader.uniform1i(sFlexiFirst, (S32)params.mStart);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, FLEXI_BINDING, st.mBuffer.name());
            bound = true;
            if (tex)
            {
                shader.bindTexture(LLShaderMgr::DIFFUSE_MAP, tex);
                set_alpha_inputs(shader, params);
            }
            draw(params);
        });
        if (bound)
        {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, FLEXI_BINDING, 0);
        }
        if (alpha)
        {
            shader.unbindTexture(LLShaderMgr::DIFFUSE_MAP);
        }
        shader.unbindTexture(LLShaderMgr::DEFERRED_DEPTH);
    }

    // After the draws: this frame's positions become the next frame's last ones
    void copy_flexis(const std::vector<FlexiCopy>& copies, U32 frame)
    {
        for (const FlexiCopy& c : copies)
        {
            FlexiState& st = *c.mState;
            if (st.mCapacity < c.mBytes)
            {
                // read by the motion shader's storage block, written by the copy below
                st.mBuffer.release();
                st.mBuffer.allocate((size_t)c.mBytes, FSGPU::BUFFER_STORAGE | FSGPU::BUFFER_COPY_DST, nullptr, GL_DYNAMIC_COPY);
                st.mCapacity = c.mBytes;
            }
            st.mBuffer.copyFrom(c.mSrcBuffer, c.mSrcOffset, 0, (size_t)c.mBytes);
            st.mEnd = c.mEnd;
            st.mFrame = frame;
        }
        if ((frame & 127) == 0)
        {
            for (auto it = sFlexis.begin(); it != sFlexis.end();)
            {
                if (it->second.mSeen + 2 < frame)
                {
                    it->second.mBuffer.release();
                    it = sFlexis.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }
    }

    void draw_rigged(LLPipeline& pipe, Program& prog, bool alpha, const FSMotionVectors::Matrices& mx, LLRenderTarget& gbuffer, U32 frame)
    {
        LLGLSLShader& shader = prog.mShader;
        shader.bind();
        set_common(shader, mx, gbuffer);
        bool have_matrix = false;
        const LLMatrix4* last_matrix = nullptr;
        const SkinState* last_skin = nullptr;
        for_each_draw(pipe, true, alpha, [&](LLDrawInfo& params)
        {
            if (!params.mCount || !params.mVertexBuffer || params.mAvatar.isNull() || params.mSkinInfo.isNull() ||
                FSMotionVectors::tooSmallForMotion(params.mAvatar.get(), params.mAvatar->getPixelArea()))
            {
                return;     // (too small on screen: its own motion is under a pixel or two, the camera's stands)
            }
            const SkinState* skin = visit_skin(params.mAvatar.get(), params.mSkinInfo.get(), frame);
            if (!skin || !skin->mHasPrev)
            {
                return;
            }
            const ModelState* model = params.mModelMatrix ? &visit_model(params.mModelMatrix, params.mFSOwner, frame) : nullptr;
            // nothing moved: the camera motion is right. Not for blended draws: they aren't in the G-buffer's depth, so
            // the camera motion under them is that of the surface behind (the background swinging past as the avatar
            // turns), while the depth FSR and TAA read after the alpha pools has the hair. A frame whose skin didn't
            // change paired the two, and the hair jumped.
            if (!alpha && skin->mCurSerial == skin->mPrevSerial && (!model || !model_moved(*model)))
            {
                return;
            }
            LLViewerTexture* tex = alpha ? alpha_texture(params) : nullptr;
            if (alpha && !tex)
            {
                return;
            }
            if (!have_matrix || params.mModelMatrix != last_matrix)
            {
                have_matrix = true;
                last_matrix = params.mModelMatrix;
                set_model(shader, mx, model);
            }
            if (skin != last_skin)
            {
                last_skin = skin;
                const GLsizei count = (GLsizei)(skin->mCur.size() / 12);
                upload_palettes(skin->mCur, skin->mPrev);
                glUniform1i(prog.mLocPaletteSize, count);
                glUniform3fv(prog.mLocSkinOrigin, 1, skin->mCurOrigin.mV);
                glUniform3fv(prog.mLocPrevSkinOrigin, 1, skin->mPrevOrigin.mV);
            }
            if (tex)
            {
                shader.bindTexture(LLShaderMgr::DIFFUSE_MAP, tex);
                set_alpha_inputs(shader, params);
            }
            draw(params);
        });
        if (alpha)
        {
            shader.unbindTexture(LLShaderMgr::DIFFUSE_MAP);
        }
        shader.unbindTexture(LLShaderMgr::DEFERRED_DEPTH);
    }

    void draw_avatars(const FSMotionVectors::Matrices& mx, LLRenderTarget& gbuffer, U32 frame)
    {
        LLGLSLShader& shader = sAvatar.mShader;
        shader.bind();
        set_common(shader, mx, gbuffer);
        const glm::mat4 prev_proj = FSFrameData::get().mPrevCamera.mProj;
        glUniformMatrix4fv(sAvatar.mLocPrevProj, 1, GL_FALSE, glm::value_ptr(prev_proj));
        const AvatarState* last = nullptr;
        for (AvatarDraw& d : sAvDraws)
        {
            if (d.mVB.isNull())
            {
                continue;
            }
            const F32* palette = &sAvPalettes[d.mPalette * AV_FLOATS];
            AvatarState& st = sAvStates[AvatarKey{ d.mMesh, d.mAvatar }];
            if (st.mFrame != frame)
            {
                st.mHasPrev = st.mFrame != 0 && st.mFrame + 1 == frame;
                st.mPrev.swap(st.mCur);
                st.mFrame = frame;
                st.mCur.assign(palette, palette + AV_FLOATS);
            }
            else if (std::memcmp(st.mCur.data(), palette, AV_FLOATS * sizeof(F32)) != 0)
            {
                continue;   // a second palette for the same mesh this frame: which one was last frame's is unknown
            }
            if (!st.mHasPrev || st.mPrev.size() != AV_FLOATS ||
                std::memcmp(st.mCur.data(), st.mPrev.data(), AV_FLOATS * sizeof(F32)) == 0)
            {
                continue;
            }
            // joint 0's translation (rows at 0, 15 and 30, w): a jump means another mesh at this address, or a teleport
            const glm::vec3 t_cur(st.mCur[3], st.mCur[15 * 4 + 3], st.mCur[30 * 4 + 3]);
            const glm::vec3 t_prev(st.mPrev[3], st.mPrev[15 * 4 + 3], st.mPrev[30 * 4 + 3]);
            if (glm::length(t_cur - t_prev) > MAX_FRAME_MOVE)
            {
                continue;
            }
            if (&st != last)
            {
                last = &st;
                glUniform4fv(sAvatar.mLocAvatar, 45, st.mCur.data());
                glUniform4fv(sAvatar.mLocAvatarPrev, 45, st.mPrev.data());
            }
            d.mVB->setBuffer();
            d.mVB->drawRange(LLRender::TRIANGLES, d.mStart, d.mEnd, d.mCount, d.mOffset);
        }
        shader.unbindTexture(LLShaderMgr::DEFERRED_DEPTH);
        if ((frame & 127) == 0)
        {
            for (auto it = sAvStates.begin(); it != sAvStates.end();)
            {
                it = (it->second.mFrame + 2 < frame) ? sAvStates.erase(it) : std::next(it);
            }
        }
    }

    // Impostor cards: the card again, each corner also where last frame's card had it (fsMotionObjectsV.glsl takes the
    // corner from the texcoord), so the picture moves with its avatar and turns with the camera. Its pixels are found
    // as the G-buffer drew them: the picture's alpha, then its depth (the card's, or the picture's own depth with
    // FSRenderImpostorDepth) against the depth buffer.
    void draw_impostors(const FSMotionVectors::Matrices& mx, LLRenderTarget& gbuffer, U32 frame)
    {
        LLGLSLShader& shader = sImpostor.mShader;
        shader.bind();
        set_common(shader, mx, gbuffer);
        set_model(shader, mx, nullptr);
        const S32 depth_unit = shader.mActiveTextureChannels;     // past the program's own units
        const bool depth_ok = sImpostor.mLocImpDepthMap >= 0 &&
                              depth_unit < llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS);
        if (depth_ok)
        {
            glUniform1i(sImpostor.mLocImpDepthMap, depth_unit);
        }
        bool depth_bound = false;
        for (ImpostorDraw& d : sImpDraws)
        {
            LLVOAvatar* av = d.mAvatar.get();
            if (!av || av->isDead() || !av->mImpostor.isComplete())
            {
                continue;
            }
            ImpostorState& st = sImpStates[av->getID()];
            if (st.mFrame == frame)
            {
                continue;   // drawn twice this frame (a fading card as well): the first card stands
            }
            const ImpostorState prev = st;
            st.mCentre = d.mCentre;
            st.mLeft = d.mLeft;
            st.mUp = d.mUp;
            st.mFrame = frame;
            if (prev.mFrame == 0 || prev.mFrame + 1 != frame || dist_vec(prev.mCentre, d.mCentre) > MAX_FRAME_MOVE)
            {
                continue;
            }
            const F32 card[9] = { prev.mCentre.mV[0], prev.mCentre.mV[1], prev.mCentre.mV[2],
                                  prev.mLeft.mV[0],   prev.mLeft.mV[1],   prev.mLeft.mV[2],
                                  prev.mUp.mV[0],     prev.mUp.mV[1],     prev.mUp.mV[2] };
            glUniform3fv(sImpostor.mLocImpPrev, 3, card);
            if (depth_ok && d.mWithDepth && av->mImpostor.getDepth() && av->mFSImpostorDistance > 0.f)
            {
                gGL.getTexUnit(depth_unit)->bindManual(LLTexUnit::TT_TEXTURE, av->mImpostor.getDepth());
                depth_bound = true;
                glUniform4f(sImpostor.mLocImpDepth, av->mFSImpostorDepthAB.mV[0], av->mFSImpostorDepthAB.mV[1],
                            av->mFSImpostorDistance, 1.f);
            }
            else
            {
                glUniform4f(sImpostor.mLocImpDepth, 0.f, 0.f, 0.f, 0.f);
            }
            shader.bindTexture(LLShaderMgr::DIFFUSE_MAP, &av->mImpostor);
            const LLVector3& c = d.mCentre;
            const LLVector3& l = d.mLeft;
            const LLVector3& u = d.mUp;
            // as LLVOAvatar::renderImpostor
            gGL.color4f(1.f, 1.f, 1.f, 1.f);
            gGL.begin(LLRender::TRIANGLES);
            gGL.texCoord2f(0.f, 0.f);
            gGL.vertex3fv((c + l - u).mV);
            gGL.texCoord2f(1.f, 0.f);
            gGL.vertex3fv((c - l - u).mV);
            gGL.texCoord2f(1.f, 1.f);
            gGL.vertex3fv((c - l + u).mV);
            gGL.texCoord2f(0.f, 0.f);
            gGL.vertex3fv((c + l - u).mV);
            gGL.texCoord2f(1.f, 1.f);
            gGL.vertex3fv((c - l + u).mV);
            gGL.texCoord2f(0.f, 1.f);
            gGL.vertex3fv((c + l + u).mV);
            gGL.end();
            gGL.flush();
        }
        if (depth_bound)
        {
            gGL.getTexUnit(depth_unit)->unbind(LLTexUnit::TT_TEXTURE);
        }
        shader.unbindTexture(LLShaderMgr::DIFFUSE_MAP);
        shader.unbindTexture(LLShaderMgr::DEFERRED_DEPTH);
        sImpDraws.clear();
        if ((frame & 127) == 0)
        {
            for (auto it = sImpStates.begin(); it != sImpStates.end();)
            {
                it = (it->second.mFrame + 2 < frame) ? sImpStates.erase(it) : std::next(it);
            }
        }
    }

    // AfterGBuffer, after the camera motion
    void make(FSFrameHookContext& ctx)
    {
        // the classic avatar body recorded for this frame stops here (its later alpha draws aren't in the depth)
        sAvClosed = FSFrameData::get().mFrame;
        LLRenderTarget* motion = FSMotionVectors::current();
        if (!enabled())
        {
            // nothing recorded for a pass that won't run: let its vertex buffers go (make_active then turns off).
            // Once after it was on: the mask, palette and flexi buffers and the per-skin caches go too.
            sAvDraws.clear();
            sAvPalettes.clear();
            sAvCurrent = -1;
            sImpDraws.clear();
            if (sHeld)
            {
                release_gl();
            }
            return;
        }
        sHeld = true;
        if (!motion)
        {
            return;
        }
        const FSMotionVectors::Matrices& mx = FSMotionVectors::matrices();
        if (!mx.mValid)
        {
            return;     // no last frame: everything stays zero
        }
        const bool have_static = ensure(sStatic, KIND_STATIC);
        const bool have_rigged = ensure(sRigged, KIND_RIGGED);
        const bool have_avatar = ensure(sAvatar, KIND_AVATAR) && sAvFrame == FSFrameData::get().mFrame && !sAvDraws.empty();
        const bool have_alpha_static = ensure(sAlphaStatic, KIND_ALPHA_STATIC);
        const bool have_alpha_rigged = ensure(sAlphaRigged, KIND_ALPHA_RIGGED);
        const bool have_flexi = ensure(sFlexi, KIND_FLEXI);
        const bool have_alpha_flexi = ensure(sAlphaFlexi, KIND_ALPHA_FLEXI);
        const bool have_impostor = sAvFrame == FSFrameData::get().mFrame && !sImpDraws.empty() && ensure(sImpostor, KIND_IMPOSTOR);
        if (!have_static && !have_rigged && !have_avatar && !have_alpha_static && !have_alpha_rigged && !have_flexi && !have_alpha_flexi &&
            !have_impostor)
        {
            sImpDraws.clear();
            return;
        }
        LLPipeline& pipe = ctx.mPipe;
        LLRenderTarget& gbuffer = pipe.mRT->deferredScreen;
        const U32 frame = FSFrameData::get().mFrame;
        static std::vector<FlexiCopy> flexi_copies;
        flexi_copies.clear();

        // The rigged alpha mask: the same draws, writing their coverage where they wrote motion. Read only by FSR's
        // reactive mask and TAA's resolve: drawn only for them, and let go when neither runs. TAA's jitter-only mode
        // under FSR has no resolve, so there only the reactive mask counts. Drawn with the rigged alpha motion, as its
        // second attachment: a second pass over the same draws (the same cut and the same test against the depth)
        // skinned every hair and clothing layer twice more for it.
        const bool mask_wanted = FSFSR::reactiveWanted() || (FSTAA::frameActive() && !FSFSR::jitterWanted());
        if (!mask_wanted && sAlphaMask)
        {
            fsDeleteTarget(sAlphaMask);
            sAlphaMaskFrame = 0;
        }
        const bool draw_mask = mask_wanted && have_alpha_rigged &&
                               fsEnsureTarget(sAlphaMask, motion->getWidth(), motion->getHeight(), GL_R8) != FSTargetResult::Failed &&
                               sAlphaMask->getTexture();

        motion->bindTarget();
        {
            LLGLDepthTest depth(GL_FALSE, GL_FALSE);
            LLGLDisable cull(GL_CULL_FACE);
            LLGLDisable blend(GL_BLEND);
            if (have_static)
            {
                draw_objects(pipe, sStatic, false, have_flexi, mx, gbuffer, frame);
            }
            if (have_flexi)
            {
                draw_flexis(pipe, sFlexi, false, mx, gbuffer, frame, flexi_copies);
            }
            if (have_rigged)
            {
                draw_rigged(pipe, sRigged, false, mx, gbuffer, frame);
            }
            if (have_avatar)
            {
                draw_avatars(mx, gbuffer, frame);
            }
            if (have_impostor)
            {
                draw_impostors(mx, gbuffer, frame);
            }
            // blended last: hair and sheer layers are in front of what the opaque draws wrote
            if (have_alpha_static)
            {
                draw_objects(pipe, sAlphaStatic, true, have_alpha_flexi, mx, gbuffer, frame);
            }
            if (have_alpha_flexi)
            {
                draw_flexis(pipe, sAlphaFlexi, true, mx, gbuffer, frame, flexi_copies);
            }
            if (have_alpha_rigged)
            {
                if (draw_mask)
                {
                    // the mask on attachment 1, cleared, and blended there only (each layer's coverage into the
                    // total: c + d (1 - c)); the motion on attachment 0 stays unblended
                    gGL.flush();
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, sAlphaMask->getTexture(), 0);
                    static const GLenum two_buffers[] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
                    glDrawBuffers(2, two_buffers);
                    static const GLfloat no_coverage[] = { 0.f, 0.f, 0.f, 0.f };
                    glClearBufferfv(GL_COLOR, 1, no_coverage);
                    gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_ONE_MINUS_SOURCE_COLOR);
                    glEnablei(GL_BLEND, 1);
                }
                draw_rigged(pipe, sAlphaRigged, true, mx, gbuffer, frame);
                if (draw_mask)
                {
                    gGL.flush();
                    glDisablei(GL_BLEND, 1);
                    gGL.setSceneBlendType(LLRender::BT_ALPHA);
                    static const GLenum one_buffer[] = { GL_COLOR_ATTACHMENT0 };
                    glDrawBuffers(1, one_buffer);
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
                    sAlphaMaskFrame = frame;
                }
            }
            LLGLSLShader::unbind();
        }
        motion->flush();
        copy_flexis(flexi_copies, frame);
        prune(frame);
    }

    LLTrace::BlockTimerStatHandle FTM_FS_MOTION_OBJECTS("FS Motion Vectors Objects");
    bool make_active()
    {
        // also while motion vectors are off: the classic body records until the pass closes the frame
        return enabled() || !sAvDraws.empty() || !sImpDraws.empty() || sHeld;
    }
    FSFrameHooks::Registration sMake(FSFramePoint::AfterGBuffer, 10, "FS Motion Vectors Objects", FTM_FS_MOTION_OBJECTS, &make, &make_active,
                                     { FSFrameHooks::reads(FSFrameResource::DEPTH, FSGPU::SAMPLED_READ),
                                       FSFrameHooks::writes(FSFrameResource::MOTION, FSGPU::ATTACHMENT) });
    FSRenderLifecycle::Registration sLifecycle("FSMotionObjects", &unload_programs, &release_gl);
}

namespace FSMotionVectors
{
    LLRenderTarget* riggedAlphaMask()
    {
        return sAlphaMask && sAlphaMaskFrame != 0 && sAlphaMaskFrame == FSFrameData::get().mFrame ? sAlphaMask : nullptr;
    }

    F32 minPixelArea()
    {
        static LLCachedControl<U32> min_pixels(gSavedSettings, "FSRenderMotionVectorsMinPixels", 24);
        const F32 side = (F32)llmin((U32)min_pixels, 512u);
        return side * side;
    }

    bool tooSmallForMotion(const LLViewerObject* object, F32 pixel_area)
    {
        if (pixel_area >= minPixelArea())
        {
            return false;
        }
        if (!object)
        {
            return true;
        }
        // a far avatar flying or in a vehicle still crosses pixels: its speed, or its vehicle's, against its size
        F32 speed = object->getVelocity().length();
        if (object->isAvatar() && static_cast<const LLVOAvatar*>(object)->isControlAvatar())
        {
            // animesh: its motion is its root volume's (the control avatar gets no velocity of its own)
            const LLVOVolume* root_volume = static_cast<const LLControlAvatar*>(object)->mRootVolp;
            if (root_volume)
            {
                object = root_volume;
                speed = llmax(speed, object->getVelocity().length());
            }
        }
        const LLViewerObject* root = object;
        while (root->getParent())
        {
            root = static_cast<const LLViewerObject*>(root->getParent());
        }
        speed = llmax(speed, root->getVelocity().length());
        const F32 px_per_metre = sqrtf(llmax(pixel_area, 0.f)) * 0.5f;   // an avatar about 2 m tall
        return speed * (F32)gFrameIntervalSeconds.value() * px_per_metre < 1.f;
    }

    void noteAvatarPalette(const F32* palette)
    {
        if (!recording_avatars())
        {
            return;
        }
        sAvCurrent = (S64)(sAvPalettes.size() / AV_FLOATS);
        sAvPalettes.insert(sAvPalettes.end(), palette, palette + AV_FLOATS);
    }

    void noteAvatarDraw(const void* mesh, U64 avatar, LLVertexBuffer* vb, U32 start, U32 end, U32 count, U32 offset,
                        const glm::mat4* modelview)
    {
        if (!vb || !count || !recording_avatars())
        {
            return;
        }
        size_t index;
        if (modelview)
        {
            // no weights: the modelview as joint 0 (the weight attribute reads 0), rows as matrixPalette has them
            index = sAvPalettes.size() / AV_FLOATS;
            sAvPalettes.resize(sAvPalettes.size() + AV_FLOATS, 0.f);
            F32* p = &sAvPalettes[index * AV_FLOATS];
            const glm::mat4& m = *modelview;
            for (int row = 0; row < 3; ++row)
            {
                F32* r = p + (size_t)row * 15 * 4;
                r[0] = m[0][row];
                r[1] = m[1][row];
                r[2] = m[2][row];
                r[3] = m[3][row];
            }
        }
        else if (sAvCurrent >= 0)
        {
            index = (size_t)sAvCurrent;
        }
        else
        {
            return;     // a weighted draw whose palette wasn't seen (uploaded before recording began)
        }
        sAvDraws.push_back({ mesh, avatar, vb, start, end, count, offset, index });
    }

    void noteImpostorDraw(LLVOAvatar* avatar, bool with_depth)
    {
        if (!avatar || !avatar->mImpostor.isComplete() || !recording_avatars())
        {
            return;
        }
        ImpostorDraw d;
        d.mAvatar = avatar;
        avatar->fsImpostorCard(d.mCentre, d.mLeft, d.mUp);
        d.mWithDepth = with_depth;
        sImpDraws.push_back(std::move(d));
    }
}
