/**
 * @file idweatherrender.cpp
 * @brief <ID> Weather rendering: the shelter map and its debug view.
 *
 * Part of Five's custom Firestorm fork.
 */

#include "llviewerprecompiledheaders.h"

#include "idweatherrender.h"

#include "fsrender/core/fsframedata.h"
#include "fsrender/core/fsframehooks.h"
#include "fsreversez.h"
#include "idheadless.h"
#include "idweather.h"
#include "llagent.h"
#include "lldrawable.h"
#include "llface.h"
#include "llframetimer.h"
#include "llgltfmaterial.h"
#include "llglslshader.h"
#include "llmaterial.h"
#include "llrender.h"
#include "llspatialpartition.h"
#include "lltextureentry.h"
#include "llvertexbuffer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerobject.h"
#include "llvieweroctree.h"
#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llviewertexture.h"
#include "llworld.h"
#include "pipeline.h"

#include "glm/gtc/type_ptr.hpp"

#include <cmath>
#include <vector>

namespace
{
    // Linksets whose root moves faster than this (m/s) are left out
    constexpr F32 MOVING_SPEED = 0.1f;
    // Faces fainter than this, and blended texels fainter than this, are no cover
    constexpr F32 MIN_ALPHA = 0.02f;
    // Alpha cut-off of Linden trees and grass, as the scene draws them
    constexpr F32 PLANT_MIN_ALPHA = 0.5f;
    constexpr size_t MAX_FACES = 20000;
    constexpr F64 CHECK_SECONDS = 2.0;
    constexpr F64 SETTLE_CHECK_SECONDS = 0.5;
    constexpr F64 SETTLE_SECONDS = 5.0;
    constexpr F64 FAILED_RETRY_SECONDS = 30.0;
    // Cleared value: nothing drawn (idWeatherUtil.glsl)
    constexpr F32 NOTHING = -1.0e9f;

    struct Draw
    {
        LLFace* mFace;
        const LLMatrix4* mModel;
        LLViewerTexture* mTexture;  // null: the texture's alpha is not tested
        F32 mAlpha;                 // the face's alpha
        F32 mMinAlpha;              // the least texel alpha × face alpha that counts as cover
        bool mKeepDown;             // faces turned down count too
        bool mWholeBuffer;          // a Linden tree: the face's buffer holds only its mesh
    };

    const LLMatrix4 IDENTITY;

    struct GatherCounts
    {
        U32 mTerrainFaces = 0;
        U32 mStaticFaces = 0;
        U32 mLinksetFaces = 0;
        U32 mPlantFaces = 0;
        U32 mMoving = 0;            // avatars, attachments, moving linksets
        U32 mInvisibleFaces = 0;
        U32 mRigged = 0;
        U32 mNoGeometry = 0;
        U32 mUnloaded = 0;          // blended or masked faces whose texture has not loaded yet
        bool mCapped = false;
    };

    void hashBytes(U64& hash, const void* data, size_t size)
    {
        const U8* bytes = static_cast<const U8*>(data);
        for (size_t i = 0; i < size; ++i)
        {
            hash ^= bytes[i];
            hash *= 0x100000001b3ULL;
        }
    }

    void hashDraw(U64& hash, const Draw& draw)
    {
        const LLVertexBuffer* buffer = draw.mFace->getVertexBuffer();
        const U32 values[4] = { draw.mFace->getGeomIndex(), draw.mFace->getGeomCount(), draw.mFace->getIndicesCount(),
                                (U32)draw.mFace->getIndicesStart() };
        const F32 alpha[2] = { draw.mAlpha, draw.mMinAlpha };
        hashBytes(hash, &draw.mFace, sizeof(draw.mFace));
        hashBytes(hash, &buffer, sizeof(buffer));
        hashBytes(hash, values, sizeof(values));
        hashBytes(hash, draw.mModel->mMatrix, sizeof(draw.mModel->mMatrix));
        hashBytes(hash, &draw.mTexture, sizeof(draw.mTexture));
        const LLGLuint name = draw.mTexture ? draw.mTexture->getTexName() : 0;
        hashBytes(hash, &name, sizeof(name));
        hashBytes(hash, alpha, sizeof(alpha));
        hashBytes(hash, &draw.mKeepDown, sizeof(draw.mKeepDown));
        if (draw.mWholeBuffer)
        {
            const U32 sizes[2] = { buffer->getNumVerts(), buffer->getNumIndices() };
            hashBytes(hash, sizes, sizeof(sizes));
        }
    }

