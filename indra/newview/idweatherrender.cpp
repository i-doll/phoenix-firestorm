/**
 * @file idweatherrender.cpp
 * @brief <ID> Weather rendering: the shelter map and its debug view, the falling rain and snow, and the wet ground's memory.
 *
 * Part of Five's custom Firestorm fork.
 */

#include "llviewerprecompiledheaders.h"

#include "idweatherrender.h"

#include "fsrender/core/fsframedata.h"
#include "fsrender/core/fsframehooks.h"
#include "fsrender/core/fsshaderutil.h"
#include "fsrender/environment/fsaerialperspective.h"
#include "fsrender/environment/fsfoginterior.h"
#include "fsrender/gbuffer/fsmotionvectors.h"
#include "fsrender/post/fsfsr.h"
#include "fsblocktimer.h"
#include "fsglstream.h"
#include "fsreversez.h"
#include "idheadless.h"
#include "idweather.h"
#include "idweatherfog.h"
#include "llagent.h"
#include "lldrawable.h"
#include "lldrawpoolalpha.h"
#include "llenvironment.h"
#include "lldir.h"
#include "llface.h"
#include "llframetimer.h"
#include "llgltfmaterial.h"
#include "llglslshader.h"
#include "llimagegl.h"
#include "llimagepng.h"
#include "llmaterial.h"
#include "llrender.h"
#include "llsky.h"
#include "llspatialpartition.h"
#include "llsurface.h"
#include "lltextureentry.h"
#include "llvertexbuffer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerobject.h"
#include "llvieweroctree.h"
#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llviewertexture.h"
#include "llvovolume.h"
#include "llworld.h"
#include "pipeline.h"
#include "workqueue.h"

#include "glm/gtc/type_ptr.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <vector>

extern bool gCubeSnapshot;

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
    // The debris canopy and floor maps' side, over the shelter map's square
    constexpr S32 CANOPY_RES = 256;

    // Whether a face's texels are foliage for the canopy map: a blended or masked face where its colour is leafy, a Linden
    // tree or grass always
    enum Foliage : U8 { FOLIAGE_NEVER, FOLIAGE_BY_COLOUR, FOLIAGE_ALWAYS };

    struct Draw
    {
        LLFace* mFace;
        const LLMatrix4* mModel;
        LLViewerTexture* mTexture;  // null: the texture's alpha is not tested
        F32 mAlpha;                 // the face's alpha
        F32 mMinAlpha;              // the least texel alpha × face alpha that counts as cover
        bool mKeepDown;             // faces turned down count too
        bool mWholeBuffer;          // a Linden tree: the face's buffer holds only its mesh
        Foliage mFoliage;
        LLColor3 mTint;             // the face's colour, sRGB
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
        hashBytes(hash, &draw.mFoliage, sizeof(draw.mFoliage));
        hashBytes(hash, draw.mTint.mV, sizeof(draw.mTint.mV));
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
                Draw draw{ face, model, nullptr, 1.f, 0.f, false, tree, FOLIAGE_NEVER, LLColor3::white };
                if (plant)
                {
                    draw.mTexture = face->getTexture();
                    draw.mMinAlpha = PLANT_MIN_ALPHA;
                    draw.mKeepDown = true;
                    draw.mFoliage = FOLIAGE_ALWAYS;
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
                draw.mTint = srgbColor3(LLColor3(gltf->mBaseColor));
            }
            else
            {
                const LLMaterial* material = te ? te->getMaterialParamsPtr() : nullptr;
                mask = !blend && material && material->getDiffuseAlphaMode() == LLMaterial::DIFFUSE_ALPHA_MODE_MASK;
                cutoff = material ? material->getAlphaMaskCutoff() / 255.f : 0.f;
                draw.mAlpha = te ? te->getColor().mV[VALPHA] : 1.f;
                if (te)
                {
                    draw.mTint = LLColor3(te->getColor());
                }
            }
            if (draw.mAlpha < MIN_ALPHA)
            {
                return false;
            }
            if (blend || mask)
            {
                draw.mTexture = face->getTexture(gltf ? LLRender::BASECOLOR_MAP : LLRender::DIFFUSE_MAP);
                draw.mMinAlpha = blend ? MIN_ALPHA : llmax(cutoff, MIN_ALPHA);
                draw.mFoliage = FOLIAGE_BY_COLOUR;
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

    // Sets a face's own uniforms before it is drawn; false leaves the face out
    using EachDraw = std::function<bool(LLGLSLShader&, const Draw&)>;

    // Draws the gathered faces with the bound shader, each with its model matrix, texture and alpha test. Leaves the
    // diffuse map bound.
    void drawFaces(LLGLSLShader& shader, const std::vector<Draw>& draws, const EachDraw& each = nullptr)
    {
        static LLStaticHashedString s_model("id_shelter_model");
        static LLStaticHashedString s_alpha("id_shelter_alpha");
        static LLStaticHashedString s_keep_down("id_shelter_keep_down");

        const LLMatrix4* model = nullptr;
        LLViewerTexture* texture = nullptr;
        bool first = true;
        for (const Draw& draw : draws)
        {
            if (each && !each(shader, draw))
            {
                continue;
            }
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
    }

    // Draws the gathered faces into the map, straight down over the square from corner (agent space) of
    // size metres, keeping the highest value per texel. Every texel is cleared first.
    void drawMap(LLRenderTarget& map, LLGLSLShader& shader, const std::vector<Draw>& draws, const LLVector3& corner, F32 size,
                 F32 centre_z, const LLColor4& clear, const EachDraw& each = nullptr)
    {
        static LLStaticHashedString s_view("id_shelter_view");

        gGL.flush();
        LLGLDepthTest depth(GL_FALSE, GL_FALSE);
        LLGLDisable cull(GL_CULL_FACE);
        LLGLDisable scissor(GL_SCISSOR_TEST);
        LLGLEnable blend(GL_BLEND);
        gGL.setColorMask(true, true);

        map.bindTarget();
        glClearBufferfv(GL_COLOR, 0, clear.mV);
        gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_ONE);
        glBlendEquationSeparate(GL_MAX, GL_MAX);

        shader.bind();
        shader.uniform4f(s_view, corner.mV[VX], corner.mV[VY], 2.f / size, centre_z);
        drawFaces(shader, draws, each);

        shader.unbindTexture(LLShaderMgr::DIFFUSE_MAP);
        shader.unbind();
        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        gGL.setSceneBlendType(LLRender::BT_ALPHA);
        map.flush();
    }

    // The debris canopy (RG32F: x 1 where foliage, y its top) and the floor under it (R32F: the top of all that is not foliage,
    // the terrain too), over the shelter map's square
    void drawCanopyMaps(LLRenderTarget& canopy, LLRenderTarget& floor_map, const std::vector<Draw>& draws, const LLVector3& corner,
                        F32 size, F32 centre_z)
    {
        static LLStaticHashedString s_floor("id_canopy_floor");
        static LLStaticHashedString s_foliage("id_canopy_foliage");
        static LLStaticHashedString s_tint("id_canopy_tint");

        for (S32 pass = 0; pass < 2; ++pass)
        {
            const bool floor_pass = pass == 1;
            drawMap(floor_pass ? floor_map : canopy, gIDWeatherCanopyProgram, draws, corner, size, centre_z,
                    floor_pass ? LLColor4(NOTHING, NOTHING, NOTHING, NOTHING) : LLColor4(0.f, NOTHING, 0.f, 0.f),
                    [floor_pass](LLGLSLShader& shader, const Draw& draw)
                    {
                        if (floor_pass ? draw.mFoliage == FOLIAGE_ALWAYS : draw.mFoliage == FOLIAGE_NEVER)
                        {
                            return false;
                        }
                        shader.uniform1i(s_floor, floor_pass ? 1 : 0);
                        shader.uniform1i(s_foliage, (GLint)draw.mFoliage);
                        shader.uniform3fv(s_tint, 1, draw.mTint.mV);
                        return true;
                    });
        }
    }

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_SHELTER("ID Weather Shelter");
    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_SHELTER_DEBUG("ID Weather Shelter Debug");
    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_RAIN("ID Weather Rain");
    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_RAIN_FAR("ID Weather Distant Rain");
    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_LIGHTNING("ID Weather Lightning");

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

    bool rain_active()
    {
        IDWeatherRender& render = IDWeatherRender::instance();
        if (render.rainWanted())
        {
            return true;
        }
        render.releaseRain();
        return false;
    }

    // After the FSR media mask, before its reactive mask
    FSFrameHooks::Registration sRain(FSFramePoint::PostHDRScene, -50, "ID Weather Rain", FTM_ID_WEATHER_RAIN,
                                     [](FSFrameHookContext& ctx) { IDWeatherRender::instance().renderRain(ctx.mPipe); }, &rain_active,
                                     true);

    bool lightning_active()
    {
        return IDWeatherRender::instance().lightningWanted();
    }

    FSFrameHooks::Registration sLightning(FSFramePoint::PostHDRScene, -60, "ID Weather Lightning", FTM_ID_WEATHER_LIGHTNING,
                                          [](FSFrameHookContext& ctx) { IDWeatherRender::instance().renderLightning(ctx.mPipe); },
                                          &lightning_active, true);

    bool rain_far_active()
    {
        return IDWeatherRender::instance().rainFarWanted();
    }

    FSFrameHooks::Registration sRainFar(FSFramePoint::AfterWater, 0, "ID Weather Distant Rain", FTM_ID_WEATHER_RAIN_FAR,
                                        [](FSFrameHookContext& ctx) { IDWeatherRender::instance().renderRainFar(ctx.mPipe); },
                                        &rain_far_active, true);

    // The drops' lattices are fixed in the world, in cells of this size (a common multiple of the drop box's
    // 44 m, the splashes' 36 m and the landed flakes' 24 m, and of the box's 30 m height)
    constexpr F64 RAIN_LATTICE_XY = 1584.0;
    constexpr F64 RAIN_LATTICE_Z = 30.0;
    constexpr F64 RAIN_CLOCK_WRAP = 3600.0;
    constexpr F64 RAIN_DRIFT_WRAP = 100000.0;
    constexpr U32 RAIN_DROPS = 45000;
    constexpr U32 RAIN_SPLASHES = 9000;
    constexpr U32 SNOW_LANDED = 1200;
    constexpr U32 RAIN_MAX_LIGHTS = 8;
    constexpr F32 RAIN_LIGHT_FALLOFF = 0.5f;    // the stock deferred lights' fudge (DEFERRED_LIGHT_FALLOFF in pipeline.cpp)

    constexpr F32 WET_TEXELS_PER_M = 4.f;
    // Terrain heights: 256 cells of 0.5 m over 128 m, the corner snapped to 4 m
    constexpr S32 GROUND_RES = 256;
    constexpr F64 GROUND_EXTENT_M = 128.0;
    constexpr F64 GROUND_CELL_M = GROUND_EXTENT_M / GROUND_RES;
    constexpr F64 GROUND_SNAP_M = 4.0;
    constexpr F64 GROUND_REFRESH_SECONDS = 2.0;
    constexpr F64 GROUND_KEEP_SECONDS = 1500.0;
    constexpr F32 NO_GROUND = -1.0e4f;

    // The weather fog's ground (AV fog_ground.rs): 256 cells of 4 m over 1024 m, the corner snapped to 32 m
    constexpr S32 FOG_GROUND_RES = 256;
    constexpr F64 FOG_GROUND_EXTENT_M = 1024.0;
    constexpr F64 FOG_GROUND_CELL_M = FOG_GROUND_EXTENT_M / FOG_GROUND_RES;
    constexpr F64 FOG_GROUND_SNAP_M = 32.0;
    constexpr F64 FOG_GROUND_REFRESH_SECONDS = 4.0;
    constexpr F64 FOG_GROUND_LAND_SECONDS = 1.0;
    constexpr S32 FOG_GROUND_SMOOTH = 4;
    // Raw units outside LLRender's, bound once a frame: idWeatherFogF.glsl's layout bindings
    constexpr GLuint FOG_GROUND_UNIT = 53;
    constexpr GLuint FOG_SHELTER_UNIT = 55;
    constexpr GLuint FOG_NOISE_UNIT = 50;
    // The volume's noise (AV fog.rs NOISE_SIZE, NOISE_STRENGTH): made by idWeatherFogNoiseC.glsl in groups of 4^3
    constexpr GLsizei FOG_NOISE_SIZE = 64;
    constexpr GLsizei FOG_NOISE_LEVELS = 7;
    constexpr GLuint FOG_NOISE_GROUP = 4;
    constexpr F32 FOG_NOISE_STRENGTH = 0.85f;
    // The fog's flow grid (AV fog.rs FLOW_*): cells of 0.5 m following the camera in 2 m steps, its bottom 8 m below the
    // camera, stepped by idWeatherFogFlowC.glsl in groups of 4^3; its walls drawn at 2 texels a cell
    constexpr S32 FOG_FLOW_DIMS[3] = { 96, 96, 32 };
    constexpr F64 FOG_FLOW_CELL_M = 0.5;
    constexpr F64 FOG_FLOW_SNAP_M = 2.0;
    constexpr F64 FOG_FLOW_BELOW_M = 8.0;
    constexpr U32 FOG_FLOW_STEPS = 4;
    static_assert(FOG_FLOW_STEPS % 2 == 0, "the latest flow lands in mFogFlowTex[0]");
    constexpr GLuint FOG_FLOW_GROUP = 4;
    constexpr S32 FOG_WALLS_TEXELS = 2;
    constexpr GLuint FOG_FLOW_UNIT = 56;
    // idWeatherFogWallsF.glsl's and idWeatherFogFlowC.glsl's layout bindings, during the passes only
    constexpr GLuint FOG_FLOW_IMAGE_SOLID = 0;
    constexpr GLuint FOG_FLOW_IMAGE_PREV = 1;
    constexpr GLuint FOG_FLOW_IMAGE_OUT = 2;
    enum FogFlowUniform { FLOW_GRID, FLOW_DIMS, FLOW_SHIFT, FLOW_GROUND_RECT, FLOW_SHELTER_RECT, FLOW_UNIFORMS };
    constexpr const char* FOG_FLOW_UNIFORM_NAMES[FLOW_UNIFORMS] = { "id_fog_flow", "id_fog_flow_dims", "id_fog_flow_shift",
                                                                    "id_fog_ground_rect", "id_fog_shelter_rect" };

    void bindFogUnit(GLuint unit, GLuint name, GLenum target = GL_TEXTURE_2D)
    {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(target, name);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
    }

    // One box pass of FOG_GROUND_SMOOTH cells each side, along the rows or the columns; the edges average the cells they have
    void fogBoxPass(const std::vector<F32>& src, std::vector<F32>& dst, bool along_rows)
    {
        const S32 n = FOG_GROUND_RES;
        for (S32 y = 0; y < n; ++y)
        {
            for (S32 x = 0; x < n; ++x)
            {
                const S32 c = along_rows ? x : y;
                const S32 a = llmax(c - FOG_GROUND_SMOOTH, 0);
                const S32 b = llmin(c + FOG_GROUND_SMOOTH, n - 1);
                F32 sum = 0.f;
                for (S32 k = a; k <= b; ++k)
                {
                    sum += along_rows ? src[y * n + k] : src[k * n + x];
                }
                dst[y * n + x] = sum / (F32)(b - a + 1);
            }
        }
    }

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_FOG_GROUND("ID Weather Fog Ground");

    bool fog_ground_active()
    {
        return IDWeatherRender::instance().fogGroundActive();
    }

    // After the northern lights, before the shadows and everything that draws the fog
    FSFrameHooks::Registration sFogGround(FSFramePoint::BeforeShadows, 10, "ID Weather Fog Ground", FTM_ID_WEATHER_FOG_GROUND,
                                          [](FSFrameHookContext&)
                                          {
                                              IDWeatherRender::instance().updateFogGround();
                                              IDWeatherRender::instance().updateFogNoise();
                                          }, &fog_ground_active,
                                          true);

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_FOG_FLOW("ID Weather Fog Flow");
    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_FOG_WALLS("ID Weather Fog Walls");

    bool fog_flow_active()
    {
        return IDWeatherRender::instance().fogFlowActive();
    }

    // After the shelter map, whose faces and cover it reads, before the volume draws the fog
    FSFrameHooks::Registration sFogFlow(FSFramePoint::AfterShadows, 5, "ID Weather Fog Flow", FTM_ID_WEATHER_FOG_FLOW,
                                        [](FSFrameHookContext&) { IDWeatherRender::instance().updateFogFlow(); }, &fog_flow_active);

    // The debris pool (AV debris.rs): four vec4 a particle, stepped by idWeatherDebrisC.glsl in groups of 64, its storage
    // buffer bound during the step only
    constexpr GLsizeiptr DEBRIS_STRIDE = 64;
    constexpr U32 DEBRIS_GROUP = 64;
    constexpr GLuint DEBRIS_POOL_BINDING = 0;
    constexpr F32 DEBRIS_MAX_STEP = 0.1f;
    constexpr F32 DEBRIS_MAX_SHARE = 0.95f;
    constexpr U32 DEBRIS_FLAG_STREAM = 1;
    constexpr U32 DEBRIS_FLAG_CANOPY = 2;
    enum DebrisUniform { DEBRIS_CAMERA, DEBRIS_WIND, DEBRIS_LOOK, DEBRIS_RATES, DEBRIS_SHELTER_RECT, DEBRIS_SHELTER_VALID, DEBRIS_UNIFORMS };
    constexpr const char* DEBRIS_UNIFORM_NAMES[DEBRIS_UNIFORMS] = { "id_debris_camera", "id_debris_wind", "id_debris_look",
                                                                    "id_debris_rates", "id_shelter_rect", "id_shelter_valid" };

    U32 debrisPoolFor(IDWeatherQuality quality)
    {
        switch (quality)
        {
        case IDWeatherQuality::Low:
            return 2048;
        case IDWeatherQuality::Medium:
            return 6144;
        case IDWeatherQuality::High:
        default:
            return 16384;
        }
    }

    bool debrisCaps()
    {
        return gGLManager.mGLVersion >= 4.3f && glDispatchCompute && glMemoryBarrier && glBindBufferBase && glClearBufferData &&
               glTexBuffer && glUniform4ui;
    }

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_DEBRIS("ID Weather Debris");

    bool debris_active()
    {
        IDWeatherRender& render = IDWeatherRender::instance();
        if (render.debrisWanted())
        {
            return true;
        }
        render.releaseDebris();
        return false;
    }

    // After the shelter map, which it lands on, the fog flow and the wet memory
    FSFrameHooks::Registration sDebris(FSFramePoint::AfterShadows, 15, "ID Weather Debris", FTM_ID_WEATHER_DEBRIS,
                                       [](FSFrameHookContext&) { IDWeatherRender::instance().updateDebris(); }, &debris_active);

    // idWeatherDebrisV.glsl's layout binding for the pool, read as a buffer texture during the draw only
    constexpr GLuint DEBRIS_POOL_UNIT = 57;
    // idWeatherDebrisC.glsl's layout bindings for the canopy and floor maps, during the step only
    constexpr GLuint DEBRIS_CANOPY_UNIT = 58;
    constexpr GLuint DEBRIS_FLOOR_UNIT = 59;
    constexpr U32 DEBRIS_VERTICES = 12;

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_DEBRIS_DRAW("ID Weather Debris Draw");

    bool debris_draw_active()
    {
        return IDWeatherRender::instance().debrisActive() && gIDDebrisProgram.isComplete();
    }

    // After the lightning, before the rain, so the rain's copy of the scene holds the debris
    FSFrameHooks::Registration sDebrisDraw(FSFramePoint::PostHDRScene, -55, "ID Weather Debris Draw", FTM_ID_WEATHER_DEBRIS_DRAW,
                                           [](FSFrameHookContext& ctx) { IDWeatherRender::instance().renderDebris(ctx.mPipe); },
                                           &debris_draw_active, true);

    // The trail map: 2048 texels over the footprints' reach, its corner snapped to 32 texels
    constexpr U32 TRAIL_SIZE = 2048;
    constexpr F32 TRAIL_SNAP_TEXELS = 32.f;
    constexpr F64 TRAIL_REDRAW_SECONDS = 0.5;
    // Each sole is kept over a base near the avatar to keep its half-float steps small
    constexpr F32 TRAIL_REBASE_M = 100.f;
    constexpr F32 TRAIL_NO_SOLE = -1.0e4f;
    // Fallen snow (s at full fall) that leaves a print 1/e of its depth (idSnowPrintV.glsl)
    constexpr F32 TRAIL_PRINT_AGE = 240.f;
    constexpr U32 PRINTS_PER_ROW = 128;
    constexpr U32 PRINT_ROWS = IDWeatherTrail::MAX_PRINTS / PRINTS_PER_ROW;
    static_assert(sizeof(IDSnowPrint) == 8 * sizeof(F32), "a print is two RGBA32F texels");

    // Two of the largest bolts at once: a 64-segment channel and five 16-segment forks each (IDThunder::buildBolt)
    constexpr U32 LIGHTNING_SEGMENTS = 2 * (64 + 5 * 16);
    constexpr U32 LIGHTNING_TEXELS = 5;
    std::vector<IDBoltSegment> sBolts;

    void bindRainLook(LLGLSLShader& shader)
    {
        static LLStaticHashedString s_wind("id_rain_wind");
        static LLStaticHashedString s_look("id_rain_look");

        const IDWeather& weather = IDWeather::instance();
        const IDRainLook& look = weather.rainLook();
        const IDWeatherWind& wind = weather.wind();
        const LLVector2 wind_now = weather.windInEffect() ? wind.mNow : LLVector2::zero;
        const F32 drift_x = (F32)fmod(wind.mDrift[0], RAIN_DRIFT_WRAP);
        const F32 drift_y = (F32)fmod(wind.mDrift[1], RAIN_DRIFT_WRAP);
        shader.uniform4f(s_wind, drift_x, drift_y, wind_now.mV[VX], wind_now.mV[VY]);
        shader.uniform4f(s_look, llclamp(look.mFall, 0.f, 1.f), look.mSnowing ? 1.f : 0.f, look.mFlakeScale, (F32)look.mQuality);
    }

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_WET("ID Weather Wet Memory");

    bool wet_active()
    {
        return IDWeatherRender::instance().wetActive();
    }

    // After the shelter map, which it reads
    FSFrameHooks::Registration sWet(FSFramePoint::AfterShadows, 10, "ID Weather Wet Memory", FTM_ID_WEATHER_WET,
                                    [](FSFrameHookContext&) { IDWeatherRender::instance().updateWet(); }, &wet_active);

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_AURORA("ID Weather Northern Lights");

    bool aurora_active()
    {
        return IDWeatherRender::instance().auroraActive();
    }

    FSFrameHooks::Registration sAurora(FSFramePoint::BeforeShadows, 0, "ID Weather Northern Lights", FTM_ID_WEATHER_AURORA,
                                       [](FSFrameHookContext&) { IDWeatherRender::instance().updateAurora(); }, &aurora_active);

    constexpr U32 AURORA_SKY_W = 2048 + 2;
    constexpr U32 AURORA_SKY_H = 640;
    constexpr U32 AURORA_FIELD_W = 768 + 2;
    constexpr U32 AURORA_FIELD_H = 240;
    constexpr F64 AURORA_HALF_ROWS_WITHIN = 0.06;
    constexpr U32 AURORA_KEPT_FRAMES = 240;

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_WET_SURFACES("ID Weather Wet Ground");

    bool wet_surfaces_active()
    {
        IDWeatherRender& render = IDWeatherRender::instance();
        if (render.wetSurfacesWanted())
        {
            return true;
        }
        render.releaseWetSurfaces();
        return false;
    }

    // After the motion vectors (0 and 10)
    FSFrameHooks::Registration sWetSurfaces(FSFramePoint::AfterGBuffer, 20, "ID Weather Wet Ground", FTM_ID_WEATHER_WET_SURFACES,
                                            [](FSFrameHookContext& ctx) { IDWeatherRender::instance().renderWetSurfaces(ctx.mPipe); },
                                            &wet_surfaces_active, true);

    void bindWetTime(LLGLSLShader& shader)
    {
        static LLStaticHashedString s_time("id_wet_time");

        const IDWeather& weather = IDWeather::instance();
        const IDRainLook& look = weather.rainLook();
        const F32 clock = (F32)fmod(weather.rainClock(), RAIN_CLOCK_WRAP);
        const F32 liquid = look.mSnowing ? 0.f : llclamp(look.mRain, 0.f, 1.f);
        shader.uniform4f(s_time, clock, liquid, (F32)look.mQuality, 0.f);
    }

    // Zero vertices for instanced quads whose shaders place the corners themselves
    LLPointer<LLVertexBuffer> quadVertices(U32 count = 6)
    {
        LLPointer<LLVertexBuffer> vb = new LLVertexBuffer(LLVertexBuffer::MAP_VERTEX);
        LLStrider<LLVector3> pos;
        if (!vb->allocateBuffer(count, 0) || !vb->getVertexStrider(pos))
        {
            return nullptr;
        }
        for (U32 i = 0; i < count; ++i)
        {
            *pos++ = LLVector3::zero;
        }
        vb->unmapBuffer();
        return vb;
    }

    // The nearest point lights (agent xyz and radius; linear colour and falloff) for idRainLamps. Returns how many.
    S32 gatherRainLights(LLPipeline& pipe, F32 (&light_pos)[RAIN_MAX_LIGHTS * 4], F32 (&light_col)[RAIN_MAX_LIGHTS * 4])
    {
        S32 light_count = 0;
        static std::vector<LLDrawable*> nearby;
        pipe.fsGetNearbyLights(nearby);
        for (LLDrawable* drawable : nearby)
        {
            if (light_count >= (S32)RAIN_MAX_LIGHTS)
            {
                break;
            }
            LLVOVolume* volume = (drawable && !drawable->isDead()) ? drawable->getVOVolume() : nullptr;
            // Point lights only: Aurora leaves the projectors out
            if (!volume || volume->isLightSpotlight() || (volume->isAttachment() && !LLPipeline::sRenderAttachedLights))
            {
                continue;
            }
            // The reach the deferred light passes give it
            const F32 radius = volume->getLightRadius() * 1.5f;
            const LLColor3 color = volume->getLightLinearColor();
            if (radius <= 0.001f || color.magVecSquared() < 0.001f)
            {
                continue;
            }
            const LLVector3 pos = volume->getRenderPosition();
            F32* p = light_pos + light_count * 4;
            F32* c = light_col + light_count * 4;
            p[0] = pos.mV[VX];
            p[1] = pos.mV[VY];
            p[2] = pos.mV[VZ];
            p[3] = radius;
            c[0] = color.mV[VRED];
            c[1] = color.mV[VGREEN];
            c[2] = color.mV[VBLUE];
            c[3] = volume->getLightFalloff(RAIN_LIGHT_FALLOFF);
            ++light_count;
        }
        return light_count;
    }
}

bool IDWeatherRender::shelterWanted() const
{
    const IDWeather& weather = IDWeather::instance();
    return !gIDHeadless && (weather.inEffect().mEnabled || weather.rainWet().mActive);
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
            releaseShelter();
            releaseRain();
        }
        return;
    }
    const bool canopy = canopyWanted();
    if (!canopy && (mCanopyValid || mCanopy.isComplete()))
    {
        releaseCanopy();
    }
    LLViewerRegion* agent_region = gAgent.getRegion();
    if (!gIDShelterProgram.isComplete() || !agent_region)
    {
        return;
    }

    const F64 now = LLFrameTimer::getElapsedSeconds();
    const bool canopy_due = canopy && !mCanopyValid && !canopyFailedRecently(now);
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
    if (!redraw && !canopy_due && mLastCheck >= 0.0 && now >= mLastCheck && now - mLastCheck < interval)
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
    if (!redraw && !canopy_due && hash == mHash)
    {
        draws.clear();
        return;
    }
    if (!reason)
    {
        reason = hash == mHash ? "debris canopy wanted" : "geometry changed";
    }

    mCanopyValid = false;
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

    drawMap(mMap, gIDShelterProgram, draws, corner, size, corner.mV[VZ], LLColor4(NOTHING, NOTHING, NOTHING, NOTHING));
    if (canopy && allocateCanopy(now))
    {
        drawCanopyMaps(mCanopy, mFloor, draws, corner, size, corner.mV[VZ]);
        mCanopyValid = true;
    }
    LL_DEBUGS("IDWeather") << "Shelter map drawn (" << reason << "): " << res << "x" << res << ", " << draws.size() << " faces ("
                           << counts.mStaticFaces << " static, " << counts.mLinksetFaces << " in linksets, " << counts.mPlantFaces << " plants, " << counts.mTerrainFaces
                           << " terrain" << (counts.mCapped ? ", capped" : "") << "); left out: " << counts.mMoving
                           << " avatars, attachments or moving objects, " << counts.mInvisibleFaces << " invisible faces, "
                           << counts.mRigged << " rigged, " << counts.mNoGeometry << " without geometry, " << counts.mUnloaded
                           << " with textures still loading" << (mCanopyValid ? "; with the debris canopy" : "") << LL_ENDL;
    draws.clear();

    mValid = true;
    mRes = res;
    mTexel = texel;
    mOriginX = origin_x;
    mOriginY = origin_y;
    mCentre = centre;
    mHash = hash;
    ++mShelterDrawn;
    if (idWeatherFogOn())
    {
        bindFogUnit(FOG_SHELTER_UNIT, mMap.getTexture());
    }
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

