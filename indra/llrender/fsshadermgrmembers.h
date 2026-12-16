/**
 * @file fsshadermgrmembers.h
 * @brief The fork's LLShaderMgr members, kept out of llshadermgr.h. That header includes this file once, as the last
 * thing in the LLShaderMgr class body, just before its closing brace. No include guard: it is only ever
 * included there, inside the class, so it must not be included anywhere else.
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

// Included inside class LLShaderMgr (llshadermgr.h), once, at the end of the class body: no include guard.

public:
    // Parallel shader compile (FSPerfParallelShaderCompile).
    // fsRunBatched() runs one load phase with every compile and link submitted to the driver
    // up front (GL_KHR_parallel_shader_compile), and reads the results once at the end.
    // If anything in the batch fails, the phase's programs are unloaded and the phase runs
    // again the classic way, so the fallback and error logging are the original ones.
    bool fsRunBatched(const std::function<bool()>& load_phase);
    bool fsIsBatching() const { return mFSBatching; }
    // Called by LLGLSLShader while a batch is open
    void fsAddPendingProgram(LLGLSLShader* shader);
    void fsForgetPendingProgram(LLGLSLShader* shader);
    bool fsResolvePendingProgram(LLGLSLShader* shader);
    void fsNoteProgramCreated(LLGLSLShader* shader, bool from_cache);
    bool fsCheckLinkStatus(GLuint program);
    bool fsBatchShaderObject(GLenum error, GLuint ret); // loadShaderFile(): true when the object joins the open batch
    // Load timing: call fsBeginLoadStats() at the start of a full shader load and
    // fsEndLoadStats() at the end; the end call writes one log line.
    void fsBeginLoadStats(bool parallel_requested);
    void fsEndLoadStats();
    // The manager, or null before it is made and after it is gone (instance() stops the viewer then)
    static LLShaderMgr* fsInstanceOrNull() { return sInstance; }

    // FSPerfGPUDrivenRigged: the key in mVertexShaderObjects of avatar/objectSkinV.glsl compiled with
    // FS_GDD_RIGGED (LLViewerShaderMgr::loadBasicShaders), attached instead of it for LLShaderFeatures::mFSGDDSkinning
    static constexpr const char* FS_GDD_SKIN_OBJECT = "avatar/objectSkinV.glsl#FS_GDD_RIGGED";

    // Parallel shader compile state
    bool mFSParallelRequested = false;          // FSPerfParallelShaderCompile, set per load
    bool mFSBatching = false;                   // a batch is open: compiles are not checked yet
    bool mFSBatchFailed = false;
    std::vector<GLuint> mFSPendingObjects;      // shared objects (loadBasicShaders) to check
    std::vector<LLGLSLShader*> mFSPendingPrograms; // linked, not yet resolved
    std::vector<LLGLSLShader*> mFSBatchPrograms;   // every program created in the batch
    U32 mFSProgramsCompiled = 0;
    U32 mFSProgramsCached = 0;
    U32 mFSObjectsCompiled = 0;
    U32 mFSBatchRetries = 0;
    F64 mFSLoadStart = 0.0;
    std::map<std::string, std::string> mFSLastGlobalDefines;
