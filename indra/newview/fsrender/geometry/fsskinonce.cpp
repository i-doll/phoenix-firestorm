/**
 * @file fsskinonce.cpp
 * @brief Rigged meshes skinned once a frame in a batched compute pre-pass (FSRenderSkinOnce)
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

// See fsskinonce.h for what this does. How:
//
// The draw hook (LLVertexBuffer::drawRange, object skinning programs only) keeps one entry per rigged vertex
// buffer and palette (avatar and skin) it sees: a buffer can hold the faces of several avatars (batches only
// break on texture, material and size), each drawn with its own palette. An entry holds the buffer (so its
// address stays its own), the avatar (by ID, looked up again before use) and skin of the palette the draw bound
// (noteSkin), and how many vertices the draws after the last pre-pass skinned, over which range of the buffer.
// The pre-pass (beginFrame, once a frame, before the sun shadows) picks the entries whose range was skinned at
// least FSRenderSkinOnceMinPasses times its size last frame, builds their palettes for this frame
// (updateSkinInfoMatrixPalette: what the stock loops would build later this frame anyway), writes the palettes
// into one storage buffer, gives each entry a range of the output buffer and runs one dispatch per entry reading
// each attribute where it is (the buffer's own GL buffer, or with FSPerfGeometryStore its slice's chunk buffers;
// no copy), then one barrier for vertex attribute reads. The output buffer is one of
// two taking turns by frame, so a frame never writes what the one before reads.
//
// The hook then serves a draw from the output when its entry was skinned this frame over the draw's range, the
// buffer's content serial is the one skinned, and the palette the draw bound is the build skinned; else it puts
// the buffer's own attributes back and leaves fs_skin_once at 0. Entries not drawn for a few frames are dropped.
// Frames are display() calls (gFrameCount, as the palette cache counts them): a tiled snapshot draws several.
// With mirrors on, the pre-pass runs in the first hero probe face, before this frame's object updates and
// rebuilds: a buffer rebuilt after it has a new content serial and its draws fall back, as they must.
//
// Main thread only; with FSRenderThread on, every GL call here is recorded in stream order like any other, and
// nothing reads back (the program is built once in a direct scope, like the other compute programs).

#include "llviewerprecompiledheaders.h"

#include "fsrender/geometry/fsskinonce.h"
#include "fsrender/core/fsgpu.h"
#include "fsrender/core/fsshaderutil.h" // render-architecture: shared compute program build

#include "fsglstream.h"

#include "lldir.h"
#include "llfile.h"
#include "llframetimer.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llskinningutil.h"
#include "llspatialpartition.h"
#include "llviewercontrol.h"
#include "llviewerobjectlist.h"
#include "llvoavatar.h"

#include <sstream>
#include <unordered_map>
#include <vector>

extern U32 gFrameCount;

namespace
{
    constexpr U32 FS_NONE = 0xFFFFFFFFu;
    constexpr U32 OUT_REGIONS = 3;                      // positions, normals, tangents
    constexpr U32 VEC4_BYTES = 16;
    constexpr U32 OUT_VERTEX_BYTES = OUT_REGIONS * VEC4_BYTES;
    constexpr U32 MIN_OUT_VERTICES = 64 * 1024;
    constexpr U32 KEEP_FRAMES = 3;                      // entries not drawn for longer are dropped
    constexpr U32 GROUP_SIZE = 64;                      // local_size_x of fsSkinOnceC.glsl
    // FSRenderSkinOnceGPUDriven: the storage bindings of FSSkinOnceOut0/1 in the GPU-driven rigged programs (theirs
    // take 5 to 7), and the storage blocks a vertex shader then needs (matrices, data, palettes and these two)
    constexpr GLuint GDD_OUT_BINDING[2] = { 8, 9 };
    constexpr GLint GDD_VS_BLOCKS = 5;
    // the storage bindings of the sources in fsSkinOnceC.glsl: positions, normals, tangents, weights (1 is the
    // output, 2 the palettes)
    constexpr GLuint SRC_BINDING[4] = { 0, 3, 4, 5 };

    // A buffer and the palette (avatar, skin) a draw of it bound. The pointers are only compared: the entry holds
    // the buffer and the skin, and checks the avatar by its ID.
    struct Key
    {
        const LLVertexBuffer* mVB;
        const LLVOAvatar* mAvatar;
        const LLMeshSkinInfo* mSkin;
        bool operator==(const Key& other) const
        {
            return mVB == other.mVB && mAvatar == other.mAvatar && mSkin == other.mSkin;
        }
    };
    struct KeyHash
    {
        size_t operator()(const Key& k) const
        {
            size_t h = std::hash<const void*>()(k.mVB);
            h ^= std::hash<const void*>()(k.mAvatar) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<const void*>()(k.mSkin) + 0x9e3779b9 + (h << 6) + (h >> 2);
            return h;
        }
    };

    struct Entry
    {
        LLPointer<LLVertexBuffer> mVB;
        LLUUID mAvatarID;
        const LLVOAvatar* mAvatar = nullptr;            // compared with the lookup by ID, never used unchecked
        LLConstPointer<LLMeshSkinInfo> mSkin;
        U32 mLastSeen = 0;                              // frame a draw last skinned it
        U64 mDrawn = 0;                                 // vertices the draws since the last pre-pass skinned
        U32 mLo = U32_MAX;                              // ...over this range of the buffer's vertices
        U32 mHi = 0;
        // the skinned copy
        U32 mFrame = U32_MAX;                           // frame it was made in
        U32 mFirst = 0;                                 // where the buffer's vertex 0 would be in the output's regions
        U32 mSkinLo = 0;                                // the buffer's vertices skinned
        U32 mSkinHi = 0;
        U32 mBuffer = 0;                                // the output buffer
        U32 mCapacity = 0;                              // its vertices per region
        U32 mPaletteSerial = 0;                         // MatrixPaletteCache::mFSBuildSerial skinned with
        U32 mContentSerial = 0;                         // LLVertexBuffer::getFSContentSerial skinned
    };

    // Written by the skinning program, read as vertex attributes (LLVertexBuffer::fsBindPreskinned) and as storage
    // (the GPU-driven passes); cleared when made
    constexpr U32 OUTPUT_USAGE = FSGPU::BUFFER_STORAGE | FSGPU::BUFFER_VERTEX | FSGPU::BUFFER_COPY_DST;
    // The palette data, uploaded for each pre-pass and read as storage
    constexpr U32 PALETTE_USAGE = FSGPU::BUFFER_STORAGE | FSGPU::BUFFER_UPLOAD | FSGPU::BUFFER_COPY_DST;

    struct Output
    {
        FSGPUBuffer mGPUBuffer;
        U32 mCapacity = 0;                              // vertices per region
        U32 mSmallFrames = 0;                           // frames in a row it was over four times too big
    };

    struct Job
    {
        Entry* mEntry;
        U32 mFirst;                                     // output vertex of the buffer's vertex mLo
        U32 mPalette;                                   // header's vec4 index in the palette buffer
        U32 mPaletteSerial;
        U32 mLo;                                        // the buffer's vertices to skin
        U32 mCount;
    };

    // The palette the next draws use (noteSkin), this frame only. The avatar's ID is taken when the palette is
    // uploaded (the avatar is alive then) and the skin is held: a draw made before the next frame's pre-pass
    // (dynamic textures, the model preview) never reads an avatar that went away in between.
    struct Note
    {
        const LLVOAvatar* mAvatar = nullptr;            // only compared
        LLUUID mAvatarID;
        LLConstPointer<LLMeshSkinInfo> mSkin;
        U32 mSerial = 0;
        U32 mFrame = U32_MAX;
    };

    // Counts since the last stats line
    struct Stats
    {
        U64 mFrames = 0;
        U64 mJobs = 0;              // buffers skinned in the pre-pass
        U64 mKept = 0;              // buffers whose copy from the frame before still served (nothing changed)
        U64 mSkinned = 0;           // vertices skinned in the pre-pass
        U64 mServedDraws = 0;       // draws that read the skinned copy
        U64 mServedVerts = 0;       // vertices those draws covered (instances counted)
        U64 mFallbackDraws = 0;     // skinning draws that skinned in the shader
        U64 mFallbackVerts = 0;
        U64 mNew = 0;               // of those: the buffer not seen before
        U64 mBelow = 0;             // not skinned ahead: drawn too few times last frame
        U64 mStale = 0;             // skinned ahead, but the content or palette changed since
        U64 mBudget = 0;            // left out: the output budget used up
        U64 mUnusable = 0;          // left out: no avatar, palette or GL buffer, or mapped
        U64 mNoUniform = 0;         // the program has no fs_skin_once (not built with FS_SKIN_ONCE)
        U64 mRebinds = 0;           // attribute pointer changes for served draws
        U32 mOutVertices = 0;       // output capacity at the last pre-pass (both buffers)
        // FSRenderSkinOnceGPUDriven: multi-draw commands that read the copy (also in mServedVerts), and that skinned
        U64 mGDDServedDraws = 0;
        U64 mGDDServedVerts = 0;
        U64 mGDDFallbackDraws = 0;
    };

    bool sBuilt = false;            // shaders built with FS_SKIN_ONCE and the GL can run it
    bool sGDDBuilt = false;         // and with FS_SKIN_ONCE_GDD (FSRenderSkinOnceGPUDriven)
    bool sProgramTried = false;
    GLuint sProgram = 0;
    GLint sSrcRegions = -1;
    GLint sJob = -1;
    U64 sMaxBlockBytes = 0;         // GL_MAX_SHADER_STORAGE_BLOCK_SIZE
    Output sOut[2];
    U32 sPing = 0;
    FSGPUBuffer sPalettes;
    U32 sFrame = U32_MAX;           // frame of the last pre-pass
    Note sNote;
    std::unordered_map<Key, Entry, KeyHash> sEntries;
    std::vector<Job> sJobs;
    std::vector<F32> sPaletteData;
    std::unordered_map<U32, U32> sPaletteBases;  // build serial -> header vec4 index, this pre-pass
    Stats sStats;
    F64 sStatsSince = -1.0;

    bool gl_supported()
    {
        return !gGLManager.mIsApple && gGLManager.mGLVersion >= 4.29f && glDispatchCompute && glMemoryBarrier &&
               glBindBufferBase && glClearBufferData && glUniform4ui && glGetInteger64v;
    }

    std::string read_shader(const std::string& file)
    {
        return FSShaderUtil::readShaderFile("avatar", file, "FSRenderSkinOnce");
    }

    // Once per GL context (release starts over)
    bool ensure_program()
    {
        if (sProgramTried)
        {
            return sProgram != 0;
        }
        sProgramTried = true;
        const std::string body = read_shader("fsSkinOnceC.glsl");
        if (body.empty())
        {
            return false;
        }
        // one burst of synchronous calls instead of a wait each
        FSGLStream::DirectScope direct;

        auto global = [](const char* name) -> std::string
        {
            auto it = LLGLSLShader::sGlobalDefines.find(name);
            return it != LLGLSLShader::sGlobalDefines.end() ? it->second : std::string();
        };
        std::string source = "#version 430 core\n";
        source += "#define MAX_JOINTS_PER_MESH_OBJECT " + std::to_string(LLSkinningUtil::getMaxJointCount()) + "\n";
        source += "#define SKIN_PRECISE " + global("SKIN_PRECISE") + "\n";
        source += body;
        GLuint program = FSShaderUtil::buildComputeProgram(source, "FSRenderSkinOnce", "the skinning program");
        if (!program)
        {
            return false;
        }
        sSrcRegions = glGetUniformLocation(program, "fs_src_regions");
        sJob = glGetUniformLocation(program, "fs_job");
        GLint64 max_block = 0;
        glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &max_block);
        sMaxBlockBytes = (U64)llmax(max_block, (GLint64)0);
        if (sSrcRegions < 0 || sJob < 0 || sMaxBlockBytes < (U64)MIN_OUT_VERTICES * OUT_VERTEX_BYTES)
        {
            LL_WARNS("ShaderLoading") << "FSRenderSkinOnce: the skinning program lacks its inputs; rigged meshes are "
                                      << "skinned in every pass as before" << LL_ENDL;
            glDeleteProgram(program);
            return false;
        }
        sProgram = program;
        LL_INFOS("ShaderLoading") << "FSRenderSkinOnce: skinning program ready, storage blocks up to "
                                  << (sMaxBlockBytes >> 20) << " MB" << LL_ENDL;
        return true;
    }

    void free_output(Output& out)
    {
        if (out.mGPUBuffer.isAllocated())
        {
            LLVertexBuffer::fsAddExternalBytes(-(S64)out.mCapacity * OUT_VERTEX_BYTES);
            out.mGPUBuffer.release();
        }
        out.mCapacity = 0;
        out.mSmallFrames = 0;
    }

    // Storage for at least `need` vertices a region, at most `limit`. New storage is cleared (no undefined
    // floats ever reach a vertex shader, whatever the driver hands out).
    bool ensure_output(Output& out, U32 need, U32 limit)
    {
        U32 want = out.mCapacity;
        if (out.mCapacity < need)
        {
            want = llmin(llmax(need + need / 4, MIN_OUT_VERTICES), limit);
            out.mSmallFrames = 0;
        }
        else if (out.mCapacity > MIN_OUT_VERTICES && need < out.mCapacity / 4)
        {   // much too big for a while (a crowd left): give most of it back
            if (++out.mSmallFrames > 600)
            {
                want = llmax(need + need / 4, MIN_OUT_VERTICES);
                out.mSmallFrames = 0;
            }
        }
        else
        {
            out.mSmallFrames = 0;
        }
        if (want == out.mCapacity && out.mGPUBuffer.isAllocated())
        {
            return true;
        }
        if (want < need)
        {
            return false;
        }
        const bool had = out.mGPUBuffer.isAllocated();
        if (!out.mGPUBuffer.allocate((size_t)want * OUT_VERTEX_BYTES, OUTPUT_USAGE, nullptr, GL_DYNAMIC_COPY))
        {
            return false;
        }
        if (had)
        {
            LLVertexBuffer::fsAddExternalBytes(-(S64)out.mCapacity * OUT_VERTEX_BYTES);
        }
        out.mGPUBuffer.clear(0);   // all zero bits, as 0.f
        out.mCapacity = want;
        LLVertexBuffer::fsAddExternalBytes((S64)want * OUT_VERTEX_BYTES);
        return true;
    }

    // The palette's header index in this pre-pass's palette data, added once per build
    U32 place_palette(const LLVOAvatar::MatrixPaletteCache& mpc, U32 count)
    {
        auto it = sPaletteBases.find(mpc.mFSBuildSerial);
        if (it != sPaletteBases.end())
        {
            return it->second;
        }
        const U32 base = (U32)(sPaletteData.size() / 4);
        // the header and the std140 mat3x4 columns the FS_GDD_RIGGED skinning reads (fsskinpalettebuffer.cpp)
        sPaletteData.push_back(mpc.mSkinOrigin.mV[VX]);
        sPaletteData.push_back(mpc.mSkinOrigin.mV[VY]);
        sPaletteData.push_back(mpc.mSkinOrigin.mV[VZ]);
        sPaletteData.push_back((F32)count);
        sPaletteData.insert(sPaletteData.end(), mpc.mGLMp.begin(), mpc.mGLMp.begin() + (size_t)count * 12);
        sPaletteBases[mpc.mFSBuildSerial] = base;
        return base;
    }

    // The compute pass can read the buffer's positions and weights where they are: a GL buffer each, at a whole number
    // of vec4s (normals and tangents are optional)
    bool source_readable(const LLVertexBuffer* vb)
    {
        for (LLVertexBuffer::AttributeType type : { LLVertexBuffer::TYPE_VERTEX, LLVertexBuffer::TYPE_WEIGHT4,
                                                    LLVertexBuffer::TYPE_NORMAL, LLVertexBuffer::TYPE_TANGENT })
        {
            if (!vb->hasDataType(type))
            {
                continue;
            }
            U32 gl_buffer = 0;
            U32 offset = 0;
            vb->fsAttributeLocation(type, gl_buffer, offset);
            if (!gl_buffer || offset % VEC4_BYTES)
            {
                return false;
            }
        }
        return true;
    }

    // The avatar a kept entry names, if it is still there and alive
    LLVOAvatar* entry_avatar(const Entry& e)
    {
        if (e.mAvatarID.isNull())
        {
            return nullptr;
        }
        LLViewerObject* object = gObjectList.findObject(e.mAvatarID);
        if (!object || object != (const LLViewerObject*)e.mAvatar || object->isDead() || !object->isAvatar())
        {
            return nullptr;
        }
        return static_cast<LLVOAvatar*>(object);
    }

    void log_stats()
    {
        static LLCachedControl<bool> stats(gSavedSettings, "FSPerfSkinOnceStats", false);
        const F64 now = LLFrameTimer::getElapsedSeconds();
        if (sStatsSince < 0.0)
        {
            sStatsSince = now;
        }
        if (now - sStatsSince < 10.0)
        {
            return;
        }
        if (stats && sStats.mFrames)
        {
            const F64 f = (F64)sStats.mFrames;
            const F64 reuse = sStats.mSkinned ? (F64)sStats.mServedVerts / (F64)sStats.mSkinned : 0.0;
            LL_INFOS("FSSkinOnce") << "FSRenderSkinOnce, per frame over " << sStats.mFrames << " frames: skinned once "
                                   << (U64)(sStats.mJobs / f) << " buffers, " << (U64)(sStats.mSkinned / f)
                                   << " vertices; kept unchanged " << (U64)(sStats.mKept / f) << " buffers; reused by " << (U64)(sStats.mServedDraws / f) << " draws, "
                                   << (U64)(sStats.mServedVerts / f) << " vertices (" << llformat("%.2f", reuse)
                                   << " passes per vertex skinned once); skinned in the shader " << (U64)(sStats.mFallbackDraws / f)
                                   << " draws, " << (U64)(sStats.mFallbackVerts / f) << " vertices (new buffer "
                                   << (U64)(sStats.mNew / f) << ", drawn too few times " << (U64)(sStats.mBelow / f)
                                   << ", changed since " << (U64)(sStats.mStale / f) << ", over budget "
                                   << (U64)(sStats.mBudget / f) << ", unusable " << (U64)(sStats.mUnusable / f)
                                   << ", program without it " << (U64)(sStats.mNoUniform / f) << "); multi-draw commands "
                                   << (U64)(sStats.mGDDServedDraws / f) << " read it, " << (U64)(sStats.mGDDServedVerts / f)
                                   << " vertices, " << (U64)(sStats.mGDDFallbackDraws / f) << " skinned; attribute rebinds "
                                   << (U64)(sStats.mRebinds / f) << "; " << sEntries.size() << " buffers tracked; output "
                                   << (((U64)sStats.mOutVertices * OUT_VERTEX_BYTES) >> 20) << " MB" << LL_ENDL;
        }
        sStats = Stats();
        sStatsSince = now;
    }

    // fs_skin_once's location in the bound program, looked up once per program (not twice a draw); forgotten when
    // the shaders are released
    const LLGLSLShader* sLocShader = nullptr;
    GLuint sLocProgram = 0;
    GLint sLocation = -1;
    GLint skin_once_location(LLGLSLShader* shader)
    {
        static LLStaticHashedString s_skin_once("fs_skin_once");
        if (shader != sLocShader || shader->mProgramObject != sLocProgram)
        {
            sLocShader = shader;
            sLocProgram = shader->mProgramObject;
            sLocation = shader->getUniformLocation(s_skin_once);
        }
        return sLocation;
    }

    // As LLGLSLShader::uniform1i does, with the location already known
    void set_skin_once(LLGLSLShader* shader, GLint location, GLint value)
    {
        if (location < 0)
        {
            return;
        }
        const LLVector4 vec((F32)value, 0.f, 0.f, 0.f);
        auto it = shader->mValue.find(location);
        if (it == shader->mValue.end() || it->second.mV[VX] != vec.mV[VX])
        {
            glUniform1i(location, value);
            shader->mValue[location] = vec;
        }
    }

    bool note_valid(U32 frame)
    {
        return sNote.mFrame == frame && sNote.mAvatar && sNote.mSkin.notNull();
    }

    // The entry's copy can serve a draw of [start, end] this frame
    bool entry_fresh(const Entry& e, const LLVertexBuffer* vb, U32 frame, U32 start, U32 end)
    {
        return e.mFrame == frame && e.mBuffer && e.mPaletteSerial != 0 && e.mPaletteSerial == sNote.mSerial &&
               e.mContentSerial == vb->getFSContentSerial() && !vb->isFSMapped() && start >= e.mSkinLo && end <= e.mSkinHi;
    }

    // LLVertexBuffer::sFSSkinOnceServes: setBuffer() asks whether the coming draws of vb will read its skinned
    // copy, so it sets the buffer up in the global vertex array object those draws use instead of in the
    // buffer's own one, which they would leave at once (and set every pointer up a second time)
    bool serves(const LLVertexBuffer* vb)
    {
        LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;
        const U32 frame = gFrameCount;
        if (!vb || !shader || !shader->mFeatures.hasObjectSkinning || !note_valid(frame) || sFrame != frame)
        {
            return false;
        }
        auto it = sEntries.find(Key{ vb, sNote.mAvatar, sNote.mSkin.get() });
        return it != sEntries.end() && it->second.mAvatarID == sNote.mAvatarID &&
               entry_fresh(it->second, vb, frame, it->second.mSkinLo, it->second.mSkinHi) &&
               skin_once_location(shader) >= 0;
    }

    // LLVertexBuffer::sFSSkinOnceHook: before a draw with an object skinning program
    void draw_hook(const LLVertexBuffer* vb, U32 start, U32 end)
    {
        LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;
        if (!vb || !shader)
        {
            return;
        }
        const U32 frame = gFrameCount;
        const U64 verts = (U64)(end >= start ? end - start + 1 : 0) * llmax(LLVertexBuffer::sFSInstanceCount, 1u);
        const GLint location = skin_once_location(shader);
        // only draws after this frame's pre-pass can read a copy: only they count towards making one
        const bool after_prepass = sFrame == frame;

        auto fallback = [&]()
        {
            vb->fsEndPreskinned();
            set_skin_once(shader, location, 0);
            ++sStats.mFallbackDraws;
            sStats.mFallbackVerts += verts;
        };

        if (!note_valid(frame))
        {   // no palette noted this frame: nothing to key the copy by
            fallback();
            ++sStats.mUnusable;
            return;
        }

        const Key key{ vb, sNote.mAvatar, sNote.mSkin.get() };
        auto it = sEntries.find(key);
        if (it == sEntries.end())
        {
            fallback();
            ++sStats.mNew;
            Entry& e = sEntries[key];
            e.mVB = const_cast<LLVertexBuffer*>(vb);
            e.mAvatarID = sNote.mAvatarID;
            e.mAvatar = sNote.mAvatar;
            e.mSkin = sNote.mSkin;
            e.mLastSeen = frame;
            if (after_prepass)
            {
                e.mDrawn = verts;
                e.mLo = start;
                e.mHi = end;
            }
            return;
        }

        Entry& e = it->second;
        if (e.mAvatarID != sNote.mAvatarID)
        {   // another avatar at a freed one's address: its copy is not this one's
            e.mAvatarID = sNote.mAvatarID;
            e.mFrame = U32_MAX;
            e.mDrawn = 0;
            e.mLo = U32_MAX;
            e.mHi = 0;
        }
        e.mLastSeen = frame;
        if (after_prepass)
        {
            e.mDrawn += verts;
            e.mLo = llmin(e.mLo, start);
            e.mHi = llmax(e.mHi, end);
        }

        const bool fresh = entry_fresh(e, vb, frame, start, end);
        if (fresh && location >= 0)
        {
            if (vb->fsBindPreskinned(e.mBuffer, e.mFirst, e.mCapacity))
            {
                ++sStats.mRebinds;
            }
            set_skin_once(shader, location, 1);
            ++sStats.mServedDraws;
            sStats.mServedVerts += verts;
            return;
        }

        fallback();
        if (fresh)
        {
            ++sStats.mNoUniform;
        }
        else if (e.mFrame == frame)
        {
            ++sStats.mStale;
        }
        else
        {
            ++sStats.mBelow;
        }
    }

    void install_hook(bool install)
    {
        LLVertexBuffer::sFSSkinOnceHook = install ? &draw_hook : nullptr;
        LLVertexBuffer::sFSSkinOnceServes = install ? &serves : nullptr;
    }
}

bool FSSkinOnce::wanted()
{
    static LLCachedControl<bool> setting(gSavedSettings, "FSRenderSkinOnce", false);
    return setting;
}

void FSSkinOnce::configureShaders(std::map<std::string, std::string>& global_defines)
{
    release();
    sBuilt = wanted() && gl_supported();
    if (sBuilt)
    {
        global_defines["FS_SKIN_ONCE"] = "1";
        install_hook(true);
        // FSRenderSkinOnceGPUDriven: the GPU-driven rigged programs read the copies too when two more storage blocks
        // fit in their vertex shader (the setting itself is read per frame, no rebuild)
        GLint vs_blocks = 0;
        GLint bindings = 0;
        glGetIntegerv(GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS, &vs_blocks);
        glGetIntegerv(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, &bindings);
        sGDDBuilt = vs_blocks >= GDD_VS_BLOCKS && bindings > (GLint)GDD_OUT_BINDING[1];
        if (sGDDBuilt)
        {
            global_defines["FS_SKIN_ONCE_GDD"] = "1";
        }
        else
        {
            LL_INFOS("ShaderLoading") << "FSRenderSkinOnce: the GPU-driven rigged draws need " << GDD_VS_BLOCKS
                                      << " storage blocks in the vertex shader (the driver offers " << vs_blocks
                                      << "); they skin in the shader as before" << LL_ENDL;
        }
    }
    else if (wanted())
    {
        LL_INFOS("ShaderLoading") << "FSRenderSkinOnce: needs OpenGL 4.3 compute shaders; rigged meshes are skinned "
                                  << "in every pass as before" << LL_ENDL;
    }
}

void FSSkinOnce::release()
{
    install_hook(false);
    LLVertexBuffer::invalidateAttributeSetup();
    if (sProgram)
    {
        glDeleteProgram(sProgram);
    }
    sProgram = 0;
    sProgramTried = false;
    sSrcRegions = -1;
    sJob = -1;
    for (Output& out : sOut)
    {
        free_output(out);
    }
    sPalettes.release();
    sEntries.clear();
    sJobs.clear();
    sPaletteData.clear();
    sPaletteBases.clear();
    sNote = Note();
    sFrame = U32_MAX;
    sBuilt = false;
    sGDDBuilt = false;
    sLocShader = nullptr;
    sLocProgram = 0;
    sLocation = -1;
}

void FSSkinOnce::noteSkinImpl(const LLVOAvatar* avatar, const LLMeshSkinInfo* skin, U32 palette_serial)
{
    const U32 frame = gFrameCount;
    if (avatar != sNote.mAvatar || skin != sNote.mSkin.get() || frame != sNote.mFrame)
    {
        sNote.mAvatar = avatar;
        sNote.mAvatarID = avatar ? avatar->getID() : LLUUID::null;
        sNote.mSkin = skin;
        sNote.mFrame = frame;
    }
    sNote.mSerial = palette_serial;
}

bool FSSkinOnce::gddBuilt()
{
    return sGDDBuilt;
}

bool FSSkinOnce::gddCopy(const LLDrawInfo& params, U32 palette_serial, S32 base_vertex, GDDCopy& copy)
{
    static LLCachedControl<bool> setting(gSavedSettings, "FSRenderSkinOnceGPUDriven", true);
    if (!sGDDBuilt || !LLVertexBuffer::sFSSkinOnceHook || !setting)
    {
        return false;
    }
    const LLVertexBuffer* vb = params.mVertexBuffer.get();
    const LLVOAvatar* avatar = params.mAvatar.get();
    const LLMeshSkinInfo* skin = params.mSkinInfo.get();
    if (!vb || !avatar || !skin || params.mEnd < params.mStart)
    {
        return false;
    }
    const U32 frame = gFrameCount;
    const U32 start = params.mStart;
    const U32 end = params.mEnd;
    const U64 verts = (U64)(end - start + 1);
    // as draw_hook: only commands after this frame's pre-pass count towards making a copy
    const bool after_prepass = sFrame == frame;

    const Key key{ vb, avatar, skin };
    auto it = sEntries.find(key);
    if (it == sEntries.end())
    {
        ++sStats.mGDDFallbackDraws;
        ++sStats.mNew;
        Entry& e = sEntries[key];
        e.mVB = const_cast<LLVertexBuffer*>(vb);
        e.mAvatarID = avatar->getID();
        e.mAvatar = avatar;
        e.mSkin = skin;
        e.mLastSeen = frame;
        if (after_prepass)
        {
            e.mDrawn = verts;
            e.mLo = start;
            e.mHi = end;
        }
        return false;
    }

    Entry& e = it->second;
    const LLUUID& avatar_id = avatar->getID();
    if (e.mAvatarID != avatar_id)
    {   // another avatar at a freed one's address: its copy is not this one's
        e.mAvatarID = avatar_id;
        e.mFrame = U32_MAX;
        e.mDrawn = 0;
        e.mLo = U32_MAX;
        e.mHi = 0;
    }
    e.mLastSeen = frame;
    if (after_prepass)
    {
        e.mDrawn += verts;
        e.mLo = llmin(e.mLo, start);
        e.mHi = llmax(e.mHi, end);
    }

    // entry_fresh, with the palette build the command's palette is (the multi-draws note no palette)
    const bool fresh = e.mFrame == frame && e.mBuffer && e.mPaletteSerial != 0 && e.mPaletteSerial == palette_serial &&
                       e.mContentSerial == vb->getFSContentSerial() && !vb->isFSMapped() && start >= e.mSkinLo &&
                       end <= e.mSkinHi;
    U32 which = 2;
    if (fresh)
    {
        which = e.mBuffer == sOut[0].mGPUBuffer.name() ? 0 : (e.mBuffer == sOut[1].mGPUBuffer.name() ? 1 : 2);
    }
    if (which > 1 || e.mCapacity != sOut[which].mCapacity)
    {
        ++sStats.mGDDFallbackDraws;
        if (e.mFrame == frame)
        {
            ++sStats.mStale;
        }
        else
        {
            ++sStats.mBelow;
        }
        return false;
    }
    copy.mDelta = (S32)e.mFirst - base_vertex;
    copy.mCapacity = e.mCapacity;
    copy.mWhich = which;
    ++sStats.mGDDServedDraws;
    sStats.mGDDServedVerts += verts;
    sStats.mServedVerts += verts;
    return true;
}

void FSSkinOnce::gddBindBlocks(U32 program)
{
    if (!sGDDBuilt || !program)
    {
        return;
    }
    static const char* names[2] = { "FSSkinOnceOut0", "FSSkinOnceOut1" };
    for (U32 i = 0; i < 2; ++i)
    {
        const GLuint block = glGetProgramResourceIndex(program, GL_SHADER_STORAGE_BLOCK, names[i]);
        if (block != GL_INVALID_INDEX)
        {
            glShaderStorageBlockBinding(program, block, GDD_OUT_BINDING[i]);
        }
    }
}

void FSSkinOnce::gddBindOutputs()
{
    if (!sGDDBuilt)
    {
        return;
    }
    // A command only reads the output its header names, which exists; an output not made yet takes the other's
    // buffer so no block is left without one
    const GLuint first = sOut[0].mGPUBuffer.name() ? sOut[0].mGPUBuffer.name() : sOut[1].mGPUBuffer.name();
    const GLuint second = sOut[1].mGPUBuffer.name() ? sOut[1].mGPUBuffer.name() : sOut[0].mGPUBuffer.name();
    if (first)
    {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, GDD_OUT_BINDING[0], first);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, GDD_OUT_BINDING[1], second);
    }
}

void FSSkinOnce::gddUnbindOutputs()
{
    if (!sGDDBuilt)
    {
        return;
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, GDD_OUT_BINDING[0], 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, GDD_OUT_BINDING[1], 0);
}

void FSSkinOnce::beginFrame()
{
    if (!sBuilt || !LLVertexBuffer::sFSSkinOnceHook)
    {
        return;
    }
    const U32 frame = gFrameCount;
    if (frame == sFrame)
    {
        return;
    }
    sFrame = frame;
    // a palette noted last frame is no promise for this one (and holds a skin that may be going away)
    sNote = Note();
    log_stats();
    if (!wanted())
    {   // switched off, the shaders not reloaded yet: no copies, every draw skins in the shader
        return;
    }
    if (!ensure_program())
    {
        LL_WARNS_ONCE("Rendering") << "FSRenderSkinOnce: no skinning program; rigged meshes are skinned in every pass "
                                   << "as before" << LL_ENDL;
        install_hook(false);
        sEntries.clear();
        return;
    }
    LL_PROFILE_ZONE_NAMED_CATEGORY_AVATAR("skin once");
    ++sStats.mFrames;

    static LLCachedControl<F32> min_passes_setting(gSavedSettings, "FSRenderSkinOnceMinPasses", 3.f);
    static LLCachedControl<S32> budget_mb(gSavedSettings, "FSRenderSkinOnceBudgetMB", 192);
    const F64 min_passes = llclamp((F64)min_passes_setting, 1.0, 64.0);
    const U64 budget_bytes = llmin((U64)llclamp((S32)budget_mb, 16, 4096) << 20, sMaxBlockBytes);
    const U32 limit = (U32)llmin(budget_bytes / OUT_VERTEX_BYTES, (U64)U32_MAX / OUT_REGIONS);

    sJobs.clear();
    sPaletteData.clear();
    sPaletteBases.clear();
    U64 total = 0;
    for (auto it = sEntries.begin(); it != sEntries.end();)
    {
        Entry& e = it->second;
        // what the draws since the last pre-pass (last frame's, after its pre-pass) skinned
        const U64 drawn = e.mDrawn;
        const U32 drawn_lo = e.mLo;
        const U32 drawn_hi = e.mHi;
        const U32 copy_frame = e.mFrame;    // frame its copy last served, kept below if nothing changed
        e.mDrawn = 0;
        e.mLo = U32_MAX;
        e.mHi = 0;
        e.mFrame = U32_MAX;
        if (frame - e.mLastSeen > KEEP_FRAMES || e.mVB.isNull())
        {   // left view, a LOD changed, gone: drop it (and the buffer, the skin it holds)
            it = sEntries.erase(it);
            continue;
        }
        ++it;

        // Only the range last frame's draws of this palette covered: the buffer's other faces may be another
        // avatar's, skinned with its own palette by an entry of their own
        LLVertexBuffer* vb = e.mVB.get();
        const U32 buffer_verts = vb->getNumVerts();
        if (!drawn || !buffer_verts || drawn_lo > drawn_hi || drawn_lo >= buffer_verts)
        {
            continue;
        }
        const U32 lo = drawn_lo;
        const U32 hi = llmin(drawn_hi, buffer_verts - 1);
        const U32 verts = hi - lo + 1;
        if ((F64)drawn < min_passes * (F64)verts)
        {
            continue;
        }
        LLVOAvatar* avatar = entry_avatar(e);
        // The compute pass reads each attribute from the GL buffer holding it (fsAttributeLocation): the buffer's own,
        // or with FSPerfGeometryStore its slice's chunk buffer for that attribute
        // store buffers too (they were skinned in the shader, which with the store on was every buffer)
        //if (!avatar || e.mSkin.isNull() || !vb->getFSGLBuffer() || vb->fsInStore() || vb->isFSMapped() ||
        //    !vb->hasDataType(LLVertexBuffer::TYPE_VERTEX) || !vb->hasDataType(LLVertexBuffer::TYPE_WEIGHT4))
        if (!avatar || e.mSkin.isNull() || vb->isFSMapped() || !vb->hasDataType(LLVertexBuffer::TYPE_VERTEX) ||
            !vb->hasDataType(LLVertexBuffer::TYPE_WEIGHT4) || !source_readable(vb))
        {
            ++sStats.mUnusable;
            continue;
        }
        // The draws address the copy by the buffer's own vertex numbers, so vertex lo goes at least lo vertices
        // into the output (the attribute pointers can't start before it)
        const U64 first = llmax(total, (U64)lo);
        if (first + verts > limit)
        {
            ++sStats.mBudget;
            continue;
        }
        // what the stock loops build later this frame anyway (built once a frame per avatar and skin)
        const LLVOAvatar::MatrixPaletteCache& mpc = avatar->updateSkinInfoMatrixPalette(e.mSkin.get());
        const U32 count = (U32)llmin(mpc.mMatrixPalette.size(), (size_t)LLSkinningUtil::getMaxJointCount());
        if (!count || !mpc.mFSBuildSerial || mpc.mGLMp.size() < (size_t)count * 12)
        {
            ++sStats.mUnusable;
            continue;
        }
        // Skinned last frame (or kept since) into the output this frame doesn't write, with the same palette build
        // (no joint moved: an animation LOD skipped frame, a still pose, the palette cache) over the same contents and
        // a range that still covers the draws: the copy is still right, serve it again instead of skinning it again.
        // It stays valid until a frame with jobs writes that output, which then skins it again with the rest.
        const Output& other = sOut[sPing ^ 1];
        if (copy_frame == frame - 1 && e.mBuffer && e.mBuffer == other.mGPUBuffer.name() &&
            e.mCapacity == other.mCapacity && e.mPaletteSerial == mpc.mFSBuildSerial &&
            e.mContentSerial == vb->getFSContentSerial() && lo >= e.mSkinLo && hi <= e.mSkinHi)
        {
            e.mFrame = frame;
            ++sStats.mKept;
            continue;
        }
        sJobs.push_back({ &e, (U32)first, place_palette(mpc, count), mpc.mFSBuildSerial, lo, verts });
        total = first + verts;
    }
    if (sJobs.empty())
    {
        return;
    }

    Output& out = sOut[sPing];
    if (!ensure_output(out, (U32)total, limit))
    {
        return;
    }
    sStats.mOutVertices = sOut[0].mCapacity + sOut[1].mCapacity;

    LL_PROFILE_GPU_ZONE("skin once");
    if (!sPalettes.allocate(sPaletteData.size() * sizeof(F32), PALETTE_USAGE, sPaletteData.data(), GL_STREAM_DRAW))
    {
        return;
    }

    FSComputePass pass(sProgram);
    pass.storage(1, out.mGPUBuffer.name());
    pass.storage(2, sPalettes.name());
    for (const Job& job : sJobs)
    {
        Entry& e = *job.mEntry;
        LLVertexBuffer* vb = e.mVB.get();
        const U32 verts = job.mCount;
        const U32 lo = job.mLo;
        // each region read from vertex lo on (16 bytes a vertex in every one of them), out of the GL buffer holding
        // it: the buffer's own, or a store chunk's (FSPerfGeometryStore). An absent one binds the positions' buffer
        // so no block is left without one; the shader never reads it.
        GLuint position_buffer = 0;
        auto source = [vb, lo, &position_buffer, &pass](LLVertexBuffer::AttributeType type, GLuint binding) -> U32
        {
            U32 gl_buffer = 0;
            U32 offset = 0;
            if (vb->hasDataType(type))
            {
                vb->fsAttributeLocation(type, gl_buffer, offset);
            }
            if (type == LLVertexBuffer::TYPE_VERTEX)
            {
                position_buffer = gl_buffer;
            }
            pass.storage(binding, gl_buffer ? gl_buffer : position_buffer);
            return gl_buffer ? offset / VEC4_BYTES + lo : FS_NONE;
        };
        const U32 src_position = source(LLVertexBuffer::TYPE_VERTEX, SRC_BINDING[0]);
        const U32 src_normal = source(LLVertexBuffer::TYPE_NORMAL, SRC_BINDING[1]);
        const U32 src_tangent = source(LLVertexBuffer::TYPE_TANGENT, SRC_BINDING[2]);
        const U32 src_weight = source(LLVertexBuffer::TYPE_WEIGHT4, SRC_BINDING[3]);
        glUniform4ui(sSrcRegions, src_position, src_normal, src_tangent, src_weight);
        glUniform4ui(sJob, job.mFirst, verts, job.mPalette, out.mCapacity);
        pass.dispatch((verts + GROUP_SIZE - 1) / GROUP_SIZE, 1, 1);

        e.mFrame = frame;
        e.mFirst = job.mFirst - lo;     // where vertex 0 would be: a draw's vertex i is read at mFirst + i
        e.mSkinLo = lo;
        e.mSkinHi = lo + verts - 1;
        e.mBuffer = out.mGPUBuffer.name();
        e.mCapacity = out.mCapacity;
        e.mPaletteSerial = job.mPaletteSerial;
        e.mContentSerial = vb->getFSContentSerial();
        ++sStats.mJobs;
        sStats.mSkinned += verts;
    }
    // the passes read the copies as vertex attributes, and (FSRenderSkinOnceGPUDriven) the multi-draws as storage
    // (end() unbinds the sources, the output and the palettes: bindings 0 to 5)
    pass.end(FSGPU::STORAGE_WRITE, FSGPU::VERTEX_READ | (sGDDBuilt ? FSGPU::STORAGE_READ : 0));
    // the next frame writes the other output, never the one this frame's passes read
    sPing ^= 1;
}