void IDWeatherRender::bindFlashShelter(LLGLSLShader& shader)
{
    static LLStaticHashedString s_view_to_agent("id_flash_view_to_agent");
    static LLStaticHashedString s_valid("id_shelter_valid");

    if (shader.getUniformLocation(s_view_to_agent) < 0)
    {
        return;
    }
    ViewTerms terms;
    if (!viewTerms(terms, false))
    {
        shader.uniform1i(s_valid, 0);
        return;
    }
    bindShelter(shader);
    shader.uniformMatrix4fv(s_view_to_agent, 1, GL_FALSE, glm::value_ptr(terms.mViewToAgent));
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
    releaseShelter();
    releaseRain();
    releaseWet();
    releaseGround();
    releaseWetSurfaces();
    releaseAvatarSnow();
    releaseSnowTextures();
    releaseTrail();
    releaseLightning();
    releaseAurora();
    releaseFogGround();
    releaseDebris();
    releaseTumbleweeds();
    releaseDeepSnow();
}

bool IDWeatherRender::canopyWanted() const
{
    return gIDWeatherCanopyProgram.isComplete() && debrisWanted() &&
           IDWeather::instance().debrisLook().mKind == static_cast<U32>(IDDebrisKind::Leaves) + 1;
}

bool IDWeatherRender::canopyFailedRecently(F64 now) const
{
    return mCanopyFailedAt >= 0.0 && now >= mCanopyFailedAt && now - mCanopyFailedAt < FAILED_RETRY_SECONDS;
}

bool IDWeatherRender::allocateCanopy(F64 now)
{
    if (mCanopy.isComplete() && mFloor.isComplete())
    {
        return true;
    }
    if (canopyFailedRecently(now))
    {
        return false;
    }
    if (!mCanopy.allocate(CANOPY_RES, CANOPY_RES, GL_RG32F, false) || !mFloor.allocate(CANOPY_RES, CANOPY_RES, GL_R32F, false))
    {
        LL_WARNS_ONCE("IDWeather") << "Weather debris: its canopy maps could not be allocated, leaves don't fall from trees" << LL_ENDL;
        releaseCanopy();
        mCanopyFailedAt = now;
        return false;
    }
    mCanopyFailedAt = -1.0;
    return true;
}

void IDWeatherRender::releaseCanopy()
{
    mCanopy.release();
    mFloor.release();
    mCanopyValid = false;
}

void IDWeatherRender::releaseShelter()
{
    releaseCanopy();
    mCanopyFailedAt = -1.0;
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

bool IDWeatherRender::rainWanted() const
{
    return shelterWanted() && IDWeather::instance().rainLook().mFall > 0.f && gIDRainProgram.isComplete() &&
           gIDRainSplashProgram.isComplete();
}

bool IDWeatherRender::viewTerms(ViewTerms& terms, bool jittered)
{
    const FSFrameData::Camera* camera = FSFrameData::viewCamera();
    if (!camera)
    {
        return false;
    }
    F32 jitter_x = 0.f;
    F32 jitter_y = 0.f;
    FSFrameData::viewJitter(jitter_x, jitter_y);
    const glm::mat4 depth_proj = FSReverseZ::depthProjection(camera->mProj);
    terms.mInvProj = jittered ? glm::mat4(glm::inverse(FSFrameData::jittered(glm::dmat4(depth_proj), jitter_x, jitter_y)))
                              : glm::inverse(depth_proj);
    terms.mViewToAgent = glm::inverse(camera->mView);
    terms.mCamAgent.set(terms.mViewToAgent[3][0], terms.mViewToAgent[3][1], terms.mViewToAgent[3][2]);
    terms.mCamGlobal = gAgent.getPosGlobalFromAgent(terms.mCamAgent);
    terms.mAnchorGlobal.set(floor(terms.mCamGlobal.mdV[VX] / RAIN_LATTICE_XY) * RAIN_LATTICE_XY,
                            floor(terms.mCamGlobal.mdV[VY] / RAIN_LATTICE_XY) * RAIN_LATTICE_XY,
                            floor(terms.mCamGlobal.mdV[VZ] / RAIN_LATTICE_Z) * RAIN_LATTICE_Z);
    terms.mAnchorAgent = gAgent.getPosAgentFromGlobal(terms.mAnchorGlobal);
    return true;
}

void IDWeatherRender::bindRainCommon(LLGLSLShader& shader, LLPipeline& pipe, bool jittered)
{
    static LLStaticHashedString s_view("id_rain_view");
    static LLStaticHashedString s_inv_proj("id_rain_inv_proj");
    static LLStaticHashedString s_anchor("id_rain_anchor_agent");
    static LLStaticHashedString s_cam("id_rain_cam");
    static LLStaticHashedString s_screen("id_rain_screen");
    static LLStaticHashedString s_water("id_rain_water");
    static LLStaticHashedString s_underwater("id_rain_underwater");

    ViewTerms terms;
    if (!viewTerms(terms, jittered))
    {
        return;
    }
    const glm::mat4& view = FSFrameData::viewCamera()->mView;
    const glm::mat4& inv_proj = terms.mInvProj;
    const LLVector3& anchor_agent = terms.mAnchorAgent;
    const LLVector3d cam_lattice = terms.mCamGlobal - terms.mAnchorGlobal;

    const F32 clock = (F32)fmod(IDWeather::instance().rainClock(), RAIN_CLOCK_WRAP);

    const LLVector4& sun = pipe.mSunDir;
    const LLVector4& moon = pipe.mMoonDir;
    const glm::vec3 sun_eye(view * glm::vec4(sun.mV[VX], sun.mV[VY], sun.mV[VZ], 0.f));
    const glm::vec3 moon_eye(view * glm::vec4(moon.mV[VX], moon.mV[VY], moon.mV[VZ], 0.f));
    const LLRenderTarget& screen = pipe.mRT->screen;
    const F32 width = (F32)screen.getWidth();
    const F32 height = (F32)screen.getHeight();

    shader.uniformMatrix4fv(s_view, 1, GL_FALSE, glm::value_ptr(view));
    shader.uniformMatrix4fv(s_inv_proj, 1, GL_FALSE, glm::value_ptr(inv_proj));
    shader.uniform3f(s_anchor, anchor_agent.mV[VX], anchor_agent.mV[VY], anchor_agent.mV[VZ]);
    shader.uniform4f(s_cam, (F32)cam_lattice.mdV[VX], (F32)cam_lattice.mdV[VY], (F32)cam_lattice.mdV[VZ], clock);
    shader.uniform4f(s_screen, width, height, 1.f / width, 1.f / height);
    shader.uniform1f(s_water, LLEnvironment::instance().getWaterHeight());
    shader.uniform1i(s_underwater, LLViewerCamera::getInstance()->cameraUnderWater() ? 1 : 0);
    bindRainLook(shader);
    shader.uniform3fv(LLShaderMgr::DEFERRED_SUN_DIR, 1, glm::value_ptr(sun_eye));
    shader.uniform3fv(LLShaderMgr::DEFERRED_MOON_DIR, 1, glm::value_ptr(moon_eye));
    shader.uniform1i(LLShaderMgr::SUN_UP_FACTOR, LLEnvironment::instance().getIsSunUp() ? 1 : 0);
    shader.uniform4fv(LLShaderMgr::WATER_WATERPLANE, 1, LLDrawPoolAlpha::sWaterPlane.mV);
    FSFogInterior::uploadUniforms(shader);
    FSAerialPerspective::uploadUniforms(shader);
    shader.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &pipe.mRT->deferredScreen, true, LLTexUnit::TFO_POINT);
    bindShelter(shader);
}

void IDWeatherRender::unbindRainCommon(LLGLSLShader& shader)
{
    shader.unbindTexture(LLShaderMgr::ID_SHELTER_MAP);
    shader.unbindTexture(LLShaderMgr::DEFERRED_DEPTH);
}

void IDWeatherRender::renderRain(LLPipeline& pipe)
{
    static LLStaticHashedString s_view_proj("id_rain_view_proj");
    static LLStaticHashedString s_cam_right("id_rain_cam_right");
    static LLStaticHashedString s_cam_up("id_rain_cam_up");
    static LLStaticHashedString s_tint_rain("id_rain_tint_rain");
    static LLStaticHashedString s_tint_snow("id_rain_tint_snow");
    static LLStaticHashedString s_style("id_rain_style");
    static LLStaticHashedString s_soft("id_rain_soft");
    static LLStaticHashedString s_light_pos("id_rain_light_pos");
    static LLStaticHashedString s_light_col("id_rain_light_col");
    static LLStaticHashedString s_light_count("id_rain_light_count");
    static LLStaticHashedString s_mask("id_rain_mask");

    const FSFrameData::Camera* camera = FSFrameData::viewCamera();
    LLRenderTarget& screen = pipe.mRT->screen;
    LLRenderTarget& deferred = pipe.mRT->deferredScreen;
    if (!camera || !screen.isComplete() || !deferred.getDepth())
    {
        return;
    }

    const IDWeather& weather = IDWeather::instance();
    const IDRainLook& look = weather.rainLook();
    const F32 fall = llclamp(look.mFall, 0.f, 1.f);
    const U32 drops = (U32)(fall * (F32)RAIN_DROPS * look.mShare);
    const U32 places = (U32)(fall * (F32)(look.mSnowing ? SNOW_LANDED : RAIN_SPLASHES) * look.mShare);
    if (drops == 0 && places == 0)
    {
        return;
    }

    if (mRainVB.isNull())
    {
        mRainVB = quadVertices();
        if (mRainVB.isNull())
        {
            LL_WARNS_ONCE("IDWeather") << "Rain: its vertex buffer could not be allocated, no rain falls" << LL_ENDL;
            return;
        }
    }

    const U32 width = screen.getWidth();
    const U32 height = screen.getHeight();
    if (!mRainScene.isComplete() || mRainScene.getWidth() != width || mRainScene.getHeight() != height)
    {
        mRainScene.release();
        if (!mRainScene.allocate(width, height, GL_RGBA16F))
        {
            LL_WARNS_ONCE("IDWeather") << "Rain: the scene copy could not be allocated, no rain falls" << LL_ENDL;
            mRainScene.release();
            return;
        }
    }
    mRainScene.copyContents(screen, 0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    // FSR takes the scene jittered, and the drops with it
    const bool fsr = FSFSR::frameActive();
    F32 jitter_x = 0.f;
    F32 jitter_y = 0.f;
    if (fsr)
    {
        FSFrameData::viewJitter(jitter_x, jitter_y);
    }
    const glm::mat4& view = camera->mView;
    const glm::mat4 view_proj =
        glm::mat4(FSFrameData::jittered(glm::dmat4(FSReverseZ::rasterProjection(camera->mProj)), jitter_x, jitter_y)) * view;
    const LLVector3 cam_right(view[0][0], view[1][0], view[2][0]);
    const LLVector3 cam_up(view[0][1], view[1][1], view[2][1]);

    F32 light_pos[RAIN_MAX_LIGHTS * 4] = {};
    F32 light_col[RAIN_MAX_LIGHTS * 4] = {};
    const S32 light_count = gatherRainLights(pipe, light_pos, light_col);

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLEnable blend(GL_BLEND);

    screen.bindTarget();
    gGL.setColorMask(true, true);
    gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_ONE_MINUS_SOURCE_ALPHA, LLRender::BF_ZERO, LLRender::BF_ONE_MINUS_SOURCE_ALPHA);

    auto draw = [&](LLGLSLShader& shader, U32 vertices, U32 instances, F32 soft, bool mask)
    {
        if (instances == 0)
        {
            return;
        }
        shader.bind();
        bindRainCommon(shader, pipe, fsr);
        shader.uniform1i(s_mask, mask ? 1 : 0);
        shader.uniformMatrix4fv(s_view_proj, 1, GL_FALSE, glm::value_ptr(view_proj));
        shader.uniform3f(s_cam_right, cam_right.mV[VX], cam_right.mV[VY], cam_right.mV[VZ]);
        shader.uniform3f(s_cam_up, cam_up.mV[VX], cam_up.mV[VY], cam_up.mV[VZ]);
        shader.uniform4fv(s_tint_rain, 1, look.mRainTint.mV);
        shader.uniform4fv(s_tint_snow, 1, look.mSnowTint.mV);
        shader.uniform4f(s_style, look.mThickness, look.mFallSpeed, look.mFlutter, 0.f);
        shader.uniform1f(s_soft, soft);
        shader.uniform4fv(s_light_pos, RAIN_MAX_LIGHTS, light_pos);
        shader.uniform4fv(s_light_col, RAIN_MAX_LIGHTS, light_col);
        shader.uniform1i(s_light_count, light_count);
        shader.bindTexture(LLShaderMgr::ID_RAIN_SCENE_MAP, &mRainScene, false, LLTexUnit::TFO_BILINEAR);

        mRainVB->setBuffer();
        gGL.syncMatrices();
        glDrawArraysInstanced(GL_TRIANGLES, 0, vertices, instances);

        shader.unbindTexture(LLShaderMgr::ID_RAIN_SCENE_MAP);
        unbindRainCommon(shader);
        shader.unbind();
    };
    draw(gIDRainProgram, 6, drops, 0.25f, false);
    draw(gIDRainSplashProgram, 36, places, 0.03f, false);
    screen.flush();

    // FSR's history holds no drop where one falls this frame: marked, it shows this frame there
    if (LLRenderTarget* mask = fsr ? FSFSR::idMovingMask(width, height) : nullptr)
    {
        mask->bindTarget();
        gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_ONE);
        glBlendEquationSeparate(GL_MAX, GL_MAX);
        draw(gIDRainProgram, 6, drops, 0.25f, true);
        draw(gIDRainSplashProgram, 36, places, 0.03f, true);
        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        mask->flush();
    }

    gGL.setSceneBlendType(LLRender::BT_ALPHA);
}

bool IDWeatherRender::rainFarWanted() const
{
    return shelterWanted() && IDWeather::instance().rainLook().mFall > 0.f && gIDRainFarProgram.isComplete() &&
           !LLViewerCamera::getInstance()->cameraUnderWater();
}

