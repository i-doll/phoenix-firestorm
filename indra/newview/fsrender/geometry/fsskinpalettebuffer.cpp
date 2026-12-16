/**
 * @file fsskinpalettebuffer.cpp
 * @brief Rigged mesh joint palettes written once per frame into one uniform buffer (FSPerfRiggedPaletteBuffer)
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

#include "llviewerprecompiledheaders.h"

#include "fsrender/geometry/fsskinpalettebuffer.h"
#include "fsrender/core/fsgpu.h"
#include "fsrender/geometry/fsskinonce.h"   // FSRenderSkinOnceGPUDriven
#include "fsrender/gpudriven/fsgddcommon.h" // FSGDDDrawCommand

#include "fsavatarweather.h"

#include "llframetimer.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llskinningutil.h"
#include "llspatialpartition.h"
#include "llviewercontrol.h"
#include "llvoavatar.h"
#include "pipeline.h"
#include "v3math.h"

#include <unordered_map>
#include <vector>

namespace
{
    // Block layout (std140, objectSkinV.glsl): vec4 header (skin origin, palette size), then the
    // palette, 48 bytes a matrix. Every range bound is the block's full size, so no shader read can
    // fall outside it whatever the palette's own size.
    constexpr U32 HEADER_BYTES = 16;
    constexpr U32 MATRIX_BYTES = 48;
    constexpr U32 INITIAL_BYTES = 1024 * 1024;

    bool sBuilt = false;
    // bound as a uniform block range, and read as storage through glName (the GPU-driven passes, skin once)
    FSGPUBuffer sBuffer;
    constexpr U32 BUFFER_USAGE = FSGPU::BUFFER_UNIFORM | FSGPU::BUFFER_STORAGE | FSGPU::BUFFER_UPLOAD | FSGPU::BUFFER_COPY_DST;
    U32 sCapacity = 0;
    U32 sUsed = 0;
    U32 sFrame = U32_MAX;
    U32 sAlign = 0;
    U32 sBlockBytes = 0;
    U32 sBoundOffset = U32_MAX;
    U32 sGeneration = 0;                    // storages so far (FSSkinPaletteBuffer::generation)
    std::unordered_map<U32, U32> sOffsets;  // build serial -> offset, this frame
    std::vector<F32> sScratch;
    U32 sWindowPeak = 0;                    // most bytes any frame used in the current window
    U32 sWindowFrames = 0;

    // FSRenderSkinOnceGPUDriven: the headers naming a skinned copy (two vec4s, only ever read as storage, so 16 byte
    // aligned), this storage's, by what they hold
    constexpr U32 COPY_HEADER_BYTES = 32;
    struct CopyKey
    {
        S32 mDelta;
        U32 mSerial;    // the palette build (its skin_origin)
        U32 mWhich;
        bool operator==(const CopyKey& o) const { return mDelta == o.mDelta && mSerial == o.mSerial && mWhich == o.mWhich; }
    };
    struct CopyKeyHash
    {
        size_t operator()(const CopyKey& k) const
        {
            return std::hash<U64>()(((U64)(U32)k.mDelta << 32) ^ ((U64)k.mSerial << 1) ^ k.mWhich);
        }
    };
    std::unordered_map<CopyKey, U32, CopyKeyHash> sCopyOffsets;

    // Gives the buffer new storage of sCapacity bytes; ranges already drawn with keep the old one. False only when
    // there was no buffer and none could be made.
    bool orphan()
    {
        if (!sBuffer.allocate(sCapacity, BUFFER_USAGE, nullptr, GL_STREAM_DRAW))
        {
            return false;
        }
        sUsed = 0;
        sOffsets.clear();
        sCopyOffsets.clear();
        sBoundOffset = U32_MAX;
        ++sGeneration;
        return true;
    }

    // The first write of a frame starts new storage (and now and then a smaller one)
    void begin_write()
    {
        const U32 frame = LLFrameTimer::getFrameCount();
        if (frame != sFrame)
        {
            sFrame = frame;
            // The storage only grew: one crowded moment kept it at its largest for the session. When no frame of the
            // last ~600 used a quarter of it, it halves (the busiest of them still fits in half its new size).
            sWindowPeak = llmax(sWindowPeak, sUsed);
            if (++sWindowFrames >= 600)
            {
                if (sCapacity > INITIAL_BYTES && sWindowPeak < sCapacity / 4)
                {
                    sCapacity = llmax(INITIAL_BYTES, sCapacity / 2);
                }
                sWindowPeak = 0;
                sWindowFrames = 0;
            }
            orphan();
        }
    }

    bool ensureBuffer()
    {
        if (sBuffer.isAllocated())
        {
            return true;
        }
        if (!sAlign)
        {
            GLint align = 256;
            glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &align);
            // a multiple of 16 too: the storage buffer view counts offsets in vec4s
            sAlign = ((U32)llclamp(align, 16, 1024) + 15) & ~15u;
            sBlockBytes = HEADER_BYTES + MATRIX_BYTES * LLSkinningUtil::getMaxJointCount();
        }
        sCapacity = INITIAL_BYTES;
        if (!orphan())
        {
            sCapacity = 0;
            return false;
        }
        return true;
    }
}

// FSRenderSkinOnceGPUDriven: written there first unless this storage has it
U32 FSSkinPaletteBuffer::copyOffsetOf(const FSSkinOnce::GDDCopy& copy, U32 serial, const LLVector3& skin_origin)
{
    if (!ensureBuffer())
    {
        return U32_MAX;
    }
    begin_write();
    const CopyKey key{ copy.mDelta, serial, copy.mWhich };
    auto it = sCopyOffsets.find(key);
    if (it != sCopyOffsets.end())
    {
        return it->second;
    }
    U32 offset = (sUsed + 15) & ~15u;
    if (offset + COPY_HEADER_BYTES > sCapacity)
    {   // full: as offsetOf
        sCapacity = llmax(sCapacity * 2, sBlockBytes + sAlign);
        orphan();
        offset = 0;
    }
    // objectSkinV.glsl (FS_SKIN_ONCE_GDD): a negative joint count marks the copy; the second vec4 holds uints
    U32 header[8];
    const F32 first[4] = { skin_origin.mV[VX], skin_origin.mV[VY], skin_origin.mV[VZ], -1.f };
    memcpy(header, first, sizeof(first));
    header[4] = (U32)copy.mDelta;
    header[5] = copy.mCapacity;
    header[6] = copy.mWhich;
    header[7] = 0;
    sBuffer.upload(offset, COPY_HEADER_BYTES, header);
    sUsed = offset + COPY_HEADER_BYTES;
    sCopyOffsets[key] = offset;
    return offset;
}

bool FSSkinPaletteBuffer::wanted()
{
    static LLCachedControl<bool> setting(gSavedSettings, "FSPerfRiggedPaletteBuffer", false);
    return setting;
}

void FSSkinPaletteBuffer::setShadersBuilt(bool built)
{
    sBuilt = built;
    if (!built)
    {
        release();
    }
}

bool FSSkinPaletteBuffer::active()
{
    return sBuilt;
}

U32 FSSkinPaletteBuffer::offsetOf(U32 serial, const F32* matrices, U32 count, const LLVector3& skin_origin)
{
    if (!ensureBuffer())
    {
        return U32_MAX;
    }
    begin_write();

    if (serial != 0)
    {
        auto it = sOffsets.find(serial);
        if (it != sOffsets.end())
        {
            return it->second;
        }
    }

    count = llmin(count, LLSkinningUtil::getMaxJointCount());
    const U32 bytes = HEADER_BYTES + MATRIX_BYTES * count;
    U32 offset = (sUsed + sAlign - 1) / sAlign * sAlign;
    if (offset + sBlockBytes > sCapacity)
    {
        // Full: start over in storage twice the size (draws already recorded keep theirs)
        sCapacity = llmax(sCapacity * 2, sBlockBytes + sAlign);
        orphan();
        offset = 0;
    }

    sScratch.resize(bytes / sizeof(F32));
    sScratch[0] = skin_origin.mV[VX];
    sScratch[1] = skin_origin.mV[VY];
    sScratch[2] = skin_origin.mV[VZ];
    sScratch[3] = (F32)count;
    memcpy(sScratch.data() + 4, matrices, MATRIX_BYTES * count);

    sBuffer.upload(offset, bytes, sScratch.data());
    sUsed = offset + bytes;
    if (serial != 0)
    {
        sOffsets[serial] = offset;
    }
    return offset;
}

void FSSkinPaletteBuffer::bind(U32 serial, const F32* matrices, U32 count, const LLVector3& skin_origin)
{
    const U32 offset = offsetOf(serial, matrices, count, skin_origin);
    if (offset == U32_MAX)
    {
        return;
    }
    if (offset != sBoundOffset)
    {
        glBindBufferRange(GL_UNIFORM_BUFFER, LLGLSLShader::UB_FS_SKIN_PALETTE, sBuffer.name(), offset, sBlockBytes);
        sBoundOffset = offset;
    }
}

U32 FSSkinPaletteBuffer::generation()
{
    return sGeneration;
}

U32 FSSkinPaletteBuffer::glName()
{
    return sBuffer.name();
}

bool FSSkinPaletteBuffer::drawable(LLDrawInfo& params)
{
    if (params.mAvatar.isNull() || params.mSkinInfo.isNull())
    {
        return false;
    }
    return !params.mAvatar->updateSkinInfoMatrixPalette(params.mSkinInfo.get()).mMatrixPalette.empty();
}

bool FSSkinPaletteBuffer::place(const std::vector<LLDrawInfo*>& drawn, const std::vector<LLDrawInfo*>& stock,
                                std::vector<U32>& offsets, U32& generation, const std::vector<FSGDDDrawCommand>* commands)
{
    // the palettes once (the entries stay put: unordered_map nodes, built at most once a frame)
    static std::vector<const LLVOAvatar::MatrixPaletteCache*> palettes;
    palettes.clear();
    for (LLDrawInfo* params : drawn)
    {
        if (!params || !drawable(*params))
        {   // the caller only gives drawable ones
            return false;
        }
        palettes.push_back(&params->mAvatar->updateSkinInfoMatrixPalette(params->mSkinInfo.get()));
    }
    const size_t drawn_count = palettes.size();
    for (LLDrawInfo* params : stock)
    {
        if (params && drawable(*params))
        {
            palettes.push_back(&params->mAvatar->updateSkinInfoMatrixPalette(params->mSkinInfo.get()));
        }
    }

    // FSRenderSkinOnceGPUDriven: which drawn batches read their skinned copy (asked once each: it counts them)
    static std::vector<FSSkinOnce::GDDCopy> copies;
    static std::vector<U8> copied;
    copied.assign(drawn_count, 0);
    if (commands && commands->size() == drawn_count && FSSkinOnce::gddBuilt())
    {
        copies.resize(drawn_count);
        for (size_t i = 0; i < drawn_count; ++i)
        {
            copied[i] = FSSkinOnce::gddCopy(*drawn[i], palettes[i]->mFSBuildSerial, (*commands)[i].mBaseVertex, copies[i]);
        }
    }

    offsets.resize(drawn_count);
    for (U32 attempt = 0; attempt < 4; ++attempt)
    {
        const U32 start = sGeneration;
        for (size_t i = 0; i < palettes.size(); ++i)
        {
            const LLVOAvatar::MatrixPaletteCache& mpc = *palettes[i];
            // the count the stock upload passes (fs_upload_palette, fsdrawpool.cpp); a batch reading its copy, the copy's header
            const U32 offset = i < drawn_count && copied[i]
                                   ? copyOffsetOf(copies[i], mpc.mFSBuildSerial, mpc.mSkinOrigin)
                                   : offsetOf(mpc.mFSBuildSerial, mpc.mGLMp.data(), (U32)mpc.mMatrixPalette.size(), mpc.mSkinOrigin);
            // above 2^24 vec4s the offset would run into the weather slot's bits (never near: 256 MB of palettes)
            llassert(offset == U32_MAX || offset / 16 <= FS_GDD_PALETTE_OFFSET_MASK);
            if (offset == U32_MAX || offset / 16 > FS_GDD_PALETTE_OFFSET_MASK)
            {
                return false;
            }
            if (i < drawn_count)
            {
                offsets[i] = offset / 16;
            }
        }
        if (start == sGeneration)
        {
            generation = start;
            return sBuffer.isAllocated();
        }
    }
    return false;
}

U32 fsGDDWeatherSlotBits(const LLDrawInfo& params)
{
    const S32 slot = params.mFSWeatherAvatar ? FSAvatarWeather::instance().slot(params.mFSWeatherAvatar.get()) : 0;
    const U32 face = slot != 0 && params.mFSWeatherFace ? FS_GDD_WEATHER_FACE_BIT : 0;
    return (((U32)slot & FS_GDD_WEATHER_SLOT_MASK) << FS_GDD_WEATHER_SLOT_SHIFT) | face;
}

U64 fsGDDWeatherCacheSalt()
{
    const U64 generation = FSAvatarWeather::instance().slotGeneration();
    return (generation * 0x9E3779B97F4A7C15ull) ^ (LLPipeline::sImpostorRender ? 0xD1B54A32D192ED03ull : 0);
}

void FSSkinPaletteBuffer::release()
{
    sBuffer.release();
    sCapacity = 0;
    sUsed = 0;
    sFrame = U32_MAX;
    sBoundOffset = U32_MAX;
    sOffsets.clear();
    sCopyOffsets.clear();
    ++sGeneration;
}
