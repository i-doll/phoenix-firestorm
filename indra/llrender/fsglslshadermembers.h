/**
 * @file fsglslshadermembers.h
 * @brief The fork's LLGLSLShader members, kept out of llglslshader.h. That header includes this file once, as the last
 * thing in the LLGLSLShader class body, just before its closing brace. No include guard: it is only ever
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

// Included inside class LLGLSLShader (llglslshader.h), once, at the end of the class body: no include guard.

public:
    // While set, enableTexture leaves the active texture unit alone when the unit
    // already has the requested texture type: the LLTexUnit bind that follows makes the unit
    // active itself if it binds anything. Only for code whose follow-up GL work all goes through
    // LLTexUnit (bindDeferredShaderFast), never for raw GL calls on "the active unit".
    static bool sFSLazyTextureEnable;

    // Parallel shader compile (LLShaderMgr::fsRunBatched): createShader() inside a
    // batch submits the compile and link and returns; fsResolveShader() finishes the program
    // once the driver is done.
    bool fsResolveShader();

    // Build serial (LLVOAvatar::MatrixPaletteCache::mFSBuildSerial) of the skinning palette
    // last uploaded to this program by LLRenderPass::uploadMatrixPalette, 0 = unknown. Shadow passes
    // and cascades used to upload the same palette again for every pass.
    U32 mFSPaletteSerial = 0;

    // Last value of each single 3x3 or 4x4 matrix uniform (uniformMatrix3fv/4fv): model and texture
    // matrices are set for every draw, mostly to what the program already holds
    struct FSMatrixValue
    {
        F32 mV[16];
        U8 mSize = 0;   // floats held, 0: not known
    };
    std::vector<FSMatrixValue> mFSMatValue;
    bool fsMatrixUnchanged(GLint location, U32 count, GLboolean transpose, const GLfloat* v, U8 size);
    // Last values of each small uniform array (count 2 and more) set by the uniform*v calls, by location
    struct FSArrayValue
    {
        U32 mCount = 0;     // elements held, 0: not known
        U8 mType = 0;       // the call's type tag
        std::vector<U32> mWords;
    };
    std::vector<FSArrayValue> mFSArrayValue;
    bool fsArrayUnchanged(GLint location, U32 count, U8 type, U8 words, const void* v);

    // LLDrawPoolAlpha prepares its programs at their first bind in a pass: the pass number
    // this program waits for that in (0: none). Defines checked on hot paths, set from mDefines by
    // createShader. sFSHeightFog: sGlobalDefines has FS_HEIGHT_FOG (set where they are).
    U32 mFSAlphaPrepPass = 0;
    bool mFSSpecularAA = false;
    bool mFSSkinLighting = false;
    U32 mFSSkinSerial = 0;      // the set of skin lighting values it holds (fs_bind_skin_lighting), 0: none
    static bool sFSHeightFog;

    // Deferred uniforms: values a caller wants this program to hold from now on, set at its next bind (fsApplyDeferred,
    // from bind()) instead of binding it now just to set them. For state set on many programs of which a pass draws
    // with few (the alpha pool's hair, OIT output and glass sweeps): each sweep used to bind every program, with its
    // flush, vertex setup and, while marked dirty, the whole environment upload. A later value for the same name
    // replaces an earlier one, so the program ends up with what eager sets would have left. The caller must leave
    // the program unbound after deferring (LLGLSLShader::unbind), so its next use binds it. Cleared by unload().
    void fsDeferUniform1i(const LLStaticHashedString& name, GLint v);
    void fsDeferUniform1f(const LLStaticHashedString& name, GLfloat v);
    void fsDeferUniform2f(const LLStaticHashedString& name, GLfloat x, GLfloat y);
    void fsDeferUniform4f(const LLStaticHashedString& name, GLfloat x, GLfloat y, GLfloat z, GLfloat w);
    bool fsHasDeferred() const { return !mFSDeferred.empty(); }
    void fsApplyDeferred();
    void fsClearDeferred() { mFSDeferred.clear(); }

private:
    struct FSDeferredUniform
    {
        const LLStaticHashedString* mName;  // the callers' statics
        GLfloat mV[4];
        U8 mCount;      // 1, 2 or 4
        bool mInt;      // uniform1i
    };
    std::vector<FSDeferredUniform> mFSDeferred;
    void fsDefer(const LLStaticHashedString& name, bool is_int, U8 count, GLfloat x, GLfloat y, GLfloat z, GLfloat w);

    // Parallel shader compile
    bool fsSubmitShader();
    bool fsCreateShaderSync();
    bool fsFinishCreateShader(bool success);
    bool fsSubmitIfBatching(bool& result); // createShader(): true when submitted to a batch
    bool fsSkipPendingBind();   // bind(): true when a batched program can't be used yet
    bool mFSPending = false;    // linked inside a batch, not resolved yet
    bool mFSLinked = false;     // link already submitted and checked; mapAttributes must not relink