void IDWeatherRender::renderRainFar(LLPipeline& pipe)
{
    LLGLSLShader& shader = gIDRainFarProgram;
    if (!FSFrameData::viewCamera() || !pipe.mRT->screen.isComplete() || !pipe.mRT->deferredScreen.getDepth() ||
        pipe.mScreenTriangleVB.isNull())
    {
        return;
    }

    LLGLSLShader* const outer = LLGLSLShader::sCurBoundShaderPtr;
    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLEnable blend(GL_BLEND);
    gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_SOURCE_ALPHA, LLRender::BF_ZERO, LLRender::BF_ONE);

    shader.bind();
    bindRainCommon(shader, pipe, true);
    pipe.mScreenTriangleVB->setBuffer();
    pipe.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
    unbindRainCommon(shader);
    shader.unbind();

    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    if (outer)
    {
        outer->bind();
    }
}

void IDWeatherRender::releaseRain()
{
    if (mRainScene.isComplete())
    {
        mRainScene.release();
    }
    mRainVB = nullptr;
}

bool IDWeatherRender::lightningWanted()
{
    sBolts.clear();
    const FSFrameData::Camera* camera = FSFrameData::viewCamera();
    if (gIDHeadless || !camera || !gIDLightningProgram.isComplete() || LLViewerCamera::getInstance()->cameraUnderWater())
    {
        return false;
    }
    const glm::mat4 view_to_agent = glm::inverse(camera->mView);
    const LLVector3 eye(view_to_agent[3][0], view_to_agent[3][1], view_to_agent[3][2]);
    IDWeather::instance().thunder().bolts(LLFrameTimer::getElapsedSeconds(), eye, LLEnvironment::instance().getWaterHeight(),
                                          LLViewerCamera::getInstance()->getFar(), sBolts);
    return !sBolts.empty();
}

void IDWeatherRender::renderLightning(LLPipeline& pipe)
{
    static LLStaticHashedString s_view_proj("id_lightning_view_proj");
    static LLStaticHashedString s_inv_proj("id_lightning_inv_proj");
    static LLStaticHashedString s_cam("id_lightning_cam");
    static LLStaticHashedString s_cam_right("id_lightning_cam_right");
    static LLStaticHashedString s_screen("id_lightning_screen");
    static LLStaticHashedString s_mask("id_lightning_mask");

    const FSFrameData::Camera* camera = FSFrameData::viewCamera();
    LLRenderTarget& screen = pipe.mRT->screen;
    LLRenderTarget& deferred = pipe.mRT->deferredScreen;
    if (sBolts.empty() || !camera || !screen.isComplete() || !deferred.getDepth())
    {
        return;
    }

    if (mLightningVB.isNull())
    {
        mLightningVB = quadVertices();
        if (mLightningVB.isNull())
        {
            LL_WARNS_ONCE("IDWeather") << "Lightning: its vertex buffer could not be allocated, no bolts show" << LL_ENDL;
            return;
        }
    }
    if (!mLightningTex)
    {
        glGenTextures(1, &mLightningTex);
        if (!mLightningTex)
        {
            LL_WARNS_ONCE("IDWeather") << "Lightning: its segment texture could not be allocated, no bolts show" << LL_ENDL;
            return;
        }
        gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mLightningTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, LIGHTNING_TEXELS, LIGHTNING_SEGMENTS, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    }

    const U32 count = std::min((U32)sBolts.size(), LIGHTNING_SEGMENTS);
    static std::vector<F32> texels;
    texels.resize(count * LIGHTNING_TEXELS * 4);
    F32* t = texels.data();
    for (U32 i = 0; i < count; ++i)
    {
        const IDBoltSegment& s = sBolts[i];
        const F32 row[LIGHTNING_TEXELS * 4] = {
            s.mA.mV[VX], s.mA.mV[VY], s.mA.mV[VZ], s.mWidth,
            s.mB.mV[VX], s.mB.mV[VY], s.mB.mV[VZ], 0.f,
            s.mCore.mV[VRED], s.mCore.mV[VGREEN], s.mCore.mV[VBLUE], s.mCoreAlpha,
            s.mHalo.mV[VRED], s.mHalo.mV[VGREEN], s.mHalo.mV[VBLUE], s.mHaloAlpha,
            s.mCoreGlow, s.mHaloGlow, 0.f, 0.f,
        };
        std::copy_n(row, LIGHTNING_TEXELS * 4, t);
        t += LIGHTNING_TEXELS * 4;
    }
    gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mLightningTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, LIGHTNING_TEXELS, (GLsizei)count, GL_RGBA, GL_FLOAT, texels.data());
    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);

    ViewTerms terms;
    const bool fsr = FSFSR::frameActive();
    if (!viewTerms(terms, fsr))
    {
        return;
    }
    F32 jitter_x = 0.f;
    F32 jitter_y = 0.f;
    if (fsr)
    {
        FSFrameData::viewJitter(jitter_x, jitter_y);
    }
    const glm::mat4& view = camera->mView;
    const glm::mat4 view_proj =
        glm::mat4(FSFrameData::jittered(glm::dmat4(FSReverseZ::rasterProjection(camera->mProj)), jitter_x, jitter_y)) * view;
    const LLVector3 cam_right(view[0][0], view[1][0], view[2][0]);
    const U32 width = screen.getWidth();
    const U32 height = screen.getHeight();

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLEnable blend(GL_BLEND);

    auto draw = [&](bool mask)
    {
        LLGLSLShader& shader = gIDLightningProgram;
        shader.bind();
        shader.uniform1i(s_mask, mask ? 1 : 0);
        shader.uniformMatrix4fv(s_view_proj, 1, GL_FALSE, glm::value_ptr(view_proj));
        shader.uniformMatrix4fv(s_inv_proj, 1, GL_FALSE, glm::value_ptr(terms.mInvProj));
        shader.uniform3f(s_cam, terms.mCamAgent.mV[VX], terms.mCamAgent.mV[VY], terms.mCamAgent.mV[VZ]);
        shader.uniform3f(s_cam_right, cam_right.mV[VX], cam_right.mV[VY], cam_right.mV[VZ]);
        shader.uniform4f(s_screen, (F32)width, (F32)height, 1.f / (F32)width, 1.f / (F32)height);
        shader.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &deferred, true, LLTexUnit::TFO_POINT);
        const S32 channel = shader.enableTexture(LLShaderMgr::ID_LIGHTNING_MAP, LLTexUnit::TT_TEXTURE);
        if (channel > -1)
        {
            gGL.getTexUnit(channel)->bindManual(LLTexUnit::TT_TEXTURE, mLightningTex);
        }

        mLightningVB->setBuffer();
        gGL.syncMatrices();
        glDrawArraysInstanced(GL_TRIANGLES, 0, 6, (GLsizei)(count * 2));

        shader.unbindTexture(LLShaderMgr::ID_LIGHTNING_MAP);
        shader.unbindTexture(LLShaderMgr::DEFERRED_DEPTH);
        shader.unbind();
    };

    screen.bindTarget();
    gGL.setColorMask(true, true);
    gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_ONE);
    draw(false);
    screen.flush();

    if (LLRenderTarget* mask = fsr ? FSFSR::idMovingMask(width, height) : nullptr)
    {
        mask->bindTarget();
        glBlendEquationSeparate(GL_MAX, GL_MAX);
        draw(true);
        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        mask->flush();
    }

    gGL.setSceneBlendType(LLRender::BT_ALPHA);
}

void IDWeatherRender::releaseLightning()
{
    mLightningVB = nullptr;
    if (mLightningTex)
    {
        LLImageGL::deleteTextures(1, &mLightningTex);
        mLightningTex = 0;
    }
}

bool IDWeatherRender::wetWanted() const
{
    return !gIDHeadless && IDWeather::instance().rainWet().mActive && gIDRainWetUpdateProgram.isComplete();
}

bool IDWeatherRender::groundWanted(F64 now) const
{
    const IDRainWet& wet = IDWeather::instance().rainWet();
    if (gIDHeadless || !wet.mActive)
    {
        return false;
    }
    if (IDWeather::instance().snowLying())
    {
        return true;
    }
    return wet.mRainedAt >= 0.0 && now >= wet.mRainedAt && now - wet.mRainedAt < GROUND_KEEP_SECONDS;
}

bool IDWeatherRender::wetActive()
{
    if (wetWanted() || groundWanted(LLFrameTimer::getElapsedSeconds()))
    {
        return true;
    }
    if (mWet[0].isComplete() || mWet[1].isComplete() || mWetDrawn)
    {
        releaseWet();
    }
    if (mGround.isComplete() || mGroundValid)
    {
        releaseGround();
    }
    if (mTrail.isComplete() || mPrintsTex || mTrailDrawn)
    {
        releaseTrail();
    }
    return false;
}

void IDWeatherRender::updateWet()
{
    static LLStaticHashedString s_rect("id_wet_rect");
    static LLStaticHashedString s_step("id_wet_step");
    static LLStaticHashedString s_cover("id_wet_cover");

    if (snowWanted())
    {
        prepareSnowTextures();
    }

    IDWeather& weather = IDWeather::instance();
    const IDWeatherSettings& effect = weather.inEffect();
    const IDRainLook& look = weather.rainLook();
    const F32 snowing = weather.rainWet().mSnowRate;
    const F32 snow_falling = look.mSnowing ? llclamp(look.mFall, 0.f, 1.f) : 0.f;
    const bool footprints = !gIDHeadless && effect.mEnabled && effect.mSnowFootprints && weather.groundSettles() &&
                            (snowing > 0.f || weather.snowLying());
    weather.trail().press(LLFrameTimer::getFrameDeltaTimeF32(), footprints, snow_falling);
    updateTrail();

    const F64 now = LLFrameTimer::getElapsedSeconds();
    updateGround(now);
    if (!wetWanted())
    {
        if (mWet[0].isComplete() || mWet[1].isComplete() || mWetDrawn)
        {
            releaseWet();
        }
        return;
    }
    if (gPipeline.mScreenTriangleVB.isNull())
    {
        return;
    }

    const IDRainWet& wet = IDWeather::instance().rainWet();
    const U32 size = (U32)(wet.mExtent * WET_TEXELS_PER_M);
    if (!mWet[0].isComplete() || !mWet[1].isComplete() || mWet[0].getWidth() != size)
    {
        if (mWetFailedAt >= 0.0 && now - mWetFailedAt < FAILED_RETRY_SECONDS && now >= mWetFailedAt)
        {
            return;
        }
        releaseWet();
        if (!mWet[0].allocate(size, size, GL_RGBA32F) || !mWet[1].allocate(size, size, GL_RGBA32F))
        {
            LL_WARNS("IDWeather") << "Wet memory: two " << size << "x" << size << " targets could not be allocated" << LL_ENDL;
            releaseWet();
            mWetFailedAt = now;
            return;
        }
    }

    const bool fresh = !mWetDrawn || wet.mStart != mWetStart;
    const LLVector3 origin = gAgent.getPosAgentFromGlobal(wet.mOrigin);
    const LLVector3 prev = fresh ? origin : gAgent.getPosAgentFromGlobal(mWetOrigin);
    LLRenderTarget& from = mWet[mWetLatest];
    LLRenderTarget& to = mWet[1 - mWetLatest];
    LLGLSLShader& shader = gIDRainWetUpdateProgram;

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDisable scissor(GL_SCISSOR_TEST);
    LLGLDisable blend(GL_BLEND);
    gGL.setColorMask(true, true);

    to.bindTarget();
    shader.bind();
    bindShelter(shader);
    bindRainLook(shader);
    shader.bindTexture(LLShaderMgr::ID_WET_MAP, &from, false, LLTexUnit::TFO_POINT);
    shader.uniform4f(s_rect, origin.mV[VX], origin.mV[VY], wet.mExtent, wet.mLevel);
    shader.uniform4f(s_step, prev.mV[VX], prev.mV[VY], fresh ? -1.f : wet.mDt, wet.mSoak);
    shader.uniform4f(s_cover, wet.mSnowRate, wet.mSnow, wet.mFlags, 0.f);

    gPipeline.mScreenTriangleVB->setBuffer();
    gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);

    shader.unbindTexture(LLShaderMgr::ID_WET_MAP);
    shader.unbindTexture(LLShaderMgr::ID_SHELTER_MAP);
    shader.unbind();
    to.flush();

    mWetLatest = 1 - mWetLatest;
    mWetDrawn = true;
    mWetOrigin = wet.mOrigin;
    mWetExtent = wet.mExtent;
    mWetStart = wet.mStart;
}

void IDWeatherRender::updateGround(F64 now)
{
    if (!groundWanted(now))
    {
        if (mGround.isComplete() || mGroundValid)
        {
            releaseGround();
        }
        return;
    }

    const LLVector3d eye = gAgent.getPosGlobalFromAgent(LLViewerCamera::getInstance()->getOrigin());
    const LLVector3d origin(floor(eye.mdV[VX] / GROUND_SNAP_M) * GROUND_SNAP_M - GROUND_EXTENT_M * 0.5,
                            floor(eye.mdV[VY] / GROUND_SNAP_M) * GROUND_SNAP_M - GROUND_EXTENT_M * 0.5, 0.0);
    const U32 generation = LLSurface::sPatchVisibilityGeneration;
    const bool moved = !mGroundValid || origin != mGroundOrigin;
    const bool terraformed = generation != mGroundGeneration && (now - mGroundBuiltAt >= GROUND_REFRESH_SECONDS || now < mGroundBuiltAt);
    if (!moved && !terraformed)
    {
        return;
    }

    if (!mGround.isComplete())
    {
        if (mGroundFailedAt >= 0.0 && now - mGroundFailedAt < FAILED_RETRY_SECONDS && now >= mGroundFailedAt)
        {
            return;
        }
        if (!mGround.allocate(GROUND_RES, GROUND_RES, GL_R32F))
        {
            LL_WARNS("IDWeather") << "Ground heights: a " << GROUND_RES << "x" << GROUND_RES << " map could not be allocated" << LL_ENDL;
            releaseGround();
            mGroundFailedAt = now;
            return;
        }
        mGroundFailedAt = -1.0;
    }

    // Each cell centre from the region it falls in
    static std::vector<F32> heights;
    heights.assign(GROUND_RES * GROUND_RES, NO_GROUND);
    for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
    {
        if (!region || !region->getLand().hasZData())
        {
            continue;
        }
        const LLSurface& land = region->getLand();
        const LLVector3d& corner = region->getOriginGlobal();
        const F64 width = region->getWidth();
        const S32 i0 = llmax(0, (S32)ceil((corner.mdV[VX] - origin.mdV[VX]) / GROUND_CELL_M - 0.5));
        const S32 j0 = llmax(0, (S32)ceil((corner.mdV[VY] - origin.mdV[VY]) / GROUND_CELL_M - 0.5));
        const S32 i1 = llmin(GROUND_RES, (S32)ceil((corner.mdV[VX] + width - origin.mdV[VX]) / GROUND_CELL_M - 0.5));
        const S32 j1 = llmin(GROUND_RES, (S32)ceil((corner.mdV[VY] + width - origin.mdV[VY]) / GROUND_CELL_M - 0.5));
        for (S32 j = j0; j < j1; ++j)
        {
            const F32 y = (F32)(origin.mdV[VY] + (j + 0.5) * GROUND_CELL_M - corner.mdV[VY]);
            for (S32 i = i0; i < i1; ++i)
            {
                const F32 x = (F32)(origin.mdV[VX] + (i + 0.5) * GROUND_CELL_M - corner.mdV[VX]);
                heights[j * GROUND_RES + i] = land.resolveHeightRegion(x, y);
            }
        }
    }

    LLTexUnit* unit = gGL.getTexUnit(0);
    unit->bindManual(LLTexUnit::TT_TEXTURE, mGround.getTexture());
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GROUND_RES, GROUND_RES, GL_RED, GL_FLOAT, heights.data());
    unit->unbind(LLTexUnit::TT_TEXTURE);

    mGroundValid = true;
    mGroundOrigin = origin;
    mGroundGeneration = generation;
    mGroundBuiltAt = now;
}

bool IDWeatherRender::bindWet(LLGLSLShader& shader)
{
    static LLStaticHashedString s_wet_rect("id_wet_rect");
    static LLStaticHashedString s_cover("id_wet_cover");
    static LLStaticHashedString s_ground_rect("id_ground_rect");

    const IDRainWet& wet = IDWeather::instance().rainWet();
    LLRenderTarget& memory = mWet[mWetLatest];
    const bool valid = mWetDrawn && memory.isComplete();
    if (valid)
    {
        const LLVector3 corner = gAgent.getPosAgentFromGlobal(mWetOrigin);
        shader.bindTexture(LLShaderMgr::ID_WET_MAP, &memory, false, LLTexUnit::TFO_POINT);
        shader.uniform4f(s_wet_rect, corner.mV[VX], corner.mV[VY], mWetExtent, wet.mLevel);
    }
    else
    {
        shader.uniform4f(s_wet_rect, 0.f, 0.f, 0.f, 0.f);
    }
    shader.uniform4f(s_cover, wet.mSnowRate, wet.mSnow, wet.mFlags, 0.f);

    if (mGroundValid && mGround.isComplete())
    {
        const LLVector3 corner = gAgent.getPosAgentFromGlobal(mGroundOrigin);
        shader.bindTexture(LLShaderMgr::ID_GROUND_MAP, &mGround, false, LLTexUnit::TFO_POINT);
        shader.uniform4f(s_ground_rect, corner.mV[VX], corner.mV[VY], (F32)GROUND_EXTENT_M, 0.f);
    }
    else
    {
        shader.uniform4f(s_ground_rect, 0.f, 0.f, 0.f, 0.f);
    }
    return valid;
}

bool IDWeatherRender::groundSurfacesWanted() const
{
    const IDWeather& weather = IDWeather::instance();
    const IDRainWet& wet = weather.rainWet();
    return wet.mActive && (wet.mLevel > 0.f || snowWanted() || weather.sandBlowing() > 0.f) && mWetDrawn && mWet[mWetLatest].isComplete();
}

bool IDWeatherRender::wetSurfacesWanted() const
{
    return !gIDHeadless && (groundSurfacesWanted() || IDWeather::instance().avatarSnow().rows() > 0) && gIDRainWetProgram.isComplete() &&
           glCopyImageSubData != nullptr;
}

void IDWeatherRender::bindAvatarSnow(LLGLSLShader& shader)
{
    static LLStaticHashedString s_count("id_avatar_snow");
    static LLStaticHashedString s_tint("id_avatar_snow_tint");

    const IDWeather& weather = IDWeather::instance();
    const IDWeatherAvatarSnow& snow = weather.avatarSnow();
    const U32 rows = std::min(snow.rows(), IDWeatherAvatarSnow::ROWS);
    if (rows == 0 || snow.texels().size() < (size_t)rows * IDWeatherAvatarSnow::TEXELS * 4)
    {
        shader.uniform4f(s_count, 0.f, 0.f, 0.f, 0.f);
        releaseAvatarSnow();
        return;
    }

    const S32 channel = shader.enableTexture(LLShaderMgr::ID_AVATAR_SNOW_MAP, LLTexUnit::TT_TEXTURE);
    if (channel < 0)
    {
        shader.uniform4f(s_count, 0.f, 0.f, 0.f, 0.f);
        return;
    }
    LLTexUnit* unit = gGL.getTexUnit(channel);
    const U32 frame = LLFrameTimer::getFrameCount();
    bool upload = mAvatarSnowFrame != frame;
    if (!mAvatarSnowTex)
    {
        glGenTextures(1, &mAvatarSnowTex);
        if (!mAvatarSnowTex)
        {
            LL_WARNS_ONCE("IDWeather") << "Avatar snow: its data texture could not be allocated, avatars stay bare" << LL_ENDL;
            shader.uniform4f(s_count, 0.f, 0.f, 0.f, 0.f);
            return;
        }
        unit->bindManual(LLTexUnit::TT_TEXTURE, mAvatarSnowTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, IDWeatherAvatarSnow::TEXELS, IDWeatherAvatarSnow::ROWS, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        upload = true;
    }
    unit->bindManual(LLTexUnit::TT_TEXTURE, mAvatarSnowTex);
    if (upload)
    {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, IDWeatherAvatarSnow::TEXELS, (GLsizei)rows, GL_RGBA, GL_FLOAT, snow.texels().data());
        mAvatarSnowFrame = frame;
    }
    shader.uniform4f(s_count, (F32)rows, 0.f, 0.f, 0.f);
    shader.uniform4fv(s_tint, 1, weather.rainLook().mSnowTint.mV);
}

void IDWeatherRender::unbindAvatarSnow(LLGLSLShader& shader)
{
    if (mAvatarSnowTex)
    {
        shader.unbindTexture(LLShaderMgr::ID_AVATAR_SNOW_MAP);
    }
}

void IDWeatherRender::releaseAvatarSnow()
{
    if (mAvatarSnowTex)
    {
        LLImageGL::deleteTextures(1, &mAvatarSnowTex);
        mAvatarSnowTex = 0;
    }
    mAvatarSnowFrame = 0;
}

