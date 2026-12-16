/**
 * @file fsglslshader.h
 * @brief Firestorm's LLGLSLShader helpers, see fsglslshader.cpp.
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

#ifndef FS_GLSLSHADER_H
#define FS_GLSLSHADER_H

#include "stdtypes.h"
#include "llglheaders.h"
#include "fsglstream.h" // FSGLStream::DirectScope (LLGLSLShader::createShader)

// Indexed texture channels to generate into one shader file of a program (LLGLSLShader::createShader).
S32 fsIndexedChannelsFor(GLenum type, S32 channels, bool& lookup_done);

// Binds the fork's uniform blocks with fixed binding points (LLGLSLShader::mapUniforms).
void fsBindUniformBlocks(GLuint program_object);

// True when object is one of LLShaderMgr's shared shader objects (the basic shaders, mVertexShaderObjects and
// mFragmentShaderObjects), which every program built later attaches again (LLGLSLShader::unloadInternal). Unloading
// one program must not delete them: a program loaded from the binary cache attaches none, so a shared object can be
// attached to no other program, and deleting it left a dead handle behind. The next program built from source then
// linked without it ("call to undefined function getGBuffer" for the tiled sun light programs built after login).
// LLViewerShaderMgr::setShaders empties the maps before it unloads every program, so a full reload deletes them as before.
bool fsIsSharedShaderObject(GLuint object);

#endif // FS_GLSLSHADER_H
