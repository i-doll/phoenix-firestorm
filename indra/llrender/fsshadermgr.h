/**
 * @file fsshadermgr.h
 * @brief Firestorm additions to LLShaderMgr (llshadermgr.cpp): the code shader objects are given
 *        ahead of their source, the shader binary cache check, the reserved uniforms the fork
 *        adds, and parallel shader compile.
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

#ifndef FS_SHADERMGR_H
#define FS_SHADERMGR_H

#include "stdtypes.h"
#include "llglheaders.h"

#include <map>
#include <string>
#include <vector>

// Parallel shader compile: every object compiled while a batch runs (LLShaderMgr::loadShaderFile
// adds them, LLShaderMgr::fsRunBatched clears them)
extern std::vector<GLuint> sFSBatchObjects;

// LLShaderMgr::loadShaderFile: code put ahead of a shader object's source. Each adds its lines
// to extra_code_text at extra_code_count and advances the count.
// Before the caller's defines: the global defines every object needs
void fsAddGlobalShaderDefines(GLchar** extra_code_text, GLuint& extra_code_count, std::map<std::string, std::string>* defines);
// After the caller's defines: skin SSS, foliage, alpha coverage and TAA texture LOD bias
void fsAddFeatureShaderCode(GLchar** extra_code_text, GLuint& extra_code_count, GLenum type, std::map<std::string, std::string>* defines, const std::string& filename);
// After diffuseLookup: fsDiffuseLookupLod for FSRenderAlphaCoverage
void fsAddDiffuseLookupLod(GLchar** extra_code_text, GLuint& extra_code_count, GLenum type, S32 texture_index_channels);

// LLShaderMgr::attachShaderFeatures: the fork's helper objects; true when one is needed and can't be attached
class LLGLSLShader;
bool fsAttachShadowFadeFails(LLGLSLShader* shader); // hasShadows: FS_SHADOW_EDGE_FADE
bool fsAttachFogFails(LLGLSLShader* shader);        // water fog: FS_HEIGHT_FOG, FS_AERIAL_LUT

// LLShaderMgr::initShaderCache: turns the binary cache off when the driver can't store programs
void fsCheckShaderCacheSupport(bool& mShaderCacheEnabled);

// LLShaderMgr::initAttribsAndUniforms: the fork's reserved uniforms at the end of the list
void fsAddReservedUniforms(std::vector<std::string>& mReservedUniforms);

#endif // FS_SHADERMGR_H