void IDWeatherRender::renderWetSurfaces(LLPipeline& pipe)
{
    static LLStaticHashedString s_inv_proj("id_wet_inv_proj");
    static LLStaticHashedString s_view_to_agent("id_wet_view_to_agent");
    static LLStaticHashedString s_cam("id_wet_cam");
    static LLStaticHashedString s_anchor("id_wet_anchor");
    static LLStaticHashedString s_screen("id_wet_screen");
    static LLStaticHashedString s_look("id_wet_look");
    static LLStaticHashedString s_tint("id_wet_tint");
    static LLStaticHashedString s_snow_far("id_snow_far");
    static LLStaticHashedString s_snow_sun("id_snow_sun");
    static LLStaticHashedString s_snow_tint("id_rain_tint_snow");
    static LLStaticHashedString s_sand("id_sand_level");
    static LLStaticHashedString s_cover("id_wet_cover");
    static LLCachedControl<bool> debug(gSavedSettings, "IDWeatherWetDebug", false);

    ViewTerms terms;
    LLRenderTarget& gbuffer = pipe.mRT->deferredScreen;
    if (!viewTerms(terms, true) || !gbuffer.isComplete() || !gbuffer.getDepth() || gbuffer.getNumTextures() < 3 || pipe.mScreenTriangleVB.isNull() ||
        LLRenderTarget::getCurrentBoundTarget() != &gbuffer)
    {
        return;
    }

    const F64 now = LLFrameTimer::getElapsedSeconds();
    const U32 width = gbuffer.getWidth();
    const U32 height = gbuffer.getHeight();
    for (U32 i = 0; i < 3; ++i)
    {
        LLRenderTarget& copy = mWetGBuffer[i];
        const U32 format = gbuffer.getFSInternalFormat(i);
        if (!copy.isComplete() || copy.getWidth() != width || copy.getHeight() != height || copy.getFSInternalFormat(0) != format)
        {
            if (mWetGBufferFailedAt >= 0.0 && now - mWetGBufferFailedAt < FAILED_RETRY_SECONDS && now >= mWetGBufferFailedAt)
            {
                return;
            }
            copy.release();
            if (!copy.allocate(width, height, format))
            {
                LL_WARNS("IDWeather") << "Wet ground: the G-buffer copies could not be allocated, the ground stays dry" << LL_ENDL;
                releaseWetSurfaces();
                mWetGBufferFailedAt = now;
                return;
            }
            mWetGBufferFailedAt = -1.0;
        }
    }
    for (U32 i = 0; i < 3; ++i)
    {
        glCopyImageSubData(gbuffer.getTexture(i), GL_TEXTURE_2D, 0, 0, 0, 0, mWetGBuffer[i].getTexture(), GL_TEXTURE_2D, 0, 0, 0, 0,
                           (GLsizei)width, (GLsizei)height, 1);
    }

    const IDWeather& weather = IDWeather::instance();
    const IDWeatherSettings& settings = weather.inEffect();
    const IDRainLook& look = weather.rainLook();
    LLGLSLShader& shader = gIDRainWetProgram;
    LLGLSLShader* const outer = LLGLSLShader::sCurBoundShaderPtr;

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDisable scissor(GL_SCISSOR_TEST);
    LLGLDisable blend(GL_BLEND);
    gGL.setColorMask(true, true);
    static const GLenum attachments[4] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3 };
    glDrawBuffers(3, attachments);

    shader.bind();
    shader.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &mWetGBuffer[0], false, LLTexUnit::TFO_POINT);
    shader.bindTexture(LLShaderMgr::DEFERRED_SPECULAR, &mWetGBuffer[1], false, LLTexUnit::TFO_POINT);
    shader.bindTexture(LLShaderMgr::NORMAL_MAP, &mWetGBuffer[2], false, LLTexUnit::TFO_POINT);
    shader.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &gbuffer, true, LLTexUnit::TFO_POINT);
    bindShelter(shader);
    bindWet(shader);
    const bool deep = mDeepDrawnView && mDeepBase.isComplete();
    mDeepDrawnView = false;
    if (deep)
    {
        const IDRainWet& wet = weather.rainWet();
        bindDeepSnowBase(shader);
        shader.uniform4f(s_cover, wet.mSnowRate, wet.mSnow, wet.mFlags + 4.f, 0.f);
    }
    bindRainLook(shader);
    bindWetTime(shader);
    shader.uniformMatrix4fv(s_inv_proj, 1, GL_FALSE, glm::value_ptr(terms.mInvProj));
    shader.uniformMatrix4fv(s_view_to_agent, 1, GL_FALSE, glm::value_ptr(terms.mViewToAgent));
    shader.uniform4f(s_cam, terms.mCamAgent.mV[VX], terms.mCamAgent.mV[VY], terms.mCamAgent.mV[VZ], LLEnvironment::instance().getWaterHeight());
    shader.uniform2f(s_anchor, terms.mAnchorAgent.mV[VX], terms.mAnchorAgent.mV[VY]);
    shader.uniform4f(s_screen, (F32)width, (F32)height, 1.f / (F32)width, 1.f / (F32)height);
    shader.uniform4f(s_look, settings.mPuddles ? 1.f : 0.f, settings.mPuddleDistance, look.mThickness, debug ? 1.f : 0.f);
    shader.uniform4fv(s_tint, 1, look.mRainTint.mV);
    const bool ground = groundSurfacesWanted();
    const bool snow = ground && snowWanted();
    const bool snow_detail = snow && bindSnowTextures(shader);
    LLVector3 sun = LLEnvironment::instance().getLightDirection();
    sun.normalize();
    shader.uniform4f(s_snow_far, snow ? settings.mSnowDistance : 0.f, snow_detail ? 1.f : 0.f, 0.f, 0.f);
    shader.uniform3f(s_snow_sun, sun.mV[VX], sun.mV[VY], sun.mV[VZ]);
    static const LLColor4 SAND_LINEAR(0.62f, 0.49f, 0.32f, 1.f);
    shader.uniform4fv(s_snow_tint, 1, weather.lyingSand() ? SAND_LINEAR.mV : look.mSnowTint.mV);
    shader.uniform2f(s_sand, ground ? weather.sandBlowing() : 0.f, ground ? weather.weatherGust() : 0.f);
    bindTrail(shader, snow);
    bindAvatarSnow(shader);

    pipe.mScreenTriangleVB->setBuffer();
    pipe.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);

    unbindAvatarSnow(shader);
    if (deep)
    {
        shader.unbindTexture(LLShaderMgr::ID_SNOW_BASE_MAP);
    }
    shader.unbindTexture(LLShaderMgr::ID_SNOW_TRAIL_MAP);
    if (snow_detail)
    {
        unbindSnowTextures(shader);
    }
    shader.unbindTexture(LLShaderMgr::ID_GROUND_MAP);
    shader.unbindTexture(LLShaderMgr::ID_WET_MAP);
    shader.unbindTexture(LLShaderMgr::ID_SHELTER_MAP);
    shader.unbindTexture(LLShaderMgr::DEFERRED_DEPTH);
    shader.unbindTexture(LLShaderMgr::NORMAL_MAP);
    shader.unbindTexture(LLShaderMgr::DEFERRED_SPECULAR);
    shader.unbindTexture(LLShaderMgr::DEFERRED_DIFFUSE);
    shader.unbind();

    glDrawBuffers((GLsizei)gbuffer.getNumTextures(), attachments);
    if (outer)
    {
        outer->bind();
    }
}

bool IDWeatherRender::bindWaterRain(LLGLSLShader& shader)
{
    static LLStaticHashedString s_time("id_wet_time");
    static LLStaticHashedString s_anchor("id_wet_anchor");

    const IDWeather& weather = IDWeather::instance();
    const IDRainLook& look = weather.rainLook();
    ViewTerms terms;
    if (gIDHeadless || !weather.inEffect().mEnabled || look.mSnowing || look.mRain <= 0.f || !viewTerms(terms, false))
    {
        shader.uniform4f(s_time, 0.f, 0.f, 0.f, 0.f);
        return false;
    }
    bindWetTime(shader);
    bindRainLook(shader);
    shader.uniform2f(s_anchor, terms.mAnchorAgent.mV[VX], terms.mAnchorAgent.mV[VY]);
    return bindShelter(shader);
}

void IDWeatherRender::releaseWetSurfaces()
{
    for (LLRenderTarget& copy : mWetGBuffer)
    {
        if (copy.isComplete())
        {
            copy.release();
        }
    }
    releaseAvatarSnow();
}

void IDWeatherRender::releaseWet()
{
    mWet[0].release();
    mWet[1].release();
    mWetLatest = 0;
    mWetDrawn = false;
    mWetExtent = 0.f;
    mWetFailedAt = -1.0;
}

void IDWeatherRender::releaseGround()
{
    mGround.release();
    mGroundValid = false;
    mGroundGeneration = 0;
    mGroundBuiltAt = -1.0;
    mGroundFailedAt = -1.0;
}

struct IDSnowTextureJob
{
    static constexpr size_t COUNT = IDWeatherRender::SNOW_TEXTURES;
    std::string mPaths[COUNT];
    std::vector<U8> mPixels[COUNT];
    S32 mWidth[COUNT] = {};
    S32 mHeight[COUNT] = {};
    bool mOk[COUNT] = {};
    std::atomic<bool> mDone{ false };
};

namespace
{
    constexpr const char* SNOW_TEXTURE_FILES[IDSnowTextureJob::COUNT] = {
        "snow-normal-height.png", "snow-color-roughness.png", "snow-rough-normal-height.png"
    };
    // Flat normal, height 0.5; white colour (the shader divides the colour by 0.93) and full roughness
    constexpr U8 SNOW_STAND_IN[IDSnowTextureJob::COUNT][4] = {
        { 128, 128, 255, 128 }, { 237, 237, 237, 255 }, { 128, 128, 255, 128 }
    };

    void decodeSnowTexture(IDSnowTextureJob& job, size_t i)
    {
        LLPointer<LLImagePNG> png = new LLImagePNG();
        if (!png->load(job.mPaths[i]))
        {
            return;
        }
        LLPointer<LLImageRaw> raw = new LLImageRaw();
        if (!png->decode(raw, 0.f) || raw->getWidth() == 0 || raw->getHeight() == 0)
        {
            return;
        }
        const S8 components = raw->getComponents();
        if (components != 3 && components != 4)
        {
            return;
        }
        const size_t texels = (size_t)raw->getWidth() * raw->getHeight();
        const U8* src = raw->getData();
        std::vector<U8>& out = job.mPixels[i];
        out.resize(texels * 4);
        for (size_t t = 0; t < texels; ++t)
        {
            for (S8 c = 0; c < 4; ++c)
            {
                out[t * 4 + c] = c < components ? src[t * components + c] : 255;
            }
        }
        job.mWidth[i] = raw->getWidth();
        job.mHeight[i] = raw->getHeight();
        job.mOk[i] = true;
    }

    U32 uploadSnowTexture(const U8* pixels, S32 width, S32 height, bool mips)
    {
        U32 name = 0;
        glGenTextures(1, &name);
        if (!name)
        {
            return 0;
        }
        gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, name);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        if (mips)
        {
            glGenerateMipmap(GL_TEXTURE_2D);
        }
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        return name;
    }
}

bool IDWeatherRender::snowWanted() const
{
    const IDWeather& weather = IDWeather::instance();
    return shelterWanted() && weather.groundSettles() &&
           (weather.rainWet().mSnowRate > 0.f || weather.snowLying());
}

void IDWeatherRender::prepareSnowTextures()
{
    if (mSnowTexReady || gIDHeadless)
    {
        return;
    }

    if (!mSnowJob)
    {
        LL::WorkQueue::ptr_t queue = LL::WorkQueue::getInstance("General");
        auto job = std::make_shared<IDSnowTextureJob>();
        for (size_t i = 0; i < IDSnowTextureJob::COUNT; ++i)
        {
            job->mPaths[i] = gDirUtilp->getExpandedFilename(LL_PATH_APP_SETTINGS, "weather", "textures", SNOW_TEXTURE_FILES[i]);
        }
        if (queue && queue->post([job]()
            {
                for (size_t i = 0; i < IDSnowTextureJob::COUNT; ++i)
                {
                    decodeSnowTexture(*job, i);
                }
                job->mDone.store(true, std::memory_order_release);
            }))
        {
            mSnowJob = job;
        }
        else
        {
            LL_WARNS("IDWeather") << "No General work queue; snow draws without its detail textures" << LL_ENDL;
            for (size_t i = 0; i < IDSnowTextureJob::COUNT; ++i)
            {
                mSnowTex[i] = uploadSnowTexture(SNOW_STAND_IN[i], 1, 1, false);
            mSnowMipped[i] = false;
            }
            mSnowTexReady = true;
        }
        return;
    }

    if (!mSnowJob->mDone.load(std::memory_order_acquire))
    {
        return;
    }

    std::shared_ptr<IDSnowTextureJob> job = std::move(mSnowJob);
    for (size_t i = 0; i < IDSnowTextureJob::COUNT; ++i)
    {
        if (job->mOk[i])
        {
            mSnowTex[i] = uploadSnowTexture(job->mPixels[i].data(), job->mWidth[i], job->mHeight[i], true);
            mSnowMipped[i] = true;
        }
        else
        {
            LL_WARNS("IDWeather") << "Could not load " << job->mPaths[i] << "; snow draws without that detail" << LL_ENDL;
            mSnowTex[i] = uploadSnowTexture(SNOW_STAND_IN[i], 1, 1, false);
            mSnowMipped[i] = false;
        }
    }
    mSnowTexReady = true;
}

bool IDWeatherRender::bindSnowTextures(LLGLSLShader& shader)
{
    if (gIDHeadless || !mSnowTexReady)
    {
        return false;
    }
    const LLShaderMgr::eGLSLReservedUniforms slots[IDSnowTextureJob::COUNT] = {
        LLShaderMgr::ID_SNOW_DETAIL_MAP, LLShaderMgr::ID_SNOW_COLOR_MAP, LLShaderMgr::ID_SNOW_ROUGH_MAP
    };
    for (size_t i = 0; i < IDSnowTextureJob::COUNT; ++i)
    {
        const S32 channel = shader.enableTexture(slots[i], LLTexUnit::TT_TEXTURE);
        if (channel > -1)
        {
            gGL.getTexUnit(channel)->bindManual(LLTexUnit::TT_TEXTURE, mSnowTex[i], mSnowMipped[i]);
        }
    }
    return true;
}

void IDWeatherRender::unbindSnowTextures(LLGLSLShader& shader)
{
    shader.unbindTexture(LLShaderMgr::ID_SNOW_DETAIL_MAP);
    shader.unbindTexture(LLShaderMgr::ID_SNOW_COLOR_MAP);
    shader.unbindTexture(LLShaderMgr::ID_SNOW_ROUGH_MAP);
}

void IDWeatherRender::releaseSnowTextures()
{
    mSnowJob.reset();
    for (U32& name : mSnowTex)
    {
        if (name)
        {
            LLImageGL::deleteTextures(1, &name);
            name = 0;
        }
    }
    for (bool& mipped : mSnowMipped)
    {
        mipped = false;
    }
    mSnowTexReady = false;
}

void IDWeatherRender::updateTrail()
{
    static LLStaticHashedString s_trail("id_snow_trail");
    static LLStaticHashedString s_base("id_snow_trail_base");
    static LLStaticHashedString s_first("id_snow_print_first");
    static LLStaticHashedString s_cover("id_wet_cover");

    const IDWeather& weather = IDWeather::instance();
    const IDWeatherSettings& effect = weather.inEffect();
    if (!snowWanted() || !effect.mSnowFootprints || !gIDSnowPrintProgram.isComplete())
    {
        if (mTrail.isComplete() || mPrintsTex || mTrailDrawn)
        {
            releaseTrail();
        }
        return;
    }

    const F64 now = LLFrameTimer::getElapsedSeconds();
    if (!mTrail.isComplete() || !mPrintsTex || mTrailVB.isNull())
    {
        if (mTrailFailedAt >= 0.0 && now - mTrailFailedAt < FAILED_RETRY_SECONDS && now >= mTrailFailedAt)
        {
            return;
        }
        releaseTrail();
        if (mTrail.allocate(TRAIL_SIZE, TRAIL_SIZE, GL_RGBA16F))
        {
            glGenTextures(1, &mPrintsTex);
        }
        mTrailVB = quadVertices();
        if (!mTrail.isComplete() || !mPrintsTex || mTrailVB.isNull())
        {
            LL_WARNS("IDWeather") << "Footprints: the trail map could not be allocated, the snow takes no prints" << LL_ENDL;
            releaseTrail();
            mTrailFailedAt = now;
            return;
        }
        gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mPrintsTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, PRINTS_PER_ROW * 2, PRINT_ROWS, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        mTrailFailedAt = -1.0;
    }

    const IDWeatherTrail& trail = weather.trail();
    const U32 epoch = trail.epoch();
    const U32 total = trail.total();
    const U32 held = trail.held();
    if (total > 0 && (!mPrintsUploaded || epoch != mPrintsEpoch || total != mPrintsTotal))
    {
        gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mPrintsTex);
        auto upload = [&trail](U32 first_row, U32 rows)
        {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, (GLint)first_row, PRINTS_PER_ROW * 2, (GLsizei)rows, GL_RGBA, GL_FLOAT,
                            trail.print(first_row * PRINTS_PER_ROW).mV);
        };
        if (!mPrintsUploaded || epoch != mPrintsEpoch || total - mPrintsTotal > IDWeatherTrail::MAX_PRINTS - PRINTS_PER_ROW)
        {
            upload(0, PRINT_ROWS);
        }
        else
        {
            const U32 first_row = (mPrintsTotal % IDWeatherTrail::MAX_PRINTS) / PRINTS_PER_ROW;
            const U32 last_row = ((total - 1) % IDWeatherTrail::MAX_PRINTS) / PRINTS_PER_ROW;
            if (first_row <= last_row)
            {
                upload(first_row, last_row - first_row + 1);
            }
            else
            {
                upload(first_row, PRINT_ROWS - first_row);
                upload(0, last_row + 1);
            }
        }
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    }
    mPrintsUploaded = true;
    mPrintsEpoch = epoch;
    mPrintsTotal = total;

    const F32 extent = llclamp(effect.mSnowFootprintsReach, 16.f, 128.f);
    const F32 snap = extent / (F32)TRAIL_SIZE * TRAIL_SNAP_TEXELS;
    const LLVector3 at = trail.centre();
    const LLVector2 corner(floorf((at.mV[VX] - extent * 0.5f) / snap) * snap, floorf((at.mV[VY] - extent * 0.5f) / snap) * snap);
    const bool rebase = !mTrailDrawn || std::fabs(at.mV[VZ] - mTrailBase) > TRAIL_REBASE_M;
    if (mTrailDrawn && !rebase && epoch == mTrailEpoch && total == mTrailTotal && held == mTrailHeld && corner == mTrailCorner &&
        extent == mTrailExtent && (held == 0 || (now >= mTrailDrawnAt && now - mTrailDrawnAt < TRAIL_REDRAW_SECONDS)))
    {
        return;
    }
    if (rebase)
    {
        mTrailBase = at.mV[VZ];
    }

    const F32 fallen = trail.fallen();
    LLGLSLShader& shader = gIDSnowPrintProgram;

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDisable scissor(GL_SCISSOR_TEST);
    LLGLEnable blend(GL_BLEND);
    gGL.setColorMask(true, true);

    mTrail.bindTarget();
    const GLfloat nothing[4] = { 0.f, 0.f, TRAIL_NO_SOLE, 0.f };
    glClearBufferfv(GL_COLOR, 0, nothing);
    if (held > 0)
    {
        gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_ONE);
        glBlendEquationSeparate(GL_MAX, GL_MAX);

        shader.bind();
        bindShelter(shader);
        bindWet(shader);
        if (deepSnowWanted())
        {
            const IDRainWet& wet = weather.rainWet();
            shader.uniform4f(s_cover, wet.mSnowRate, wet.mSnow, wet.mFlags + 4.f, 0.f);
        }
        const S32 channel = shader.enableTexture(LLShaderMgr::ID_SNOW_PRINTS_MAP, LLTexUnit::TT_TEXTURE);
        if (channel > -1)
        {
            gGL.getTexUnit(channel)->bindManual(LLTexUnit::TT_TEXTURE, mPrintsTex);
        }
        shader.uniform4f(s_trail, corner.mV[VX], corner.mV[VY], extent, fallen);
        shader.uniform1f(s_base, mTrailBase);
        shader.uniform1i(s_first, (S32)((total - held) % IDWeatherTrail::MAX_PRINTS));

        mTrailVB->setBuffer();
        gGL.syncMatrices();
        glDrawArraysInstanced(GL_TRIANGLES, 0, 6, (GLsizei)held);

        shader.unbindTexture(LLShaderMgr::ID_SNOW_PRINTS_MAP);
        shader.unbindTexture(LLShaderMgr::ID_WET_MAP);
        shader.unbindTexture(LLShaderMgr::ID_GROUND_MAP);
        shader.unbindTexture(LLShaderMgr::ID_SHELTER_MAP);
        shader.unbind();
        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        gGL.setSceneBlendType(LLRender::BT_ALPHA);
    }
    mTrail.flush();

    mTrailDrawn = true;
    mTrailEpoch = epoch;
    mTrailTotal = total;
    mTrailHeld = held;
    mTrailCorner = corner;
    mTrailExtent = extent;
    mTrailFallen = fallen;
    mTrailDrawnAt = now;
}

void IDWeatherRender::bindTrail(LLGLSLShader& shader, bool snow)
{
    static LLStaticHashedString s_trail("id_snow_trail");
    static LLStaticHashedString s_kept("id_snow_trail_kept");
    static LLStaticHashedString s_base("id_snow_trail_base");

    if (!snow || !mTrailDrawn || !mTrail.isComplete())
    {
        shader.uniform4f(s_trail, 0.f, 0.f, 0.f, 0.f);
        return;
    }
    const S32 channel = shader.bindTexture(LLShaderMgr::ID_SNOW_TRAIL_MAP, &mTrail, false, LLTexUnit::TFO_BILINEAR);
    if (channel > -1)
    {
        gGL.getTexUnit(channel)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    }
    const F32 fallen = IDWeather::instance().trail().fallen();
    shader.uniform4f(s_trail, mTrailCorner.mV[VX], mTrailCorner.mV[VY], mTrailExtent, fallen);
    shader.uniform1f(s_kept, expf(-llmax(fallen - mTrailFallen, 0.f) / TRAIL_PRINT_AGE));
    shader.uniform1f(s_base, mTrailBase);
}

