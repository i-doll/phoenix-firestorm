/**
 * @file fsvertexbuffer.h
 * @brief Firestorm additions to LLVertexBuffer, kept out of llvertexbuffer.cpp: the state that file and
 * fsvertexbuffer.cpp share. The LLVertexBuffer members are declared in llvertexbuffer.h.
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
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

#ifndef FS_VERTEXBUFFER_H
#define FS_VERTEXBUFFER_H

#include "stdtypes.h"
#include "fsglstream.h" // FSRenderThread (gen_buffer)
#include "llthread.h"   // on_main_thread (delete_buffers)

#include <atomic>
#include <vector>

// CPU copies the VBO pool lets go of, freed on a worker thread when this goes out of scope (fsvertexbuffer.cpp)
struct FSFreeLater
{
    std::vector<U8*> mBlocks;
    ~FSFreeLater();
};

// fsAddExternalBytes: vertex memory held outside the pool, counted in LLVertexBuffer::getBytesAllocated
extern std::atomic<S64> sFSExternalBytes;

// see LLVertexBuffer::getFSContentSerial()
extern std::atomic<U32> sFSNextContentSerial;

// Parallel geometry: see FSMapRecorder in llvertexbuffer.h
extern std::atomic<bool> sFSMapRecordingActive;

// Defined in llvertexbuffer.cpp, for fsvertexbuffer.cpp: the calling thread's attribute setup cache, and new
// layout identities (both in an anonymous namespace there)
U64& fsConfiguredAttributeLayoutID();
U32& fsConfiguredAttributeBuffer();
U32& fsConfiguredAttributeMask();
U64 fsNextAttributeLayoutID();

// gen_buffer() (llvertexbuffer.cpp) while the render thread records: true when ret holds a new name
bool fsGenBufferRecording(U32& ret); // U32: GLuint, without the GL headers here

#endif // FS_VERTEXBUFFER_H