    // Gathers the faces of the terrain and the objects inside the map's box. Prunes on each group's
    // extents, so only the branches that reach the box are walked.
    class Gather : public OctreeTraveler
    {
    public:
        Gather(std::vector<Draw>& out, LLViewerRegion* region, const LLVector3& min, const LLVector3& max, bool terrain,
               bool grass, GatherCounts& counts)
            : mOut(out), mRegion(region), mTerrain(terrain), mGrass(grass), mCounts(counts), mMin(min), mMax(max)
        {
        }

        void traverse(const OctreeNode* node) override
        {
            if (!node || node->getListenerCount() == 0)
            {
                return;
            }
            if (mOut.size() >= MAX_FACES)
            {
                mCounts.mCapped = true;
                return;
            }
            LLSpatialGroup* group = (LLSpatialGroup*)node->getListener(0);
            if (!group || group->isDead() || !reaches(group->getExtents()))
            {
                return;
            }
            OctreeTraveler::traverse(node);
        }

        void visit(const OctreeNode* branch) override
        {
            LLSpatialGroup* group = (LLSpatialGroup*)branch->getListener(0);
            if (!group)
            {
                return;
            }
            for (LLSpatialGroup::element_iter i = group->getDataBegin(); i != group->getDataEnd(); ++i)
            {
                LLDrawable* drawable = (LLDrawable*)(*i)->getDrawable();
                if (!drawable || drawable->isDead())
                {
                    continue;
                }
                if (drawable->isSpatialBridge())
                {
                    addLinkset((LLSpatialBridge*)drawable);
                }
                else if (!drawable->isActive())
                {
                    if (mTerrain)
                    {
                        addFaces(drawable, &mRegion->mRenderMatrix);
                        continue;
                    }
                    if (!reaches(drawable->getSpatialExtents()))
                    {
                        continue;
                    }
                    if (!isStillObject(drawable->getVObj()))
                    {
                        ++mCounts.mMoving;
                        continue;
                    }
                    // Grass is built in agent space, everything else static in region space
                    addFaces(drawable, mGrass ? &IDENTITY : &mRegion->mRenderMatrix);
                }
            }
        }

    private:
        bool reaches(const LLVector4a* ext) const
        {
            return ext[0][0] <= mMax.mV[VX] && ext[1][0] >= mMin.mV[VX] && ext[0][1] <= mMax.mV[VY] && ext[1][1] >= mMin.mV[VY] &&
                   ext[0][2] <= mMax.mV[VZ] && ext[1][2] >= mMin.mV[VZ];
        }

        static bool isPlant(const LLViewerObject* object)
        {
            return object && (object->getPCode() == LL_PCODE_LEGACY_TREE || object->getPCode() == LL_PCODE_LEGACY_GRASS);
        }

        static bool isStillObject(const LLViewerObject* object)
        {
            if (!object || object->isDead() || object->isAvatar() || object->isAttachment() || object->isHUDAttachment() ||
                (object->getPCode() != LL_PCODE_VOLUME && !isPlant(object)))
            {
                return false;
            }
            const LLViewerObject* root = object->getRootEdit();
            return root && !root->isAvatar() && !root->isAttachment() && !(root->getVelocity().length() > MOVING_SPEED);
        }

        // An object that moves as one (physical, or recently moved): its whole linkset, unless it is moving now
        void addLinkset(LLSpatialBridge* bridge)
        {
            LLDrawable* root = bridge->mDrawable;
            if (mTerrain || !root || root->isDead() || !reaches(bridge->getSpatialExtents()))
            {
                return;
            }
            if (!isStillObject(root->getVObj()))
            {
                ++mCounts.mMoving;
                return;
            }
            addFaces(root, &root->getRenderMatrix());
            for (LLViewerObject* child : root->getVObj()->getChildren())
            {
                LLDrawable* drawable = child ? child->mDrawable.get() : nullptr;
                if (drawable && !drawable->isDead() && child->getPCode() == LL_PCODE_VOLUME && !child->isAvatar())
                {
                    addFaces(drawable, drawable->isState(LLDrawable::ANIMATED_CHILD) ? &drawable->getWorldMatrix()
                                                                                     : &drawable->getRenderMatrix());
                }
            }
        }