void IDWeatherRender::releaseTrail()
{
    mTrail.release();
    mTrailVB = nullptr;
    if (mPrintsTex)
    {
        LLImageGL::deleteTextures(1, &mPrintsTex);
        mPrintsTex = 0;
    }
    mPrintsUploaded = false;
    mPrintsEpoch = 0;
    mPrintsTotal = 0;
    mTrailDrawn = false;
    mTrailEpoch = 0;
    mTrailTotal = 0;
    mTrailHeld = 0;
    mTrailExtent = 0.f;
    mTrailFallen = 0.f;
    mTrailBase = 0.f;
    mTrailDrawnAt = -1.0;
}

bool IDWeatherRender::auroraWanted() const
{
    if (gIDHeadless || !gSky.mVOSkyp || !gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_SKY) ||
        !gIDAuroraFieldProgram.isComplete() || !gIDAuroraLightProgram.isComplete() || !gIDAuroraSkyProgram.isComplete())
    {
        return false;
    }
    const IDWeather& weather = IDWeather::instance();
    return weather.auroraLook().mV[VX] > 0.001f && weather.auroraNight() > 0.f;
}

bool IDWeatherRender::auroraActive()
{
    return auroraWanted() || mAuroraField.isComplete() || mAuroraLight.isComplete() || mAuroraSky.isComplete();
}

LLRenderTarget* IDWeatherRender::auroraMap()
{
    return mAuroraSky.isComplete() ? &mAuroraSky : nullptr;
}

void IDWeatherRender::updateAurora()
{
    static LLStaticHashedString s_look("id_aurora_look");
    static LLStaticHashedString s_geom("id_aurora_geom");
    static LLStaticHashedString s_step("id_aurora_step");
    static LLStaticHashedString s_size("id_aurora_size");

    if (!auroraWanted())
    {
        if (++mAuroraIdle >= AURORA_KEPT_FRAMES)
        {
            releaseAurora();
        }
        return;
    }
    mAuroraIdle = 0;
    if (gPipeline.mScreenTriangleVB.isNull())
    {
        return;
    }

    const IDWeatherQuality quality = IDWeather::instance().inEffect().mQuality;
    const U32 light_rows = quality == IDWeatherQuality::Low ? 192 : (quality == IDWeatherQuality::Medium ? 288 : 384);
    const U32 parts = quality == IDWeatherQuality::High ? 4 : 3;

    const bool field_missing = !mAuroraField.isComplete() || mAuroraField.getNumTextures() < 3 || !mAuroraSky.isComplete();
    const bool light_missing = !mAuroraLight.isComplete() || mAuroraLight.getHeight() != light_rows;
    if (field_missing || light_missing)
    {
        const F64 now = LLFrameTimer::getElapsedSeconds();
        if (mAuroraFailedAt >= 0.0 && now - mAuroraFailedAt < FAILED_RETRY_SECONDS && now >= mAuroraFailedAt)
        {
            return;
        }
        bool allocated = true;
        if (field_missing)
        {
            mAuroraField.release();
            mAuroraSky.release();
            allocated = mAuroraField.allocate(AURORA_FIELD_W, AURORA_FIELD_H, GL_RGBA16F) &&
                        mAuroraField.addColorAttachment(GL_RGBA16F) && mAuroraField.addColorAttachment(GL_RGBA16F) &&
                        mAuroraSky.allocate(AURORA_SKY_W, AURORA_SKY_H, GL_RGBA16F);
        }
        if (allocated && light_missing)
        {
            mAuroraLight.release();
            allocated = mAuroraLight.allocate(AURORA_SKY_W, light_rows, GL_RGBA16F);
        }
        if (!allocated)
        {
            LL_WARNS_ONCE("IDWeather") << "Northern lights: their sky map could not be allocated" << LL_ENDL;
            releaseAurora();
            mAuroraFailedAt = now;
            return;
        }
        mAuroraFailedAt = -1.0;

        gGL.flush();
        LLGLDisable scissor(GL_SCISSOR_TEST);
        gGL.setColorMask(true, true);
        const GLfloat zero[4] = { 0.f, 0.f, 0.f, 0.f };
        auto clear = [&](LLRenderTarget& target)
        {
            target.bindTarget();
            for (U32 i = 0; i < target.getNumTextures(); ++i)
            {
                glClearBufferfv(GL_COLOR, i, zero);
            }
            target.flush();
        };
        if (field_missing)
        {
            clear(mAuroraField);
            clear(mAuroraSky);
        }
        if (light_missing)
        {
            clear(mAuroraLight);
        }
        mAuroraDrawn = false;
    }

    const IDWeather& weather = IDWeather::instance();
    const LLVector4 look = weather.auroraLook();
    const F64 time = LLFrameTimer::getElapsedSeconds();
    const U32 frame = LLFrameTimer::getFrameCount();
    const F64 elapsed = time - mAuroraTime;
    const bool full = !mAuroraDrawn || mAuroraFrame + 1 != frame || look != mAuroraLook || elapsed < 0.0 ||
                      elapsed > AURORA_HALF_ROWS_WITHIN;
    const F32 parity = (F32)(frame & 1);
    mAuroraDrawn = true;
    mAuroraFrame = frame;
    mAuroraTime = time;
    mAuroraLook = look;

    const F32 elev = 0.09f + (1.4f - 0.09f) * llclamp(look.mV[VZ], 0.f, 1.f);
    const F32 dist = 1.f / tanf(elev);
    const F32 storm = llclamp((look.mV[VX] - 0.6f) / 0.4f, 0.f, 1.f);

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDisable scissor(GL_SCISSOR_TEST);
    LLGLDisable blend(GL_BLEND);
    gGL.setColorMask(true, true);

    auto draw = [&](LLGLSLShader& shader, LLRenderTarget& target, LLRenderTarget* input, const S32* samplers, U32 count)
    {
        target.bindTarget();
        shader.bind();
        shader.uniform4f(s_look, look.mV[VX], look.mV[VY], look.mV[VZ], look.mV[VW]);
        shader.uniform4f(s_geom, dist, 0.4f + 0.15f * dist, dist * dist * 6.f + 16.f, storm);
        shader.uniform4f(s_step, (F32)time, (F32)parts, parity, full ? 1.f : 0.f);
        shader.uniform2f(s_size, (F32)target.getWidth(), (F32)target.getHeight());
        for (U32 i = 0; i < count; ++i)
        {
            const S32 channel = shader.bindTexture(samplers[i], input, false, LLTexUnit::TFO_BILINEAR, i);
            if (channel > -1)
            {
                gGL.getTexUnit(channel)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
            }
        }

        gPipeline.mScreenTriangleVB->setBuffer();
        gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);

        for (U32 i = 0; i < count; ++i)
        {
            shader.unbindTexture(samplers[i]);
        }
        shader.unbind();
        target.flush();
    };

    const S32 field_samplers[] = { LLShaderMgr::ID_AURORA_ACROSS, LLShaderMgr::ID_AURORA_SLOPE, LLShaderMgr::ID_AURORA_SLOW };
    const S32 light_samplers[] = { LLShaderMgr::ID_AURORA_LIGHT };
    draw(gIDAuroraFieldProgram, mAuroraField, nullptr, nullptr, 0);
    draw(gIDAuroraLightProgram, mAuroraLight, &mAuroraField, field_samplers, 3);
    draw(gIDAuroraSkyProgram, mAuroraSky, &mAuroraLight, light_samplers, 1);
}

void IDWeatherRender::releaseAurora()
{
    mAuroraField.release();
    mAuroraLight.release();
    mAuroraSky.release();
    mAuroraDrawn = false;
    mAuroraIdle = 0;
}

bool IDWeatherRender::fogGroundActive()
{
    if (idWeatherFogOn())
    {
        return true;
    }
    if (mFogGroundTex || mFogGroundValid || mFogNoiseTex)
    {
        releaseFogGround();
    }
    return false;
}

void IDWeatherRender::updateFogGround()
{
    LLEnvironment& environment = LLEnvironment::instance();
    if (!environment.getCurrentEnvironmentInstance())
    {
        return;
    }
    const F64 now = LLFrameTimer::getElapsedSeconds();
    const F32 water = environment.getWaterHeight();
    const LLVector3d eye = gAgent.getPosGlobalFromAgent(LLViewerCamera::getInstance()->getOrigin());
    const LLVector3d origin(floor(eye.mdV[VX] / FOG_GROUND_SNAP_M) * FOG_GROUND_SNAP_M - FOG_GROUND_EXTENT_M * 0.5,
                            floor(eye.mdV[VY] / FOG_GROUND_SNAP_M) * FOG_GROUND_SNAP_M - FOG_GROUND_EXTENT_M * 0.5, 0.0);
    const bool moved = !mFogGroundValid || origin != mFogGroundOrigin;
    const U32 generation = LLSurface::sPatchVisibilityGeneration;
    const F64 age = now - mFogGroundBuiltAt;
    const bool stale = age >= FOG_GROUND_REFRESH_SECONDS || now < mFogGroundBuiltAt ||
                       (generation != mFogGroundGeneration && age >= FOG_GROUND_LAND_SECONDS);

    if ((moved || stale) && !mFogGroundTex)
    {
        glGenTextures(1, &mFogGroundTex);
        if (mFogGroundTex)
        {
            gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mFogGroundTex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RG32F, FOG_GROUND_RES, FOG_GROUND_RES, 0, GL_RG, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        }
        else
        {
            LL_WARNS_ONCE("IDWeather") << "Weather fog: its ground texture could not be allocated, the fog lies level" << LL_ENDL;
        }
    }

    if ((moved || stale) && mFogGroundTex)
    {
        // Each cell centre from the region it falls in; the water outside every region, and under the ground nowhere
        const S32 cells = FOG_GROUND_RES * FOG_GROUND_RES;
        std::vector<F32> raw(cells, water);
        for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
        {
            if (!region || !region->getLand().hasZData())
            {
                continue;
            }
            const LLSurface& land = region->getLand();
            const LLVector3d& corner = region->getOriginGlobal();
            const F64 width = region->getWidth();
            const S32 i0 = llmax(0, (S32)ceil((corner.mdV[VX] - origin.mdV[VX]) / FOG_GROUND_CELL_M - 0.5));
            const S32 j0 = llmax(0, (S32)ceil((corner.mdV[VY] - origin.mdV[VY]) / FOG_GROUND_CELL_M - 0.5));
            const S32 i1 = llmin(FOG_GROUND_RES, (S32)ceil((corner.mdV[VX] + width - origin.mdV[VX]) / FOG_GROUND_CELL_M - 0.5));
            const S32 j1 = llmin(FOG_GROUND_RES, (S32)ceil((corner.mdV[VY] + width - origin.mdV[VY]) / FOG_GROUND_CELL_M - 0.5));
            for (S32 j = j0; j < j1; ++j)
            {
                const F32 y = (F32)(origin.mdV[VY] + (j + 0.5) * FOG_GROUND_CELL_M - corner.mdV[VY]);
                for (S32 i = i0; i < i1; ++i)
                {
                    const F32 x = (F32)(origin.mdV[VX] + (i + 0.5) * FOG_GROUND_CELL_M - corner.mdV[VX]);
                    raw[j * FOG_GROUND_RES + i] = llmax(land.resolveHeightRegion(x, y), water);
                }
            }
        }

        mFogGroundSmooth = raw;
        std::vector<F32> across(cells);
        for (S32 round = 0; round < 2; ++round)
        {
            fogBoxPass(mFogGroundSmooth, across, true);
            fogBoxPass(across, mFogGroundSmooth, false);
        }

        std::vector<F32> texels(cells * 2);
        for (S32 i = 0; i < cells; ++i)
        {
            texels[2 * i] = raw[i];
            texels[2 * i + 1] = mFogGroundSmooth[i];
        }
        gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mFogGroundTex);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, FOG_GROUND_RES, FOG_GROUND_RES, GL_RG, GL_FLOAT, texels.data());
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);

        mFogGroundValid = true;
        mFogGroundOrigin = origin;
        mFogGroundBuiltAt = now;
        mFogGroundGeneration = generation;
    }

    bindFogUnit(FOG_GROUND_UNIT, mFogGroundValid ? mFogGroundTex : 0);
    bindFogUnit(FOG_SHELTER_UNIT, mValid && mMap.isComplete() ? mMap.getTexture() : 0);
}

void IDWeatherRender::updateFogNoise()
{
    if (!mFogNoiseTex && !mFogNoiseFailed && idWeatherFogWantsVolume())
    {
        mFogNoiseFailed = true;
        const std::string body = FSShaderUtil::readShaderFile("deferred", "idWeatherFogNoiseC.glsl", "Weather fog");
        if (body.empty() || !glDispatchCompute || !glBindImageTexture || !glTexStorage3D)
        {
            return;
        }
        FSGLStream::DirectScope direct;
        const GLuint program = FSShaderUtil::buildComputeProgram("#version 430 core\n" + body, "Weather fog", "the noise",
                                                                 "the fog has no wisps");
        if (!program)
        {
            return;
        }

        GLuint textures[2] = { 0, 0 };
        glGenTextures(2, textures);
        const GLuint noise = textures[0];
        const GLuint range = textures[1];
        const GLuint lowest_highest[2] = { 0xffffffffu, 0u };
        glActiveTexture(GL_TEXTURE0 + FOG_NOISE_UNIT);
        glBindTexture(GL_TEXTURE_3D, noise);
        glTexStorage3D(GL_TEXTURE_3D, FOG_NOISE_LEVELS, GL_R8, FOG_NOISE_SIZE, FOG_NOISE_SIZE, FOG_NOISE_SIZE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glBindTexture(GL_TEXTURE_2D, range);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, 2, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, lowest_highest);
        glBindTexture(GL_TEXTURE_2D, 0);

        const GLuint groups = FOG_NOISE_SIZE / FOG_NOISE_GROUP;
        const GLint pass = glGetUniformLocation(program, "id_fog_noise_pass");
        glUseProgram(program);
        glBindImageTexture(0, range, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
        glBindImageTexture(1, noise, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R8);
        glUniform1i(pass, 0);
        glDispatchCompute(groups, groups, groups);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
        glUniform1i(pass, 1);
        glDispatchCompute(groups, groups, groups);
        glMemoryBarrier(GL_ALL_BARRIER_BITS);
        glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
        glBindImageTexture(1, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R8);
        glUseProgram(LLGLSLShader::sCurBoundShader);
        glDeleteProgram(program);
        glGenerateMipmap(GL_TEXTURE_3D);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
        LLImageGL::deleteTextures(1, &range);

        mFogNoiseTex = noise;
        mFogNoiseFailed = false;
    }
    bindFogUnit(FOG_NOISE_UNIT, mFogNoiseTex, GL_TEXTURE_3D);
}

F32 IDWeatherRender::fogGroundAt(const LLVector3& agent, F32 water) const
{
    const S32 n = FOG_GROUND_RES;
    if (!mFogGroundValid || (S32)mFogGroundSmooth.size() != n * n)
    {
        return water;
    }
    const LLVector3d global = gAgent.getPosGlobalFromAgent(agent);
    const F64 u = (global.mdV[VX] - mFogGroundOrigin.mdV[VX]) / FOG_GROUND_EXTENT_M;
    const F64 v = (global.mdV[VY] - mFogGroundOrigin.mdV[VY]) / FOG_GROUND_EXTENT_M;
    if (!(u >= 0.0 && u <= 1.0 && v >= 0.0 && v <= 1.0))
    {
        return water;
    }
    const F32 px = llclamp((F32)(u * n) - 0.5f, 0.f, (F32)(n - 1));
    const F32 py = llclamp((F32)(v * n) - 0.5f, 0.f, (F32)(n - 1));
    const S32 x0 = (S32)floorf(px);
    const S32 y0 = (S32)floorf(py);
    const S32 x1 = llmin(x0 + 1, n - 1);
    const S32 y1 = llmin(y0 + 1, n - 1);
    const F32 fx = px - (F32)x0;
    const F32 fy = py - (F32)y0;
    const std::vector<F32>& h = mFogGroundSmooth;
    const F32 top = lerp(h[y0 * n + x0], h[y0 * n + x1], fx);
    const F32 bottom = lerp(h[y1 * n + x0], h[y1 * n + x1], fx);
    return lerp(top, bottom, fy);
}

void IDWeatherRender::fogRects(LLVector4& ground, LLVector4& shelter) const
{
    ground.set(0.f, 0.f, 0.f, 0.f);
    shelter.set(0.f, 0.f, 0.f, 0.f);
    if (mFogGroundValid && mFogGroundTex)
    {
        const LLVector3 corner = gAgent.getPosAgentFromGlobal(mFogGroundOrigin);
        ground.set(corner.mV[VX], corner.mV[VY], (F32)FOG_GROUND_EXTENT_M, 0.f);
    }
    if (mValid && mMap.isComplete())
    {
        const LLVector3 corner = gAgent.getPosAgentFromGlobal(LLVector3d((F64)mOriginX * mTexel, (F64)mOriginY * mTexel, 0.0));
        shelter.set(corner.mV[VX], corner.mV[VY], (F32)((F64)mRes * mTexel), 0.f);
    }
}

bool IDWeatherRender::fogFlowWanted() const
{
    return !gIDHeadless && !mFogFlowFailed && idWeatherFogWantsVolume() && mValid && mMap.isComplete() &&
           gIDWeatherFogWallsProgram.isComplete() && glDispatchCompute;
}

bool IDWeatherRender::fogFlowActive()
{
    if (fogFlowWanted())
    {
        return true;
    }
    if (mFogFlowProgram || mFogFlowTex[0] || mFogFlowPlaced)
    {
        releaseFogFlow();
    }
    return false;
}

bool IDWeatherRender::allocateFogFlow()
{
    mFogFlowFailed = true;
    const std::string body = FSShaderUtil::readShaderFile("deferred", "idWeatherFogFlowC.glsl", "Weather fog");
    if (body.empty())
    {
        return false;
    }
    FSGLStream::DirectScope direct;
    mFogFlowProgram = FSShaderUtil::buildComputeProgram("#version 430 core\n" + body, "Weather fog", "the flow",
                                                        "the fog ignores walls");
    if (!mFogFlowProgram)
    {
        return false;
    }
    static_assert(sizeof(mFogFlowUniforms) / sizeof(mFogFlowUniforms[0]) == FLOW_UNIFORMS, "one location per flow uniform");
    for (S32 i = 0; i < FLOW_UNIFORMS; ++i)
    {
        mFogFlowUniforms[i] = glGetUniformLocation(mFogFlowProgram, FOG_FLOW_UNIFORM_NAMES[i]);
    }

    glGetError();
    glGenTextures(2, mFogFlowTex);
    glGenTextures(1, &mFogSolidTex);
    glActiveTexture(GL_TEXTURE0 + FOG_FLOW_UNIT);
    for (U32 i = 0; i < 3; ++i)
    {
        const GLuint name = i < 2 ? mFogFlowTex[i] : mFogSolidTex;
        if (!name)
        {
            continue;
        }
        const GLint filter = i < 2 ? GL_LINEAR : GL_NEAREST;
        glBindTexture(GL_TEXTURE_3D, name);
        glTexStorage3D(GL_TEXTURE_3D, 1, i < 2 ? GL_R16F : GL_R32UI, FOG_FLOW_DIMS[0], FOG_FLOW_DIMS[1], FOG_FLOW_DIMS[2]);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, filter);
    }
    if (mFogSolidTex)
    {
        const std::vector<U32> zeros((size_t)FOG_FLOW_DIMS[0] * FOG_FLOW_DIMS[1] * FOG_FLOW_DIMS[2], 0u);
        glBindTexture(GL_TEXTURE_3D, mFogSolidTex);
        glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, FOG_FLOW_DIMS[0], FOG_FLOW_DIMS[1], FOG_FLOW_DIMS[2], GL_RED_INTEGER,
                        GL_UNSIGNED_INT, zeros.data());
    }
    glBindTexture(GL_TEXTURE_3D, 0);
    glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
    const bool allocated = glGetError() == GL_NO_ERROR && mFogFlowTex[0] && mFogFlowTex[1] && mFogSolidTex &&
                           mFogWallsTarget.allocate(FOG_FLOW_DIMS[0] * FOG_WALLS_TEXELS, FOG_FLOW_DIMS[1] * FOG_WALLS_TEXELS,
                                                    GL_R8, false);
    if (!allocated)
    {
        LL_WARNS_ONCE("IDWeather") << "Weather fog: its flow grid could not be allocated, the fog ignores walls" << LL_ENDL;
        releaseFogFlow();
        return false;
    }
    mFogFlowFailed = false;
    return true;
}

void IDWeatherRender::drawFogWalls(const LLVector3& corner)
{
    FS_RECORD_BLOCK_TIME(FTM_ID_WEATHER_FOG_WALLS);
    static LLStaticHashedString s_grid("id_fog_walls_grid");
    static LLStaticHashedString s_dims("id_fog_walls_dims");
    static LLStaticHashedString s_view("id_fog_walls_view");
    static LLStaticHashedString s_stamp("id_fog_walls_stamp");

    const F32 cell = (F32)FOG_FLOW_CELL_M;
    const LLVector3 extent(FOG_FLOW_DIMS[0] * cell, FOG_FLOW_DIMS[1] * cell, FOG_FLOW_DIMS[2] * cell);
    static std::vector<Draw> draws;
    GatherCounts counts;
    gather(draws, corner, corner + extent, counts);
    if (counts.mCapped)
    {
        LL_WARNS_ONCE("IDWeather") << "Weather fog walls: more than " << MAX_FACES << " faces around the camera, the rest left out" << LL_ENDL;
    }

    mFogWallsStamp = (mFogWallsStamp + 1) & 0x7fffffffu;
    if (!mFogWallsStamp)
    {
        mFogWallsStamp = 1;
    }

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDisable scissor(GL_SCISSOR_TEST);
    LLGLDisable blend(GL_BLEND);
    gGL.setColorMask(true, true);

    mFogWallsTarget.bindTarget();
    LLGLSLShader& shader = gIDWeatherFogWallsProgram;
    shader.bind();
    shader.uniform4f(s_grid, corner.mV[VX], corner.mV[VY], corner.mV[VZ], cell);
    shader.uniform3f(s_dims, (F32)FOG_FLOW_DIMS[0], (F32)FOG_FLOW_DIMS[1], (F32)FOG_FLOW_DIMS[2]);
    shader.uniform1i(s_stamp, (GLint)mFogWallsStamp);
    glBindImageTexture(FOG_FLOW_IMAGE_SOLID, mFogSolidTex, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    const S32 across[3] = { FOG_FLOW_DIMS[0], FOG_FLOW_DIMS[1], FOG_FLOW_DIMS[0] };
    const S32 up[3] = { FOG_FLOW_DIMS[1], FOG_FLOW_DIMS[2], FOG_FLOW_DIMS[2] };
    for (S32 view = 0; view < 3; ++view)
    {
        glViewport(0, 0, across[view] * FOG_WALLS_TEXELS, up[view] * FOG_WALLS_TEXELS);
        shader.uniform1i(s_view, view);
        drawFaces(shader, draws);
    }
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    glBindImageTexture(FOG_FLOW_IMAGE_SOLID, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32UI);
    shader.unbindTexture(LLShaderMgr::DIFFUSE_MAP);
    shader.unbind();
    mFogWallsTarget.flush();

    LL_DEBUGS("IDWeather") << "Weather fog walls drawn: " << draws.size() << " faces, stamp " << mFogWallsStamp << LL_ENDL;
    draws.clear();
}

void IDWeatherRender::updateFogFlow()
{
    LLViewerRegion* region = gAgent.getRegion();
    if (!region || (!mFogFlowProgram && !allocateFogFlow()))
    {
        return;
    }
    if (region->getHandle() != mFogFlowRegion)
    {
        mFogFlowRegion = region->getHandle();
        mFogFlowPlaced = false;
    }

    const LLVector3d eye = gAgent.getPosGlobalFromAgent(LLViewerCamera::getInstance()->getOrigin());
    const LLVector3d origin(floor(eye.mdV[VX] / FOG_FLOW_SNAP_M) * FOG_FLOW_SNAP_M - FOG_FLOW_DIMS[0] * FOG_FLOW_CELL_M * 0.5,
                            floor(eye.mdV[VY] / FOG_FLOW_SNAP_M) * FOG_FLOW_SNAP_M - FOG_FLOW_DIMS[1] * FOG_FLOW_CELL_M * 0.5,
                            floor(eye.mdV[VZ] / FOG_FLOW_SNAP_M) * FOG_FLOW_SNAP_M - FOG_FLOW_BELOW_M);
    if (!mFogFlowPlaced)
    {
        mFogFlowPlaced = true;
        mFogFlowFresh = true;
        mFogFlowStepped = false;
        mFogWallsDue = true;
        mFogFlowShift[0] = mFogFlowShift[1] = mFogFlowShift[2] = 0;
    }
    else if (origin != mFogFlowOrigin)
    {
        bool jumped = false;
        for (S32 k = 0; k < 3; ++k)
        {
            mFogFlowShift[k] += (S32)std::lround((origin.mdV[k] - mFogFlowOrigin.mdV[k]) / FOG_FLOW_CELL_M);
            jumped = jumped || std::abs(mFogFlowShift[k]) >= FOG_FLOW_DIMS[k];
        }
        if (jumped)
        {
            mFogFlowShift[0] = mFogFlowShift[1] = mFogFlowShift[2] = 0;
            mFogFlowFresh = true;
        }
        mFogWallsDue = true;
    }
    mFogFlowOrigin = origin;
    if (mHash != mFogWallsHash)
    {
        mFogWallsDue = true;
    }

    const LLVector3 corner = gAgent.getPosAgentFromGlobal(origin);
    if (mFogWallsDue)
    {
        drawFogWalls(corner);
        mFogWallsHash = mHash;
        mFogWallsDue = false;
    }

    LLVector4 ground;
    LLVector4 shelter;
    fogRects(ground, shelter);
    const S32* uniforms = mFogFlowUniforms;
    glUseProgram(mFogFlowProgram);
    glUniform4f(uniforms[FLOW_GRID], corner.mV[VX], corner.mV[VY], corner.mV[VZ], (F32)FOG_FLOW_CELL_M);
    glUniform4i(uniforms[FLOW_DIMS], FOG_FLOW_DIMS[0], FOG_FLOW_DIMS[1], FOG_FLOW_DIMS[2], (GLint)mFogWallsStamp);
    glUniform4f(uniforms[FLOW_GROUND_RECT], ground.mV[VX], ground.mV[VY], ground.mV[VZ], 0.f);
    glUniform4f(uniforms[FLOW_SHELTER_RECT], shelter.mV[VX], shelter.mV[VY], shelter.mV[VZ], 0.f);
    glBindImageTexture(FOG_FLOW_IMAGE_SOLID, mFogSolidTex, 0, GL_TRUE, 0, GL_READ_ONLY, GL_R32UI);
    for (U32 step = 0; step < FOG_FLOW_STEPS; ++step)
    {
        if (step == 0)
        {
            glUniform4i(uniforms[FLOW_SHIFT], mFogFlowShift[0], mFogFlowShift[1], mFogFlowShift[2], mFogFlowFresh ? 1 : 0);
        }
        else if (step == 1)
        {
            glUniform4i(uniforms[FLOW_SHIFT], 0, 0, 0, 0);
        }
        glBindImageTexture(FOG_FLOW_IMAGE_PREV, mFogFlowTex[step % 2], 0, GL_TRUE, 0, GL_READ_ONLY, GL_R16F);
        glBindImageTexture(FOG_FLOW_IMAGE_OUT, mFogFlowTex[(step + 1) % 2], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R16F);
        glDispatchCompute(FOG_FLOW_DIMS[0] / FOG_FLOW_GROUP, FOG_FLOW_DIMS[1] / FOG_FLOW_GROUP, FOG_FLOW_DIMS[2] / FOG_FLOW_GROUP);
        glMemoryBarrier(step + 1 < FOG_FLOW_STEPS ? GL_SHADER_IMAGE_ACCESS_BARRIER_BIT
                                                  : GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
    glBindImageTexture(FOG_FLOW_IMAGE_SOLID, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_R32UI);
    glBindImageTexture(FOG_FLOW_IMAGE_PREV, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_R16F);
    glBindImageTexture(FOG_FLOW_IMAGE_OUT, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R16F);
    glUseProgram(LLGLSLShader::sCurBoundShader);

    mFogFlowShift[0] = mFogFlowShift[1] = mFogFlowShift[2] = 0;
    mFogFlowFresh = false;
    mFogFlowStepped = true;
    bindFogUnit(FOG_FLOW_UNIT, mFogFlowTex[0], GL_TEXTURE_3D);
}

bool IDWeatherRender::fogFlowValid() const
{
    return mFogFlowStepped && mFogFlowTex[0] && mValid && mMap.isComplete();
}

void IDWeatherRender::fogFlowRect(LLVector4& origin_cell, LLVector4& dims) const
{
    origin_cell.set(0.f, 0.f, 0.f, 0.f);
    dims.set(0.f, 0.f, 0.f, 0.f);
    if (fogFlowValid())
    {
        const LLVector3 corner = gAgent.getPosAgentFromGlobal(mFogFlowOrigin);
        origin_cell.set(corner.mV[VX], corner.mV[VY], corner.mV[VZ], (F32)FOG_FLOW_CELL_M);
        dims.set((F32)FOG_FLOW_DIMS[0], (F32)FOG_FLOW_DIMS[1], (F32)FOG_FLOW_DIMS[2], 0.f);
    }
}

void IDWeatherRender::releaseFogFlow()
{
    bindFogUnit(FOG_FLOW_UNIT, 0, GL_TEXTURE_3D);
    for (U32& name : mFogFlowTex)
    {
        if (name)
        {
            LLImageGL::deleteTextures(1, &name);
            name = 0;
        }
    }
    if (mFogSolidTex)
    {
        LLImageGL::deleteTextures(1, &mFogSolidTex);
        mFogSolidTex = 0;
    }
    if (mFogFlowProgram)
    {
        glDeleteProgram(mFogFlowProgram);
        mFogFlowProgram = 0;
    }
    mFogWallsTarget.release();
    mFogFlowPlaced = false;
    mFogFlowFresh = false;
    mFogFlowStepped = false;
    mFogWallsDue = false;
    mFogFlowShift[0] = mFogFlowShift[1] = mFogFlowShift[2] = 0;
    mFogWallsHash = 0;
    mFogFlowRegion = 0;
}

void IDWeatherRender::releaseFogGround()
{
    releaseFogFlow();
    bindFogUnit(FOG_GROUND_UNIT, 0);
    bindFogUnit(FOG_SHELTER_UNIT, 0);
    bindFogUnit(FOG_NOISE_UNIT, 0, GL_TEXTURE_3D);
    if (mFogNoiseTex)
    {
        LLImageGL::deleteTextures(1, &mFogNoiseTex);
        mFogNoiseTex = 0;
    }
    if (mFogGroundTex)
    {
        LLImageGL::deleteTextures(1, &mFogGroundTex);
        mFogGroundTex = 0;
    }
    std::vector<F32>().swap(mFogGroundSmooth);
    mFogGroundValid = false;
    mFogGroundBuiltAt = -1.0;
}

bool IDWeatherRender::debrisWanted() const
{
    if (gIDHeadless || mDebrisFailed || !debrisCaps() || !gIDDebrisProgram.isComplete())
    {
        return false;
    }
    const IDWeatherSettings& e = IDWeather::instance().inEffect();
    return e.mEnabled && e.mDebrisOn;
}

bool IDWeatherRender::debrisActive() const
{
    return mDebrisBuffer != 0 && mDebrisStepped && !LLViewerCamera::getInstance()->cameraUnderWater();
}

bool IDWeatherRender::allocateDebrisProgram()
{
    mDebrisFailed = true;
    const std::string body = FSShaderUtil::readShaderFile("deferred", "idWeatherDebrisC.glsl", "Weather debris");
    if (body.empty())
    {
        return false;
    }
    FSGLStream::DirectScope direct;
    mDebrisProgram = FSShaderUtil::buildComputeProgram("#version 430 core\n" + body, "Weather debris", "the simulation", "no debris");
    if (!mDebrisProgram)
    {
        return false;
    }
    static_assert(sizeof(mDebrisUniforms) / sizeof(mDebrisUniforms[0]) == DEBRIS_UNIFORMS, "one location per debris uniform");
    for (S32 i = 0; i < DEBRIS_UNIFORMS; ++i)
    {
        mDebrisUniforms[i] = glGetUniformLocation(mDebrisProgram, DEBRIS_UNIFORM_NAMES[i]);
    }
    mDebrisFailed = false;
    return true;
}

bool IDWeatherRender::allocateDebrisPool(U32 pool)
{
    FSGLStream::DirectScope direct;
    glGetError();
    if (!mDebrisBuffer)
    {
        glGenBuffers(1, &mDebrisBuffer);
    }
    if (mDebrisBuffer)
    {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, mDebrisBuffer);
        glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)pool * DEBRIS_STRIDE, nullptr, GL_DYNAMIC_COPY);
        glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32F, GL_RED, GL_FLOAT, nullptr);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
    if (!mDebrisBuffer || glGetError() != GL_NO_ERROR)
    {
        LL_WARNS_ONCE("IDWeather") << "Weather debris: a pool of " << pool << " particles could not be allocated" << LL_ENDL;
        if (mDebrisBuffer)
        {
            glDeleteBuffers(1, &mDebrisBuffer);
            mDebrisBuffer = 0;
        }
        mDebrisPool = 0;
        mDebrisStepped = false;
        return false;
    }
    mDebrisPool = pool;
    return true;
}

U32 IDWeatherRender::debrisFlags() const
{
    return (IDWeather::instance().debrisLook().mStream ? DEBRIS_FLAG_STREAM : 0) | (mCanopyValid ? DEBRIS_FLAG_CANOPY : 0);
}

LLVector4 IDWeatherRender::debrisLook() const
{
    return LLVector4((F32)mDebrisKind, (F32)mDebrisFrame, (F32)mDebrisPool, (F32)debrisFlags());
}

void IDWeatherRender::updateDebris()
{
    const U32 frame = LLFrameTimer::getFrameCount();
    if (mDebrisStepped && frame == mDebrisStepFrame)
    {
        return;
    }
    LLViewerRegion* region = gAgent.getRegion();
    const IDWeather& weather = IDWeather::instance();
    const IDDebrisLook& look = weather.debrisLook();
    if (!region || !look.mKind || LLViewerCamera::getInstance()->cameraUnderWater() || (!mDebrisProgram && !allocateDebrisProgram()))
    {
        return;
    }

    const F64 now = LLFrameTimer::getElapsedSeconds();
    const U32 pool = debrisPoolFor(weather.inEffect().mQuality);
    if (!mDebrisBuffer || pool != mDebrisPool)
    {
        if (mDebrisFailedAt >= 0.0 && now >= mDebrisFailedAt && now - mDebrisFailedAt < FAILED_RETRY_SECONDS)
        {
            return;
        }
        if (!allocateDebrisPool(pool))
        {
            mDebrisFailedAt = now;
            return;
        }
        mDebrisFailedAt = -1.0;
        mDebrisKind = look.mKind;
        mDebrisRegion = region->getHandle();
        mDebrisSteppedAt = -1.0;
    }
    else if (look.mKind != mDebrisKind || region->getHandle() != mDebrisRegion)
    {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, mDebrisBuffer);
        glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32F, GL_RED, GL_FLOAT, nullptr);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        mDebrisKind = look.mKind;
        mDebrisRegion = region->getHandle();
    }

    const F32 dt = mDebrisSteppedAt >= 0.0 ? llclamp((F32)(now - mDebrisSteppedAt), 0.f, DEBRIS_MAX_STEP) : 0.f;
    mDebrisSteppedAt = now;
    mDebrisFrame += 1;
    F32 chance = 0.f;
    if (look.mShare > 0.f && look.mLife > 0.f && dt > 0.f)
    {
        const F32 share = llmin(look.mShare, DEBRIS_MAX_SHARE);
        chance = llclamp(dt * share / ((1.f - share) * look.mLife), 0.f, 1.f);
    }

    const LLVector3 camera = LLViewerCamera::getInstance()->getOrigin();
    const F32 clock = (F32)fmod(weather.rainClock(), RAIN_CLOCK_WRAP);
    LLVector4 ground;
    LLVector4 shelter;
    fogRects(ground, shelter);
    const bool valid = shelter.mV[VZ] > 0.f;
    const GLuint map = valid ? mMap.getTexture() : 0;

    const S32* uniforms = mDebrisUniforms;
    glUseProgram(mDebrisProgram);
    glUniform4f(uniforms[DEBRIS_CAMERA], camera.mV[VX], camera.mV[VY], camera.mV[VZ], dt);
    glUniform4f(uniforms[DEBRIS_WIND], look.mWind.mV[VX], look.mWind.mV[VY], look.mGust, clock);
    glUniform4ui(uniforms[DEBRIS_LOOK], mDebrisKind, mDebrisFrame, mDebrisPool, debrisFlags());
    glUniform4f(uniforms[DEBRIS_RATES], chance, look.mNear, look.mFar, 1.f);
    glUniform4f(uniforms[DEBRIS_SHELTER_RECT], shelter.mV[VX], shelter.mV[VY], shelter.mV[VZ],
                valid ? 1.f / shelter.mV[VZ] : 0.f);
    glUniform1i(uniforms[DEBRIS_SHELTER_VALID], valid ? 1 : 0);
    bindFogUnit(FOG_SHELTER_UNIT, map);
    bindFogUnit(DEBRIS_CANOPY_UNIT, mCanopyValid ? mCanopy.getTexture() : 0);
    bindFogUnit(DEBRIS_FLOOR_UNIT, mCanopyValid ? mFloor.getTexture() : 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, DEBRIS_POOL_BINDING, mDebrisBuffer);
    glDispatchCompute((mDebrisPool + DEBRIS_GROUP - 1) / DEBRIS_GROUP, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, DEBRIS_POOL_BINDING, 0);
    bindFogUnit(DEBRIS_CANOPY_UNIT, 0);
    bindFogUnit(DEBRIS_FLOOR_UNIT, 0);
    bindFogUnit(FOG_SHELTER_UNIT, idWeatherFogOn() ? map : 0);
    glUseProgram(LLGLSLShader::sCurBoundShader);

    mDebrisStepped = true;
    mDebrisStepFrame = frame;
}

void IDWeatherRender::renderDebris(LLPipeline& pipe)
{
    static LLStaticHashedString s_view_proj("id_debris_view_proj");
    static LLStaticHashedString s_pixel("id_debris_pixel");
    static LLStaticHashedString s_mask("id_debris_mask");
    static LLStaticHashedString s_light_pos("id_rain_light_pos");
    static LLStaticHashedString s_light_col("id_rain_light_col");
    static LLStaticHashedString s_light_count("id_rain_light_count");

    const FSFrameData::Camera* camera = FSFrameData::viewCamera();
    LLRenderTarget& screen = pipe.mRT->screen;
    if (!camera || !mDebrisBuffer || !mDebrisPool || !screen.isComplete() || !pipe.mRT->deferredScreen.getDepth() ||
        camera->mProj[1][1] <= 0.f)
    {
        return;
    }
    if (mDebrisVB.isNull())
    {
        mDebrisVB = quadVertices(DEBRIS_VERTICES);
        if (mDebrisVB.isNull())
        {
            LL_WARNS_ONCE("IDWeather") << "Weather debris: its vertex buffer could not be allocated, no debris shows" << LL_ENDL;
            return;
        }
    }
    if (!mDebrisTex)
    {
        glGenTextures(1, &mDebrisTex);
        if (!mDebrisTex)
        {
            return;
        }
    }
    glActiveTexture(GL_TEXTURE0 + DEBRIS_POOL_UNIT);
    glBindTexture(GL_TEXTURE_BUFFER, mDebrisTex);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32UI, mDebrisBuffer);
    glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());

    // FSR takes the scene jittered, and the debris with it
    const bool fsr = FSFSR::frameActive();
    F32 jitter_x = 0.f;
    F32 jitter_y = 0.f;
    if (fsr)
    {
        FSFrameData::viewJitter(jitter_x, jitter_y);
    }
    const glm::mat4 view_proj =
        glm::mat4(FSFrameData::jittered(glm::dmat4(FSReverseZ::rasterProjection(camera->mProj)), jitter_x, jitter_y)) *
        camera->mView;
    const U32 width = screen.getWidth();
    const U32 height = screen.getHeight();
    const F32 pixel = 2.f / (camera->mProj[1][1] * (F32)height);

    F32 light_pos[RAIN_MAX_LIGHTS * 4] = {};
    F32 light_col[RAIN_MAX_LIGHTS * 4] = {};
    const S32 light_count = gatherRainLights(pipe, light_pos, light_col);

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLEnable blend(GL_BLEND);

    auto draw = [&](bool mask)
    {
        LLGLSLShader& shader = gIDDebrisProgram;
        pipe.bindDeferredShader(shader);
        bindRainCommon(shader, pipe, fsr);
        shader.uniform1i(s_mask, mask ? 1 : 0);
        shader.uniformMatrix4fv(s_view_proj, 1, GL_FALSE, glm::value_ptr(view_proj));
        shader.uniform1f(s_pixel, pixel);
        shader.uniform4fv(s_light_pos, RAIN_MAX_LIGHTS, light_pos);
        shader.uniform4fv(s_light_col, RAIN_MAX_LIGHTS, light_col);
        shader.uniform1i(s_light_count, light_count);

        mDebrisVB->setBuffer();
        gGL.syncMatrices();
        glDrawArraysInstanced(GL_TRIANGLES, 0, DEBRIS_VERTICES, mDebrisPool);

        pipe.unbindDeferredShader(shader);
    };

    screen.bindTarget();
    gGL.setColorMask(true, true);
    gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_ONE_MINUS_SOURCE_ALPHA, LLRender::BF_ZERO, LLRender::BF_ONE_MINUS_SOURCE_ALPHA);
    draw(false);
    screen.flush();

    // FSR's history holds no debris where it flies this frame: marked, it shows this frame there
    if (LLRenderTarget* mask = fsr ? FSFSR::idMovingMask(width, height) : nullptr)
    {
        mask->bindTarget();
        gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_ONE);
        glBlendEquationSeparate(GL_MAX, GL_MAX);
        draw(true);
        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        mask->flush();
    }

    bindFogUnit(DEBRIS_POOL_UNIT, 0, GL_TEXTURE_BUFFER);
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
}

void IDWeatherRender::releaseDebris()
{
    if (mDebrisBuffer)
    {
        glDeleteBuffers(1, &mDebrisBuffer);
        mDebrisBuffer = 0;
    }
    if (mDebrisTex)
    {
        glDeleteTextures(1, &mDebrisTex);
        mDebrisTex = 0;
    }
    mDebrisVB = nullptr;
    if (mDebrisProgram)
    {
        glDeleteProgram(mDebrisProgram);
        mDebrisProgram = 0;
    }
    mDebrisPool = 0;
    mDebrisKind = 0;
    mDebrisStepped = false;
    mDebrisRegion = 0;
    mDebrisSteppedAt = -1.0;
}