        void addFaces(LLDrawable* drawable, const LLMatrix4* model)
        {
            if (drawable->isState(LLDrawable::RIGGED))
            {
                ++mCounts.mRigged;
                return;
            }
            const LLViewerObject* object = drawable->getVObj();
            const bool plant = !mTerrain && isPlant(object);
            const bool tree = plant && object->getPCode() == LL_PCODE_LEGACY_TREE;
            const S32 faces = drawable->getNumFaces();
            for (S32 i = 0; i < faces; ++i)
            {
                if (mOut.size() >= MAX_FACES)
                {
                    mCounts.mCapped = true;
                    return;
                }
                LLFace* face = drawable->getFace(i);
                if (!face)
                {
                    continue;
                }
                if (face->isState(LLFace::RIGGED))
                {
                    ++mCounts.mRigged;
                    continue;
                }
                const LLVertexBuffer* buffer = face->getVertexBuffer();
                if (!buffer || (tree ? buffer->getNumIndices() == 0 : face->getIndicesCount() == 0 || face->getGeomCount() == 0))
                {
                    ++mCounts.mNoGeometry;
                    continue;
                }
                Draw draw{ face, model, nullptr, 1.f, 0.f, false, tree };
                if (plant)
                {
                    draw.mTexture = face->getTexture();
                    draw.mMinAlpha = PLANT_MIN_ALPHA;
                    draw.mKeepDown = true;
                }
                else if (!mTerrain && !describeFace(face, draw))
                {
                    ++mCounts.mInvisibleFaces;
                    continue;
                }
                // Until it loads, the texture binds as the opaque default: the face would count as full cover.
                // Left out, it joins the draws (and changes the hash) once it has loaded.
                if (draw.mTexture && !draw.mTexture->hasGLTexture())
                {
                    ++mCounts.mUnloaded;
                    continue;
                }
                mOut.push_back(draw);
                if (mTerrain)
                {
                    ++mCounts.mTerrainFaces;
                }
                else if (plant)
                {
                    ++mCounts.mPlantFaces;
                }
                else if (model == &mRegion->mRenderMatrix)
                {
                    ++mCounts.mStaticFaces;
                }
                else
                {
                    ++mCounts.mLinksetFaces;
                }
            }
        }

        // How a face is drawn into the map, as the scene draws it: blended and masked faces are tested on
        // their texture's alpha and count both ways (a tree's leaf cards face down as often as up); opaque
        // faces ignore the texture's alpha. False when the face is too faint to be cover.
        static bool describeFace(LLFace* face, Draw& draw)
        {
            const LLTextureEntry* te = face->getTextureEntry();
            const LLGLTFMaterial* gltf = te ? te->getGLTFRenderMaterial() : nullptr;
            const bool blend = face->isInAlphaPool();
            bool mask = false;
            F32 cutoff = 0.f;
            if (gltf)
            {
                mask = !blend && gltf->mAlphaMode == LLGLTFMaterial::ALPHA_MODE_MASK;
                cutoff = gltf->mAlphaCutoff;
                draw.mAlpha = (blend || gltf->mAlphaMode != LLGLTFMaterial::ALPHA_MODE_OPAQUE) ? gltf->mBaseColor.mV[VALPHA] : 1.f;
            }
            else
            {
                const LLMaterial* material = te ? te->getMaterialParamsPtr() : nullptr;
                mask = !blend && material && material->getDiffuseAlphaMode() == LLMaterial::DIFFUSE_ALPHA_MODE_MASK;
                cutoff = material ? material->getAlphaMaskCutoff() / 255.f : 0.f;
                draw.mAlpha = te ? te->getColor().mV[VALPHA] : 1.f;
            }
            if (draw.mAlpha < MIN_ALPHA)
            {
                return false;
            }
            if (blend || mask)
            {
                draw.mTexture = face->getTexture(gltf ? LLRender::BASECOLOR_MAP : LLRender::DIFFUSE_MAP);
                draw.mMinAlpha = blend ? MIN_ALPHA : llmax(cutoff, MIN_ALPHA);
            }
            draw.mKeepDown = blend || mask || (gltf && gltf->mDoubleSided);
            return true;
        }

        std::vector<Draw>& mOut;
        LLViewerRegion* mRegion;
        bool mTerrain;
        bool mGrass;
        GatherCounts& mCounts;
        LLVector3 mMin;
        LLVector3 mMax;
    };