namespace
{
    static_assert(IDWeatherTumbleweeds::VARIANTS == 3, "one vertex buffer a variant");

    // AV tumbleweeds.rs: dry stems, a straw brown
    const LLColor3 TUMBLEWEED_STRAW(0.5f, 0.4f, 0.27f);

    LLVector3 normalizeOr(const LLVector3& v, const LLVector3& fallback)
    {
        const F32 rcp = 1.f / v.length();
        return std::isfinite(rcp) && rcp > 0.f ? v * rcp : fallback;
    }

    // glam Vec3::any_orthonormal_vector (Pixar's orthonormal basis)
    LLVector3 anyOrthonormal(const LLVector3& v)
    {
        const F32 sign = std::copysign(1.f, v.mV[VZ]);
        const F32 a = -1.f / (sign + v.mV[VZ]);
        const F32 b = v.mV[VX] * v.mV[VY] * a;
        return LLVector3(b, sign + v.mV[VY] * v.mV[VY] * a, -v.mV[VY]);
    }

    struct TumbleweedMesh
    {
        std::vector<LLVector3> mPos;
        std::vector<LLVector3> mNormals;
        std::vector<U16> mIndices;

        // AV tumbleweeds.rs twig: a thin square stem from a to b, width across, four flat sides
        void twig(const LLVector3& a, const LLVector3& b, F32 width)
        {
            const LLVector3 z(0.f, 0.f, 1.f);
            const LLVector3 along = normalizeOr(b - a, z);
            const LLVector3 side = anyOrthonormal(along) * width;
            const LLVector3 up = normalizeOr(along % side, z) * width;
            const LLVector3 corners[4] = { side, up, -side, -up };
            for (S32 k = 0; k < 4; ++k)
            {
                const LLVector3& c0 = corners[k];
                const LLVector3& c1 = corners[(k + 1) % 4];
                const LLVector3 n = normalizeOr(c0 + c1, z);
                const U16 base = (U16)mPos.size();
                for (const LLVector3& p : { a + c0, b + c0, b + c1, a + c1 })
                {
                    mPos.push_back(p);
                    mNormals.push_back(n);
                }
                for (U16 i : { 0, 1, 2, 0, 2, 3 })
                {
                    mIndices.push_back(base + i);
                }
            }
        }
    };

    // AV tumbleweeds.rs weed_mesh: a rough ball of crooked twigs, radius about 1, thin square stems between points inside its
    // shell, each bent once
    TumbleweedMesh tumbleweedMesh(U32 variant)
    {
        U32 seed = 0x5bd1e995u ^ (variant * 0x9e3779b9u);
        auto rand = [&seed]()
        {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            return (F32)seed / (F32)U32_MAX;
        };
        auto point = [&](F32 inside)
        {
            const F32 z = rand() * 2.f - 1.f;
            const F32 a = rand() * F_TWO_PI;
            const F32 s = std::sqrt(llmax(1.f - z * z, 0.f));
            const F32 squash = 0.85f + 0.15f * ((F32)variant / 2.f);
            const LLVector3 shell(s * std::cos(a), s * std::sin(a), z * squash);
            return shell * (inside + (1.f - inside) * rand());
        };
        TumbleweedMesh mesh;
        const U32 twigs = 70 + variant * 15;
        for (U32 i = 0; i < twigs; ++i)
        {
            const LLVector3 a = point(0.55f);
            const LLVector3 b = point(0.55f);
            const LLVector3 mid = (a + b) * 0.5f;
            const LLVector3 bend = mid + normalizeOr(mid, LLVector3(0.f, 0.f, 1.f)) * (0.1f + 0.15f * rand());
            const F32 width = 0.012f + 0.01f * rand();
            mesh.twig(a, bend, width);
            mesh.twig(bend, b, width);
        }
        return mesh;
    }

    // Agent space: the weed's place, turn and size (from_scale_rotation_translation)
    glm::mat4 tumbleweedTurn(const glm::quat& rot, F32 radius)
    {
        glm::mat4 m = glm::mat4_cast(rot);
        m[0] *= radius;
        m[1] *= radius;
        m[2] *= radius;
        return m;
    }

    glm::mat4 tumbleweedModel(const LLVector3d& pos, const glm::mat4& turn)
    {
        const LLVector3 at = gAgent.getPosAgentFromGlobal(pos);
        glm::mat4 m = turn;
        m[3] = glm::vec4(at.mV[VX], at.mV[VY], at.mV[VZ], 1.f);
        return m;
    }

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_TUMBLEWEEDS("ID Weather Tumbleweeds");
    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_TUMBLEWEED_SHADOWS("ID Weather Tumbleweed Shadows");

    bool tumbleweeds_active()
    {
        IDWeatherRender& render = IDWeatherRender::instance();
        if (render.tumbleweedsWanted())
        {
            return true;
        }
        render.releaseTumbleweeds();
        return false;
    }

    bool tumbleweed_shadows_active()
    {
        return IDWeatherRender::instance().tumbleweedsWanted();
    }

    // After the motion vectors (0 and 10), whose pass they write their own motion into, before the wet ground (20), which
    // wets them too
    FSFrameHooks::Registration sTumbleweeds(FSFramePoint::AfterGBuffer, 15, "ID Weather Tumbleweeds", FTM_ID_WEATHER_TUMBLEWEEDS,
                                            [](FSFrameHookContext& ctx) { IDWeatherRender::instance().renderTumbleweeds(ctx.mPipe); },
                                            &tumbleweeds_active, true);

    FSFrameHooks::Registration sTumbleweedShadows(FSFramePoint::AfterShadows, 20, "ID Weather Tumbleweed Shadows",
                                                  FTM_ID_WEATHER_TUMBLEWEED_SHADOWS,
                                                  [](FSFrameHookContext& ctx) { IDWeatherRender::instance().renderTumbleweedShadows(ctx.mPipe); },
                                                  &tumbleweed_shadows_active);
}

bool IDWeatherRender::tumbleweedsWanted() const
{
    if (gIDHeadless || !gIDWeatherTumbleweedProgram.isComplete())
    {
        return false;
    }
    const IDWeatherSettings& s = IDWeather::instance().inEffect();
    return s.mEnabled && s.mTumbleweeds;
}

bool IDWeatherRender::allocateTumbleweeds()
{
    if (mTumbleweedVB[0].notNull())
    {
        return true;
    }
    const F64 now = LLFrameTimer::getElapsedSeconds();
    if (mTumbleweedFailedAt >= 0.0 && now >= mTumbleweedFailedAt && now - mTumbleweedFailedAt < FAILED_RETRY_SECONDS)
    {
        return false;
    }
    for (U32 v = 0; v < TUMBLEWEED_VARIANTS; ++v)
    {
        const TumbleweedMesh mesh = tumbleweedMesh(v);
        LLPointer<LLVertexBuffer> vb = new LLVertexBuffer(LLVertexBuffer::MAP_VERTEX | LLVertexBuffer::MAP_NORMAL);
        LLStrider<LLVector3> pos;
        LLStrider<LLVector3> normals;
        LLStrider<U16> indices;
        if (!vb->allocateBuffer((U32)mesh.mPos.size(), (U32)mesh.mIndices.size()) || !vb->getVertexStrider(pos) ||
            !vb->getNormalStrider(normals) || !vb->getIndexStrider(indices))
        {
            LL_WARNS("IDWeather") << "Tumbleweeds: their meshes could not be allocated, none roll" << LL_ENDL;
            releaseTumbleweeds();
            mTumbleweedFailedAt = now;
            return false;
        }
        for (size_t i = 0; i < mesh.mPos.size(); ++i)
        {
            *pos++ = mesh.mPos[i];
            *normals++ = mesh.mNormals[i];
        }
        for (U16 i : mesh.mIndices)
        {
            *indices++ = i;
        }
        vb->unmapBuffer();
        mTumbleweedVB[v] = vb;
    }
    mTumbleweedFailedAt = -1.0;
    return true;
}

void IDWeatherRender::renderTumbleweeds(LLPipeline& pipe)
{
    static LLStaticHashedString s_modelview("id_tw_modelview");
    static LLStaticHashedString s_proj("id_tw_proj");
    static LLStaticHashedString s_colour("id_tw_colour");
    static LLStaticHashedString s_prev_modelview("id_tw_prev_modelview");
    static LLStaticHashedString s_unjittered("id_tw_unjittered");
    static LLStaticHashedString s_eye_to_prev_clip("id_tw_eye_to_prev_clip");
    static LLStaticHashedString s_size("id_tw_size");
    static LLStaticHashedString s_inv_depth_proj("id_tw_inv_depth_proj");

    const std::vector<IDWeatherTumbleweeds::Weed>& weeds = IDWeather::instance().tumbleweeds().weeds();
    const FSFrameData::Camera* camera = FSFrameData::viewCamera();
    LLRenderTarget& gbuffer = pipe.mRT->deferredScreen;
    const FSFrameData& frame = FSFrameData::get();
    if (weeds.empty() || !camera || !gbuffer.isComplete() || !gbuffer.getDepth() || LLRenderTarget::getCurrentBoundTarget() != &gbuffer ||
        !allocateTumbleweeds())
    {
        if (frame.mActive)
        {
            mTumbleweedSeen.clear();
        }
        return;
    }

    F32 jitter_x = 0.f;
    F32 jitter_y = 0.f;
    FSFrameData::viewJitter(jitter_x, jitter_y);
    const glm::mat4 proj(FSFrameData::jittered(glm::dmat4(FSReverseZ::rasterProjection(camera->mProj)), jitter_x, jitter_y));
    const glm::mat4& view = camera->mView;

    std::vector<TumbleweedSeen> seen;
    seen.reserve(weeds.size());
    for (const IDWeatherTumbleweeds::Weed& w : weeds)
    {
        TumbleweedSeen s;
        s.mId = w.mId;
        s.mPos = w.mPos;
        s.mTurn = tumbleweedTurn(w.mRot, w.mRadius);
        seen.push_back(s);
    }

    LLGLSLShader* const outer = LLGLSLShader::sCurBoundShaderPtr;
    gGL.flush();
    {
        LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_LEQUAL);
        LLGLDisable cull(GL_CULL_FACE);
        LLGLDisable blend(GL_BLEND);
        gGL.setColorMask(true, true);

        LLGLSLShader& shader = gIDWeatherTumbleweedProgram;
        shader.bind();
        shader.uniformMatrix4fv(s_proj, 1, GL_FALSE, glm::value_ptr(proj));
        shader.uniform3fv(s_colour, 1, TUMBLEWEED_STRAW.mV);
        for (size_t i = 0; i < weeds.size(); ++i)
        {
            LLVertexBuffer* vb = mTumbleweedVB[weeds[i].mVariant % TUMBLEWEED_VARIANTS];
            const glm::mat4 modelview = view * tumbleweedModel(seen[i].mPos, seen[i].mTurn);
            shader.uniformMatrix4fv(s_modelview, 1, GL_FALSE, glm::value_ptr(modelview));
            vb->setBuffer();
            vb->drawRange(LLRender::TRIANGLES, 0, vb->getNumVerts() - 1, vb->getNumIndices(), 0);
        }
        shader.unbind();
    }

    LLRenderTarget* motion = frame.mActive ? FSMotionVectors::current() : nullptr;
    const FSMotionVectors::Matrices& mx = FSMotionVectors::matrices();
    if (motion && mx.mValid && gIDWeatherTumbleweedMotionProgram.isComplete() && motion->getWidth() == gbuffer.getWidth() &&
        motion->getHeight() == gbuffer.getHeight())
    {
        const bool history = mTumbleweedSeenFrame != 0 && mTumbleweedSeenFrame + 1 == frame.mFrame;
        motion->bindTarget();
        {
            LLGLDepthTest depth(GL_FALSE, GL_FALSE);
            LLGLDisable cull(GL_CULL_FACE);
            LLGLDisable blend(GL_BLEND);

            LLGLSLShader& shader = gIDWeatherTumbleweedMotionProgram;
            shader.bind();
            shader.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &gbuffer, true, LLTexUnit::TFO_POINT);
            shader.uniformMatrix4fv(s_proj, 1, GL_FALSE, glm::value_ptr(mx.mDepthProj));
            shader.uniformMatrix4fv(s_unjittered, 1, GL_FALSE, glm::value_ptr(mx.mProj));
            shader.uniformMatrix4fv(s_eye_to_prev_clip, 1, GL_FALSE, glm::value_ptr(mx.mEyeToPrevClip));
            shader.uniformMatrix4fv(s_inv_depth_proj, 1, GL_FALSE, glm::value_ptr(mx.mInvDepthProj));
            shader.uniform2f(s_size, (F32)gbuffer.getWidth(), (F32)gbuffer.getHeight());
            for (size_t i = 0; i < weeds.size(); ++i)
            {
                const TumbleweedSeen& now_seen = seen[i];
                const TumbleweedSeen* last = nullptr;
                if (history)
                {
                    for (const TumbleweedSeen& s : mTumbleweedSeen)
                    {
                        if (s.mId == now_seen.mId)
                        {
                            last = &s;
                            break;
                        }
                    }
                }
                const TumbleweedSeen& prev = last ? *last : now_seen;
                LLVertexBuffer* vb = mTumbleweedVB[weeds[i].mVariant % TUMBLEWEED_VARIANTS];
                const glm::mat4 modelview = mx.mView * tumbleweedModel(now_seen.mPos, now_seen.mTurn);
                const glm::mat4 prev_modelview = mx.mView * tumbleweedModel(prev.mPos, prev.mTurn);
                shader.uniformMatrix4fv(s_modelview, 1, GL_FALSE, glm::value_ptr(modelview));
                shader.uniformMatrix4fv(s_prev_modelview, 1, GL_FALSE, glm::value_ptr(prev_modelview));
                vb->setBuffer();
                vb->drawRange(LLRender::TRIANGLES, 0, vb->getNumVerts() - 1, vb->getNumIndices(), 0);
            }
            shader.unbindTexture(LLShaderMgr::DEFERRED_DEPTH);
            shader.unbind();
        }
        motion->flush();
    }

    if (frame.mActive)
    {
        mTumbleweedSeen.swap(seen);
        mTumbleweedSeenFrame = frame.mFrame;
    }
    if (outer)
    {
        outer->bind();
    }
}

void IDWeatherRender::renderTumbleweedShadows(LLPipeline& pipe)
{
    const std::vector<IDWeatherTumbleweeds::Weed>& weeds = IDWeather::instance().tumbleweeds().weeds();
    if (weeds.empty() || !LLPipeline::sRenderDeferred || LLPipeline::RenderShadowDetail <= 0 || pipe.mShadowFrame == mTumbleweedShadowFrame ||
        !gDeferredShadowProgram.isComplete() || !allocateTumbleweeds())
    {
        return;
    }
    mTumbleweedShadowFrame = pipe.mShadowFrame;

    LLGLSLShader* const outer = LLGLSLShader::sCurBoundShaderPtr;
    gGL.flush();
    {
        // As LLPipeline::renderShadow draws its opaque casters. Only the two nearest cascades: the far ones may be kept from
        // earlier frames, and a weed drawn into them would stay where it was.
        FSReverseZ::StandardScope standard_depth;
        LLGLEnable cull(GL_CULL_FACE);
        LLGLEnable clamp_depth(GL_DEPTH_CLAMP);
        LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_LESS);
        if (LLPipeline::RenderShadowDetail <= 2)
        {
            gGL.setColorMask(false, false);
        }
        gGL.matrixMode(LLRender::MM_PROJECTION);
        gGL.pushMatrix();
        gGL.matrixMode(LLRender::MM_MODELVIEW);
        gGL.pushMatrix();
        gDeferredShadowProgram.bind();
        gGL.diffuseColor4f(1.f, 1.f, 1.f, 1.f);
        for (S32 j = 0; j < 2; ++j)
        {
            LLRenderTarget& map = pipe.mRT->shadow[j];
            const bool cleared = pipe.mShadowExtents[j][0].isExactlyZero() && pipe.mShadowExtents[j][1].isExactlyZero();
            if (j > LLPipeline::RenderShadowSplits || cleared || !map.getDepth())
            {
                continue;
            }
            map.bindTarget();
            gGL.matrixMode(LLRender::MM_PROJECTION);
            gGL.loadMatrix(glm::value_ptr(pipe.mShadowProjection[j]));
            gGL.matrixMode(LLRender::MM_MODELVIEW);
            for (const IDWeatherTumbleweeds::Weed& w : weeds)
            {
                LLVertexBuffer* vb = mTumbleweedVB[w.mVariant % TUMBLEWEED_VARIANTS];
                const glm::mat4 modelview = pipe.mShadowModelview[j] * tumbleweedModel(w.mPos, tumbleweedTurn(w.mRot, w.mRadius));
                gGL.loadMatrix(glm::value_ptr(modelview));
                vb->setBuffer();
                vb->drawRange(LLRender::TRIANGLES, 0, vb->getNumVerts() - 1, vb->getNumIndices(), 0);
            }
            map.flush();
        }
        gDeferredShadowProgram.unbind();
        gGL.matrixMode(LLRender::MM_PROJECTION);
        gGL.popMatrix();
        gGL.matrixMode(LLRender::MM_MODELVIEW);
        gGL.popMatrix();
        gGL.setColorMask(true, true);
    }
    gGLLastMatrix = nullptr;
    if (outer)
    {
        outer->bind();
    }
}

void IDWeatherRender::releaseTumbleweeds()
{
    for (LLPointer<LLVertexBuffer>& vb : mTumbleweedVB)
    {
        vb = nullptr;
    }
    mTumbleweedSeen.clear();
    mTumbleweedSeenFrame = 0;
}

namespace
{
    constexpr F32 SNOW_MESH_FIRST = 7.68f;
    constexpr F32 SNOW_MESH_EDGE_END = 0.98f;
    constexpr U32 SNOW_BASE_SIZE = 1024;
    constexpr F64 SNOW_BASE_TEXEL = 0.08;
    constexpr F64 SNOW_BASE_SNAP_TEXELS = 32;
    constexpr F64 SNOW_BASE_REFRESH_SECONDS = 1.0;

    struct DeepSnowGrid
    {
        U32 mCells;
        U32 mLevels;
        F32 mReach;
    };

    DeepSnowGrid deepSnowGrid(S32 quality, F32 reach)
    {
        U32 cells = 192;
        F32 share = 1.f;
        if (quality == 0)
        {
            cells = 64;
            share = 10.f / 15.f;
        }
        else if (quality == 1)
        {
            cells = 96;
            share = 13.f / 15.f;
        }
        reach = llclamp(reach, 1.f, 60.f) * share;
        U32 levels = 1;
        while (true)
        {
            const F32 s = SNOW_MESH_FIRST / (F32)cells * (F32)(1u << (levels - 1));
            const F32 half = (F32)cells * 0.5f * s;
            if (half - 2.f * s >= reach * SNOW_MESH_EDGE_END || levels >= 8)
            {
                return { cells, levels, reach };
            }
            ++levels;
        }
    }

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_DEEP_SNOW_GRID("ID Weather Deep Snow Grid");

    bool deep_snow_grid_active()
    {
        IDWeatherRender& render = IDWeatherRender::instance();
        if (render.deepSnowWanted())
        {
            return true;
        }
        render.releaseDeepSnow();
        return false;
    }

    // After the shelter map (0) and the wet memory (10), which it reads
    FSFrameHooks::Registration sDeepSnowGrid(FSFramePoint::AfterShadows, 12, "ID Weather Deep Snow Grid", FTM_ID_WEATHER_DEEP_SNOW_GRID,
                                             [](FSFrameHookContext&) { IDWeatherRender::instance().updateDeepSnow(); },
                                             &deep_snow_grid_active);

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_DEEP_SNOW("ID Weather Deep Snow");

    bool deep_snow_draw_active()
    {
        const IDWeatherRender& render = IDWeatherRender::instance();
        return render.deepSnowWanted() && render.deepSnowReady();
    }

    // Before the motion vectors (0), which read its depth, and the wet ground (20), which leaves it alone
    FSFrameHooks::Registration sDeepSnow(FSFramePoint::AfterGBuffer, -10, "ID Weather Deep Snow", FTM_ID_WEATHER_DEEP_SNOW,
                                         [](FSFrameHookContext& ctx) { IDWeatherRender::instance().renderDeepSnow(ctx.mPipe); },
                                         &deep_snow_draw_active, true);
}

bool IDWeatherRender::deepSnowWanted() const
{
    if (gIDHeadless || !gIDSnowBaseProgram.isComplete() || !gIDSnowPointsProgram.isComplete() || !gIDSnowShapeProgram.isComplete() ||
        !gIDSnowCellsProgram.isComplete() || !gIDSnowDeepProgram.isComplete())
    {
        return false;
    }
    const IDWeatherSettings& e = IDWeather::instance().inEffect();
    return e.mSnowDeep && e.mSnowSettles && snowWanted();
}

void IDWeatherRender::updateDeepSnow()
{
    static LLStaticHashedString s_corner("id_snow_base_corner");
    static LLStaticHashedString s_stride("id_snow_base_stride");

    mDeepReady = false;
    mDeepDrawnView = false;
    if (!mValid || !mMap.isComplete() || !mWetDrawn || gPipeline.mScreenTriangleVB.isNull())
    {
        return;
    }

    const IDWeather& weather = IDWeather::instance();
    const LLVector3 centre = weather.trail().centre();
    const LLVector3d centre_global = gAgent.getPosGlobalFromAgent(centre);
    mDeepCentre = centre_global;
    const DeepSnowGrid grid = deepSnowGrid(weather.rainLook().mQuality, weather.inEffect().mSnowDeepReach);
    mDeepCells = grid.mCells;
    mDeepLevels = grid.mLevels;
    mDeepReach = grid.mReach;

    const F64 now = LLFrameTimer::getElapsedSeconds();
    if (!mDeepBase.isComplete())
    {
        if (mDeepFailedAt >= 0.0 && now - mDeepFailedAt < FAILED_RETRY_SECONDS && now >= mDeepFailedAt)
        {
            return;
        }
        if (!mDeepBase.allocate(SNOW_BASE_SIZE, SNOW_BASE_SIZE, GL_RGBA32F))
        {
            LL_WARNS("IDWeather") << "Deep snow: the base map could not be allocated, the snow lies flat" << LL_ENDL;
            releaseDeepSnow();
            mDeepFailedAt = now;
            return;
        }
    }

    const F64 step = SNOW_BASE_TEXEL * SNOW_BASE_SNAP_TEXELS;
    const F64 half = SNOW_BASE_TEXEL * (F64)SNOW_BASE_SIZE * 0.5;
    const S64 bx = (S64)std::round((centre_global.mdV[VX] - half) / step);
    const S64 by = (S64)std::round((centre_global.mdV[VY] - half) / step);
    const bool due = !mDeepBaseDrawn || mShelterDrawn != mDeepBaseShelter || bx != mDeepBaseX || by != mDeepBaseY ||
                     now < mDeepBaseAt || now - mDeepBaseAt > SNOW_BASE_REFRESH_SECONDS;
    if (due)
    {
        const LLVector3 corner = gAgent.getPosAgentFromGlobal(LLVector3d((F64)bx * step, (F64)by * step, 0.0));
        const F32 texel = (F32)SNOW_BASE_TEXEL;
        const F32 size = (F32)SNOW_BASE_SIZE;
        const F32 reach = (grid.mReach * SNOW_MESH_EDGE_END + 2.f) / texel;
        S32 lo[2];
        S32 hi[2];
        for (S32 k = 0; k < 2; ++k)
        {
            const F32 at = (centre.mV[k] - corner.mV[k]) / texel;
            lo[k] = (S32)llclamp(std::floor(at - reach), 0.f, size);
            hi[k] = (S32)llclamp(std::ceil(at + reach), 0.f, size);
        }
        LLGLSLShader& shader = gIDSnowBaseProgram;

        gGL.flush();
        LLGLDepthTest depth(GL_FALSE, GL_FALSE);
        LLGLDisable cull(GL_CULL_FACE);
        LLGLDisable blend(GL_BLEND);
        gGL.setColorMask(true, true);

        mDeepBase.bindTarget();
        {
            LLGLDisable no_scissor(GL_SCISSOR_TEST);
            const GLfloat zero[4] = { 0.f, 0.f, 0.f, 0.f };
            glClearBufferfv(GL_COLOR, 0, zero);
        }
        GLint saved_scissor[4] = {};
        glGetIntegerv(GL_SCISSOR_BOX, saved_scissor);
        {
            LLGLEnable scissor(GL_SCISSOR_TEST);
            glScissor(lo[0], lo[1], llmax(hi[0] - lo[0], 1), llmax(hi[1] - lo[1], 1));

            shader.bind();
            bindShelter(shader);
            bindWet(shader);
            shader.uniform2f(s_corner, corner.mV[VX], corner.mV[VY]);
            shader.uniform1f(s_stride, (F32)llmax(1.0, std::round(SNOW_BASE_TEXEL / mTexel)));

            gPipeline.mScreenTriangleVB->setBuffer();
            gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);

            shader.unbindTexture(LLShaderMgr::ID_WET_MAP);
            shader.unbindTexture(LLShaderMgr::ID_GROUND_MAP);
            shader.unbindTexture(LLShaderMgr::ID_SHELTER_MAP);
            shader.unbind();
        }
        glScissor(saved_scissor[0], saved_scissor[1], saved_scissor[2], saved_scissor[3]);
        mDeepBase.flush();

        mDeepBaseShelter = mShelterDrawn;
        mDeepBaseX = bx;
        mDeepBaseY = by;
        mDeepBaseAt = now;
        mDeepBaseDrawn = true;
    }

    const U32 n = grid.mCells;
    const U32 points_w = n + 1;
    const U32 points_h = (n + 1) * grid.mLevels;
    const U32 cells_w = 2 * n;
    const U32 cells_h = n * grid.mLevels;
    if (!mDeepPoints.isComplete() || mDeepPoints.getNumTextures() < 2 || mDeepPoints.getWidth() != points_w ||
        mDeepPoints.getHeight() != points_h || !mDeepShape.isComplete() || mDeepShape.getNumTextures() < 2 ||
        mDeepShape.getWidth() != points_w || mDeepShape.getHeight() != points_h || !mDeepCellMap.isComplete() ||
        mDeepCellMap.getWidth() != cells_w || mDeepCellMap.getHeight() != cells_h)
    {
        mDeepPoints.release();
        mDeepShape.release();
        mDeepCellMap.release();
        if (!mDeepPoints.allocate(points_w, points_h, GL_RGBA32F) || !mDeepPoints.addColorAttachment(GL_RGBA32F) ||
            !mDeepShape.allocate(points_w, points_h, GL_RGBA32F) || !mDeepShape.addColorAttachment(GL_RGBA32F) ||
            !mDeepCellMap.allocate(cells_w, cells_h, GL_RGBA32F))
        {
            LL_WARNS("IDWeather") << "Deep snow: the grid's targets could not be allocated, the snow lies flat" << LL_ENDL;
            releaseDeepSnow();
            mDeepFailedAt = now;
            return;
        }
    }

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDisable scissor(GL_SCISSOR_TEST);
    LLGLDisable blend(GL_BLEND);
    gGL.setColorMask(true, true);

    auto draw = []()
    {
        gPipeline.mScreenTriangleVB->setBuffer();
        gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
    };

    {
        LLGLSLShader& shader = gIDSnowPointsProgram;
        mDeepPoints.bindTarget();
        shader.bind();
        bindShelter(shader);
        bindWet(shader);
        bindDeepSnowBase(shader);
        draw();
        shader.unbindTexture(LLShaderMgr::ID_SNOW_BASE_MAP);
        shader.unbindTexture(LLShaderMgr::ID_WET_MAP);
        shader.unbindTexture(LLShaderMgr::ID_GROUND_MAP);
        shader.unbindTexture(LLShaderMgr::ID_SHELTER_MAP);
        shader.unbind();
        mDeepPoints.flush();
    }
    {
        LLGLSLShader& shader = gIDSnowShapeProgram;
        mDeepShape.bindTarget();
        shader.bind();
        bindWet(shader);
        bindTrail(shader, true);
        bindDeepSnowBase(shader);
        draw();
        shader.unbindTexture(LLShaderMgr::ID_SNOW_BASE_MAP);
        shader.unbindTexture(LLShaderMgr::ID_SNOW_TRAIL_MAP);
        shader.unbindTexture(LLShaderMgr::ID_WET_MAP);
        shader.unbindTexture(LLShaderMgr::ID_GROUND_MAP);
        shader.unbind();
        mDeepShape.flush();
    }
    {
        LLGLSLShader& shader = gIDSnowCellsProgram;
        mDeepCellMap.bindTarget();
        shader.bind();
        bindShelter(shader);
        bindWet(shader);
        bindDeepSnowBase(shader);
        shader.bindTexture(LLShaderMgr::ID_SNOW_POINTS_MAP, &mDeepPoints, false, LLTexUnit::TFO_POINT, 0);
        draw();
        shader.unbindTexture(LLShaderMgr::ID_SNOW_POINTS_MAP);
        shader.unbindTexture(LLShaderMgr::ID_SNOW_BASE_MAP);
        shader.unbindTexture(LLShaderMgr::ID_WET_MAP);
        shader.unbindTexture(LLShaderMgr::ID_GROUND_MAP);
        shader.unbindTexture(LLShaderMgr::ID_SHELTER_MAP);
        shader.unbind();
        mDeepCellMap.flush();
    }

    mDeepReady = mDeepBaseDrawn;
}

void IDWeatherRender::renderDeepSnow(LLPipeline& pipe)
{
    static LLStaticHashedString s_view("id_snow_deep_view");
    static LLStaticHashedString s_proj("id_snow_deep_proj");
    static LLStaticHashedString s_cam("id_wet_cam");
    static LLStaticHashedString s_anchor("id_wet_anchor");
    static LLStaticHashedString s_screen("id_wet_screen");
    static LLStaticHashedString s_snow_far("id_snow_far");
    static LLStaticHashedString s_snow_sun("id_snow_sun");
    static LLStaticHashedString s_snow_tint("id_rain_tint_snow");
    static LLStaticHashedString s_debug("id_snow_deep_debug");
    static LLCachedControl<bool> debug(gSavedSettings, "IDWeatherWetDebug", false);

    mDeepDrawnView = false;
    const FSFrameData::Camera* camera = FSFrameData::viewCamera();
    LLRenderTarget& gbuffer = pipe.mRT->deferredScreen;
    ViewTerms terms;
    if (!camera || !gbuffer.isComplete() || !gbuffer.getDepth() || LLRenderTarget::getCurrentBoundTarget() != &gbuffer ||
        !viewTerms(terms, true))
    {
        return;
    }
    if (mDeepVB.isNull())
    {
        mDeepVB = quadVertices();
        if (mDeepVB.isNull())
        {
            return;
        }
    }

    F32 jitter_x = 0.f;
    F32 jitter_y = 0.f;
    FSFrameData::viewJitter(jitter_x, jitter_y);
    const glm::mat4 proj(FSFrameData::jittered(glm::dmat4(FSReverseZ::rasterProjection(camera->mProj)), jitter_x, jitter_y));

    const IDWeather& weather = IDWeather::instance();
    const IDWeatherSettings& settings = weather.inEffect();
    const IDRainLook& look = weather.rainLook();
    const U32 width = gbuffer.getWidth();
    const U32 height = gbuffer.getHeight();
    LLVector3 sun = LLEnvironment::instance().getLightDirection();
    sun.normalize();
    static const LLColor4 SAND_LINEAR(0.62f, 0.49f, 0.32f, 1.f);

    LLGLSLShader* const outer = LLGLSLShader::sCurBoundShaderPtr;
    gGL.flush();
    {
        LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_LEQUAL);
        LLGLDisable cull(GL_CULL_FACE);
        LLGLDisable blend(GL_BLEND);
        gGL.setColorMask(true, true);

        LLGLSLShader& shader = gIDSnowDeepProgram;
        shader.bind();
        shader.uniformMatrix4fv(s_view, 1, GL_FALSE, glm::value_ptr(camera->mView));
        shader.uniformMatrix4fv(s_proj, 1, GL_FALSE, glm::value_ptr(proj));
        shader.uniform4f(s_cam, terms.mCamAgent.mV[VX], terms.mCamAgent.mV[VY], terms.mCamAgent.mV[VZ], LLEnvironment::instance().getWaterHeight());
        shader.uniform2f(s_anchor, terms.mAnchorAgent.mV[VX], terms.mAnchorAgent.mV[VY]);
        shader.uniform4f(s_screen, (F32)width, (F32)height, 1.f / (F32)width, 1.f / (F32)height);
        shader.uniform1f(s_debug, debug ? 1.f : 0.f);
        bindShelter(shader);
        bindWet(shader);
        bindTrail(shader, true);
        const bool snow_detail = bindSnowTextures(shader);
        shader.uniform4f(s_snow_far, settings.mSnowDistance, snow_detail ? 1.f : 0.f, 0.f, 0.f);
        shader.uniform3f(s_snow_sun, sun.mV[VX], sun.mV[VY], sun.mV[VZ]);
        shader.uniform4fv(s_snow_tint, 1, weather.lyingSand() ? SAND_LINEAR.mV : look.mSnowTint.mV);
        bindDeepSnowBase(shader);
        shader.bindTexture(LLShaderMgr::ID_SNOW_POINTS_MAP, &mDeepPoints, false, LLTexUnit::TFO_POINT, 0);
        shader.bindTexture(LLShaderMgr::ID_SNOW_POINT_GROUND_MAP, &mDeepPoints, false, LLTexUnit::TFO_POINT, 1);
        shader.bindTexture(LLShaderMgr::ID_SNOW_CELLS_MAP, &mDeepCellMap, false, LLTexUnit::TFO_POINT, 0);
        shader.bindTexture(LLShaderMgr::ID_SNOW_PILLOW_MAP, &mDeepShape, false, LLTexUnit::TFO_POINT, 0);
        shader.bindTexture(LLShaderMgr::ID_SNOW_BANK_MAP, &mDeepShape, false, LLTexUnit::TFO_POINT, 1);

        mDeepVB->setBuffer();
        gGL.syncMatrices();
        glDrawArraysInstanced(GL_TRIANGLES, 0, (GLsizei)(mDeepLevels * mDeepCells * mDeepCells * 6), 2);

        shader.unbindTexture(LLShaderMgr::ID_SNOW_BANK_MAP);
        shader.unbindTexture(LLShaderMgr::ID_SNOW_PILLOW_MAP);
        shader.unbindTexture(LLShaderMgr::ID_SNOW_CELLS_MAP);
        shader.unbindTexture(LLShaderMgr::ID_SNOW_POINT_GROUND_MAP);
        shader.unbindTexture(LLShaderMgr::ID_SNOW_POINTS_MAP);
        shader.unbindTexture(LLShaderMgr::ID_SNOW_BASE_MAP);
        if (snow_detail)
        {
            unbindSnowTextures(shader);
        }
        shader.unbindTexture(LLShaderMgr::ID_SNOW_TRAIL_MAP);
        shader.unbindTexture(LLShaderMgr::ID_GROUND_MAP);
        shader.unbindTexture(LLShaderMgr::ID_WET_MAP);
        shader.unbindTexture(LLShaderMgr::ID_SHELTER_MAP);
        shader.unbind();
    }
    if (outer)
    {
        outer->bind();
    }
    mDeepDrawnView = true;
}

void IDWeatherRender::setDeepSnowGrid(LLGLSLShader& shader) const
{
    static LLStaticHashedString s_mesh("id_snow_mesh");
    static LLStaticHashedString s_corner("id_snow_base_corner");

    const F64 step = SNOW_BASE_TEXEL * SNOW_BASE_SNAP_TEXELS;
    const LLVector3 me = gAgent.getPosAgentFromGlobal(mDeepCentre);
    const LLVector3 corner = gAgent.getPosAgentFromGlobal(LLVector3d((F64)mDeepBaseX * step, (F64)mDeepBaseY * step, 0.0));
    shader.uniform4f(s_mesh, me.mV[VX], me.mV[VY], mDeepReach, (F32)(mDeepCells * 16 + mDeepLevels));
    shader.uniform2f(s_corner, corner.mV[VX], corner.mV[VY]);
}

void IDWeatherRender::bindDeepSnowBase(LLGLSLShader& shader)
{
    setDeepSnowGrid(shader);
    shader.bindTexture(LLShaderMgr::ID_SNOW_BASE_MAP, &mDeepBase, false, LLTexUnit::TFO_POINT);
}

void IDWeatherRender::releaseDeepSnow()
{
    mDeepVB = nullptr;
    mDeepBase.release();
    mDeepPoints.release();
    mDeepShape.release();
    mDeepCellMap.release();
    mDeepCentre.setZero();
    mDeepCells = 0;
    mDeepLevels = 0;
    mDeepReach = 0.f;
    mDeepBaseX = 0;
    mDeepBaseY = 0;
    mDeepBaseShelter = 0;
    mDeepBaseAt = -1.0;
    mDeepBaseDrawn = false;
    mDeepReady = false;
    mDeepDrawnView = false;
    mDeepFailedAt = -1.0;
}

bool idWeatherFogUploadHeightFog(LLGLSLShader* shader)
{
    static LLStaticHashedString s_fog("fs_height_fog");
    static LLStaticHashedString s_colour("fs_height_fog_color");
    static LLStaticHashedString s_scatter("fs_height_fog_scatter");
    static LLStaticHashedString s_view("id_fog_view");
    static LLStaticHashedString s_ground_map("id_fog_ground_map");
    static LLStaticHashedString s_shelter_map("id_fog_shelter_map");
    static LLStaticHashedString s_axes_x("id_fog_axes_x");
    static LLStaticHashedString s_axes_y("id_fog_axes_y");
    static LLStaticHashedString s_axes_z("id_fog_axes_z");
    static LLStaticHashedString s_ground_rect("id_fog_ground_rect");
    static LLStaticHashedString s_shelter_rect("id_fog_shelter_rect");
    static LLStaticHashedString s_noise_map("id_fog_noise_map");
    static LLStaticHashedString s_noise("id_fog_noise");
    static LLStaticHashedString s_flow_map("id_fog_flow_map");
    static LLStaticHashedString s_flow_rect("id_fog_flow_rect");
    static LLStaticHashedString s_flow_cells("id_fog_flow_cells");
    shader->uniform1i(s_ground_map, (GLint)FOG_GROUND_UNIT);
    shader->uniform1i(s_shelter_map, (GLint)FOG_SHELTER_UNIT);
    shader->uniform1i(s_noise_map, (GLint)FOG_NOISE_UNIT);
    shader->uniform1i(s_flow_map, (GLint)FOG_FLOW_UNIT);
    if (!idWeatherFogOn())
    {
        shader->uniform4f(s_view, 0.f, 0.f, 0.f, 0.f);
        static LLCachedControl<bool> user_fog(gSavedSettings, "FSRenderHeightFog", false);
        if (user_fog)
        {
            return false;
        }
        shader->uniform4f(s_fog, 0.f, 0.f, 0.f, 0.f);
        return true;
    }

    LLEnvironment& environment = LLEnvironment::instance();
    if (!environment.getCurrentEnvironmentInstance())
    {
        return true;
    }
    const IDFogLook& look = IDWeather::instance().fogLook();
    LLViewerCamera& camera = *LLViewerCamera::getInstance();
    const LLVector3 eye = camera.getOrigin();
    const bool main_view = !gCubeSnapshot && !LLPipeline::sReflectionRender;
    shader->uniform4f(s_fog, look.mSigma, look.mFalloff, look.mGroundZ - environment.getWaterHeight(), 1.f);
    shader->uniform4f(s_colour, look.mColour.mV[VRED], look.mColour.mV[VGREEN], look.mColour.mV[VBLUE], look.mOwnHue ? 0.f : 1.f);
    shader->uniform2f(s_scatter, look.mAnisotropy, llmax(camera.getFar(), 64.f));
    shader->uniform4f(s_view, eye.mV[VX], eye.mV[VY], eye.mV[VZ], main_view ? 1.f : 0.f);
    if (main_view)
    {
        // The agent's axes in view space, whose x is -left, y up and z -at
        const LLVector3 at = camera.getAtAxis();
        const LLVector3 left = camera.getLeftAxis();
        const LLVector3 up = camera.getUpAxis();
        shader->uniform3f(s_axes_x, -left.mV[VX], up.mV[VX], -at.mV[VX]);
        shader->uniform3f(s_axes_y, -left.mV[VY], up.mV[VY], -at.mV[VY]);
        shader->uniform3f(s_axes_z, -left.mV[VZ], up.mV[VZ], -at.mV[VZ]);
        LLVector4 ground;
        LLVector4 shelter;
        IDWeatherRender::instance().fogRects(ground, shelter);
        shader->uniform4f(s_ground_rect, ground.mV[VX], ground.mV[VY], ground.mV[VZ], environment.getWaterHeight());
        shader->uniform4f(s_shelter_rect, shelter.mV[VX], shelter.mV[VY], shelter.mV[VZ], 0.f);
        shader->uniform4f(s_noise, look.mNoise.mV[VX], look.mNoise.mV[VY], look.mNoise.mV[VZ],
                          IDWeatherRender::instance().fogNoiseReady() ? FOG_NOISE_STRENGTH : 0.f);
        LLVector4 flow;
        LLVector4 cells;
        IDWeatherRender::instance().fogFlowRect(flow, cells);
        shader->uniform4f(s_flow_rect, flow.mV[VX], flow.mV[VY], flow.mV[VZ], flow.mV[VW]);
        shader->uniform3f(s_flow_cells, cells.mV[VX], cells.mV[VY], cells.mV[VZ]);
    }
    return true;
}

bool idWeatherFogAirUniforms(LLGLSLShader* shader, bool use_fog)
{
    if (!idWeatherFogOn())
    {
        return false;
    }
    static LLStaticHashedString s_air_fog("fs_air_fog");
    static LLStaticHashedString s_air_plane("fs_air_plane");
    LLEnvironment& environment = LLEnvironment::instance();
    if (!use_fog || !LLGLSLShader::sFSHeightFog || !environment.getCurrentEnvironmentInstance())
    {
        shader->uniform4f(s_air_fog, 0.f, 0.f, 0.f, 0.f);
        shader->uniform4f(s_air_plane, 0.f, 0.f, 1.f, 0.f);
        return true;
    }
    const IDFogLook& look = IDWeather::instance().fogLook();
    const F32 base = look.mGroundZ - environment.getWaterHeight();
    const LLVector4& water = LLDrawPoolAlpha::sWaterPlane;
    shader->uniform4f(s_air_fog, look.mSigma, look.mFalloff, 0.f, 1.f);
    shader->uniform4f(s_air_plane, water.mV[VX], water.mV[VY], water.mV[VZ], water.mV[VW] - base);
    return true;
}

void idWeatherFogUploadHaze(LLGLSLShader* shader)
{
    if (!idWeatherFogOn())
    {
        return;
    }
    static LLStaticHashedString s_wind("fs_fog_wind");
    shader->uniform4f(s_wind, 0.f, 0.f, 0.f, 0.f);
}