    void gather(std::vector<Draw>& out, const LLVector3& min, const LLVector3& max, GatherCounts& counts)
    {
        out.clear();
        counts = GatherCounts();
        for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
        {
            if (!region)
            {
                continue;
            }
            static const U32 partitions[] =
            {
                LLViewerRegion::PARTITION_TERRAIN,
                LLViewerRegion::PARTITION_VOLUME,
                LLViewerRegion::PARTITION_BRIDGE,
                LLViewerRegion::PARTITION_TREE,
                LLViewerRegion::PARTITION_GRASS,
            };
            for (U32 type : partitions)
            {
                LLSpatialPartition* part = region->getSpatialPartition(type);
                if (part && part->mOctree)
                {
                    Gather walk(out, region, min, max, type == LLViewerRegion::PARTITION_TERRAIN,
                                type == LLViewerRegion::PARTITION_GRASS, counts);
                    walk.traverse(part->mOctree);
                }
            }
        }
    }

    S32 resolutionFor(IDWeatherQuality quality)
    {
        switch (quality)
        {
        case IDWeatherQuality::Low:
            return 512;
        case IDWeatherQuality::Medium:
            return 1024;
        case IDWeatherQuality::High:
        default:
        {
            static LLCachedControl<F32> shadow_scale(gSavedSettings, "RenderShadowResolutionScale", 1.f);
            return shadow_scale < 1.f ? 1024 : 2048;
        }
        }
    }

    // Draws the gathered faces into the map, straight down over the square from corner (agent space) of
    // size metres, keeping the highest surface per texel. Every texel is cleared first.
    void drawMap(LLRenderTarget& map, const std::vector<Draw>& draws, const LLVector3& corner, F32 size, F32 centre_z)
    {
        static LLStaticHashedString s_model("id_shelter_model");
        static LLStaticHashedString s_view("id_shelter_view");
        static LLStaticHashedString s_alpha("id_shelter_alpha");
        static LLStaticHashedString s_keep_down("id_shelter_keep_down");

        gGL.flush();
        LLGLDepthTest depth(GL_FALSE, GL_FALSE);
        LLGLDisable cull(GL_CULL_FACE);
        LLGLDisable scissor(GL_SCISSOR_TEST);
        LLGLEnable blend(GL_BLEND);
        gGL.setColorMask(true, true);

        map.bindTarget();
        const GLfloat nothing[4] = { NOTHING, NOTHING, NOTHING, NOTHING };
        glClearBufferfv(GL_COLOR, 0, nothing);
        gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_ONE);
        glBlendEquationSeparate(GL_MAX, GL_MAX);

        LLGLSLShader& shader = gIDShelterProgram;
        shader.bind();
        shader.uniform4f(s_view, corner.mV[VX], corner.mV[VY], 2.f / size, centre_z);

        const LLMatrix4* model = nullptr;
        LLViewerTexture* texture = nullptr;
        bool first = true;
        for (const Draw& draw : draws)
        {
            if (draw.mModel != model)
            {
                model = draw.mModel;
                shader.uniformMatrix4fv(s_model, 1, GL_FALSE, (const GLfloat*)model->mMatrix);
            }
            if (first || draw.mTexture != texture)
            {
                texture = draw.mTexture;
                shader.bindTexture(LLShaderMgr::DIFFUSE_MAP,
                                   texture ? (LLTexture*)texture : (LLTexture*)LLViewerFetchedTexture::sWhiteImagep.get());
            }
            first = false;
            shader.uniform2f(s_alpha, draw.mAlpha, draw.mMinAlpha);
            shader.uniform1i(s_keep_down, draw.mKeepDown ? 1 : 0);
            LLFace* face = draw.mFace;
            LLVertexBuffer* buffer = face->getVertexBuffer();
            buffer->setBuffer();
            if (draw.mWholeBuffer)
            {
                buffer->drawRange(LLRender::TRIANGLES, 0, buffer->getNumVerts() - 1, buffer->getNumIndices(), 0);
            }
            else
            {
                buffer->drawRange(LLRender::TRIANGLES, face->getGeomIndex(), face->getGeomIndex() + face->getGeomCount() - 1,
                                  face->getIndicesCount(), face->getIndicesStart());
            }
        }

        shader.unbindTexture(LLShaderMgr::DIFFUSE_MAP);
        shader.unbind();
        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        gGL.setSceneBlendType(LLRender::BT_ALPHA);
        map.flush();
    }

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_SHELTER("ID Weather Shelter");
    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_SHELTER_DEBUG("ID Weather Shelter Debug");

    bool shelter_active()
    {
        return !gIDHeadless && IDWeatherRender::instance().shelterActive();
    }

    bool debug_active()
    {
        static LLCachedControl<bool> show(gSavedSettings, "IDWeatherDebugShelter", false);
        return show && !gIDHeadless && IDWeatherRender::instance().shelterWanted();
    }

    FSFrameHooks::Registration sShelter(FSFramePoint::AfterShadows, 0, "ID Weather Shelter", FTM_ID_WEATHER_SHELTER,
                                        [](FSFrameHookContext&) { IDWeatherRender::instance().updateShelter(); }, &shelter_active);
    FSFrameHooks::Registration sShelterDebug(FSFramePoint::PostAfterFinishing, 3100, "ID Weather Shelter Debug",
                                             FTM_ID_WEATHER_SHELTER_DEBUG,
                                             [](FSFrameHookContext& ctx)
                                             {
                                                 if (ctx.mSource && *ctx.mSource)
                                                 {
                                                     IDWeatherRender::instance().renderShelterDebug(**ctx.mSource);
                                                 }
                                             },
                                             &debug_active);
}

bool IDWeatherRender::shelterWanted() const
{
    return !gIDHeadless && IDWeather::instance().inEffect().mEnabled;
}

bool IDWeatherRender::shelterActive() const
{
    return shelterWanted() || mMap.isComplete();
}

void IDWeatherRender::updateShelter()
{
    if (!shelterWanted())
    {
        if (mMap.isComplete() || mValid)
        {
            release();
        }
        return;
    }
    LLViewerRegion* agent_region = gAgent.getRegion();
    if (!gIDShelterProgram.isComplete() || !agent_region)
    {
        return;
    }

    const F64 now = LLFrameTimer::getElapsedSeconds();
    const S32 res = resolutionFor(IDWeather::instance().inEffect().mQuality);
    const F32 size = 2.f * (SHELTER_HALF_M + SHELTER_MARGIN_M);
    const F64 texel = (F64)size / (F64)res;
    const LLVector3d camera = gAgent.getPosGlobalFromAgent(LLViewerCamera::getInstance()->getOrigin());

    const char* reason = nullptr;
    if (!mValid)
    {
        reason = "no map yet";
    }
    else if (mRes != res)
    {
        reason = "quality changed";
    }
    else if ((camera - mCentre).magVec() > SHELTER_MARGIN_M)
    {
        reason = "camera moved";
    }
    if (agent_region->getHandle() != mRegionHandle)
    {
        mRegionHandle = agent_region->getHandle();
        mSettleUntil = now + SETTLE_SECONDS;
        if (!reason)
        {
            reason = "region changed";
        }
    }
    const bool redraw = reason != nullptr;
    const F64 interval = now < mSettleUntil ? SETTLE_CHECK_SECONDS : CHECK_SECONDS;
    if (!redraw && mLastCheck >= 0.0 && now >= mLastCheck && now - mLastCheck < interval)
    {
        return;
    }
    mLastCheck = now;

    S64 origin_x = mOriginX;
    S64 origin_y = mOriginY;
    LLVector3d centre = mCentre;
    if (redraw)
    {
        origin_x = (S64)floor(camera.mdV[VX] / texel) - res / 2;
        origin_y = (S64)floor(camera.mdV[VY] / texel) - res / 2;
        centre = camera;
    }

    const LLVector3 corner = gAgent.getPosAgentFromGlobal(LLVector3d((F64)origin_x * texel, (F64)origin_y * texel, centre.mdV[VZ]));
    const LLVector3 min(corner.mV[VX], corner.mV[VY], corner.mV[VZ] - SHELTER_DEPTH_M);
    const LLVector3 max(corner.mV[VX] + size, corner.mV[VY] + size, corner.mV[VZ] + SHELTER_DEPTH_M);

    static std::vector<Draw> draws;
    GatherCounts counts;
    gather(draws, min, max, counts);
    if (counts.mCapped)
    {
        LL_WARNS_ONCE("IDWeather") << "Shelter map: more than " << MAX_FACES << " faces around the camera, the rest left out" << LL_ENDL;
    }
    U64 hash = 0xcbf29ce484222325ULL;
    for (const Draw& draw : draws)
    {
        hashDraw(hash, draw);
    }
    if (!redraw && hash == mHash)
    {
        draws.clear();
        return;
    }
    if (!reason)
    {
        reason = "geometry changed";
    }

    if (!mMap.isComplete() || (S32)mMap.getWidth() != res)
    {
        if (mFailedAt >= 0.0 && now - mFailedAt < FAILED_RETRY_SECONDS && now >= mFailedAt)
        {
            draws.clear();
            return;
        }
        mMap.release();
        if (!mMap.allocate(res, res, GL_R32F, false))
        {
            LL_WARNS("IDWeather") << "Shelter map: a " << res << "x" << res << " map could not be allocated" << LL_ENDL;
            mMap.release();
            mValid = false;
            mFailedAt = now;
            draws.clear();
            return;
        }
        mFailedAt = -1.0;
    }

    drawMap(mMap, draws, corner, size, corner.mV[VZ]);
    LL_DEBUGS("IDWeather") << "Shelter map drawn (" << reason << "): " << res << "x" << res << ", " << draws.size() << " faces ("
                           << counts.mStaticFaces << " static, " << counts.mLinksetFaces << " in linksets, " << counts.mPlantFaces << " plants, " << counts.mTerrainFaces
                           << " terrain" << (counts.mCapped ? ", capped" : "") << "); left out: " << counts.mMoving
                           << " avatars, attachments or moving objects, " << counts.mInvisibleFaces << " invisible faces, "
                           << counts.mRigged << " rigged, " << counts.mNoGeometry << " without geometry, " << counts.mUnloaded
                           << " with textures still loading" << LL_ENDL;
    draws.clear();

    mValid = true;
    mRes = res;
    mTexel = texel;
    mOriginX = origin_x;
    mOriginY = origin_y;
    mCentre = centre;
    mHash = hash;
}

bool IDWeatherRender::bindShelter(LLGLSLShader& shader)
{
    static LLStaticHashedString s_rect("id_shelter_rect");
    static LLStaticHashedString s_valid("id_shelter_valid");

    const bool valid = mValid && mMap.isComplete();
    if (valid)
    {
        const LLVector3 corner = gAgent.getPosAgentFromGlobal(LLVector3d((F64)mOriginX * mTexel, (F64)mOriginY * mTexel, 0.0));
        const F32 size = (F32)((F64)mRes * mTexel);
        shader.bindTexture(LLShaderMgr::ID_SHELTER_MAP, &mMap, false, LLTexUnit::TFO_POINT);
        shader.uniform4f(s_rect, corner.mV[VX], corner.mV[VY], size, 1.f / size);
    }
    shader.uniform1i(s_valid, valid ? 1 : 0);
    return valid;
}

void IDWeatherRender::renderShelterDebug(LLRenderTarget& target)
{
    static LLStaticHashedString s_inv_proj("id_inv_proj");
    static LLStaticHashedString s_view_to_agent("id_view_to_agent");

    const FSFrameData& frame = FSFrameData::get();
    LLRenderTarget& screen = gPipeline.mRT->deferredScreen;
    LLGLSLShader& shader = gIDShelterDebugProgram;
    if (!mValid || !frame.mCameraTaken || !screen.getDepth() || !shader.isComplete())
    {
        return;
    }

    const glm::mat4 inv_proj(glm::inverse(FSReverseZ::depthProjection(frame.mCamera.mProj)));
    const glm::mat4 view_to_agent(glm::inverse(frame.mCamera.mView));

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLEnable blend(GL_BLEND);

    target.bindTarget();
    shader.bind();
    shader.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &screen, true);
    bindShelter(shader);
    shader.uniformMatrix4fv(s_inv_proj, 1, GL_FALSE, glm::value_ptr(inv_proj));
    shader.uniformMatrix4fv(s_view_to_agent, 1, GL_FALSE, glm::value_ptr(view_to_agent));
    gGL.blendFunc(LLRender::BF_SOURCE_ALPHA, LLRender::BF_ONE_MINUS_SOURCE_ALPHA, LLRender::BF_ZERO, LLRender::BF_ONE);

    gPipeline.mScreenTriangleVB->setBuffer();
    gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);

    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    shader.unbindTexture(LLShaderMgr::ID_SHELTER_MAP);
    shader.unbindTexture(LLShaderMgr::DEFERRED_DEPTH);
    shader.unbind();
    target.flush();
}

void IDWeatherRender::release()
{
    mMap.release();
    mValid = false;
    mRes = 0;
    mTexel = 0.0;
    mHash = 0;
    mRegionHandle = 0;
    mLastCheck = -1.0;
    mSettleUntil = -1.0;
    mFailedAt = -1.0;
}
