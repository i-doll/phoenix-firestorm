/**
 * @file fshudnametag.cpp
 * @brief Firestorm additions to LLHUDNameTag: pill style name tags (FSNameTagPillStyle) with profile pictures
 * (FSNameTagProfilePictures) and the chat range dot (FSNameTagChatRangeRing). Split from llhudnametag.cpp
 * (2026-12-11), code moved unchanged. The members are declared in llhudnametag.h.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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

#include "fsrender/post/fshudnametag.h"

#include <deque>
#include <map>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "llhudnametag.h"

#include "llavatarpropertiesprocessor.h"
#include "llfontgl.h"
#include "llframetimer.h"
#include "llrender.h"
#include "llrender2dutils.h"
#include "llui.h"
#include "llviewercontrol.h"
#include "llviewertexture.h"
#include "llviewertexturelist.h"
#include "llviewerwindow.h"

// Pill style name tags (FSNameTagPillStyle). A rounded pill sized to the text, with less
// padding than the stock bubble, and on its left, optionally (FSNameTagProfilePictures), the avatar's
// profile picture filling the round end. Without a picture, a dot tells the chat range they are in
// (FSNameTagChatRangeRing): green within whisper range, yellow within chat range, red within shout range.
namespace
{
    constexpr F32 FS_PILL_PAD_TOP = 2.f;
    constexpr F32 FS_PILL_PAD_BOTTOM = 2.f;
    constexpr F32 FS_PILL_LINE_PAD = 0.f;
    constexpr F32 FS_PILL_GAP = 5.f;            // picture or dot to the text
    constexpr F32 FS_PILL_DOT = 7.f;            // range dot without a picture
    constexpr F32 FS_PILL_MIN_PICTURE = 14.f;   // smaller than this, no picture
    constexpr F32 FS_PILL_FULL_SIZE_DIST = 5.f; // full size up to this far (m)
    constexpr F32 FS_PILL_SHRINK_SECONDS = 0.3f; // to shrink into the picture, or grow back out of it
    constexpr F32 FS_PILL_SCALE_STEP = 0.1f;    // a tag shrinks with distance in steps, each with its own font size
    constexpr F32 FS_PILL_SCALE_HYSTERESIS = 0.02f; // past the half way point between steps before switching

    // eased in and out, for the shrink into the picture
    inline F32 fs_pill_ease(F32 t)
    {
        t = llclamp(t, 0.f, 1.f);
        return t * t * (3.f - 2.f * t);
    }

    // Profile pictures of avatars with a tag, asked for once per session, a couple a second
    class FSNameTagPortraits : public LLAvatarPropertiesObserver
    {
    public:
        static FSNameTagPortraits& instance()
        {   // never deleted: the observer would unregister from a properties processor already gone at exit
            static FSNameTagPortraits* sInstance = new FSNameTagPortraits();
            return *sInstance;
        }

        // The picture to draw, null while not known or loaded. has_picture: the avatar has one (room is
        // made for it while it loads).
        LLViewerFetchedTexture* get(const LLUUID& avatar_id, bool& has_picture)
        {
            Entry& entry = mEntries[avatar_id];
            entry.mLastUsed = LLFrameTimer::getElapsedSeconds(); // see prune
            if (!entry.mKnown)
            {
                // asked for and no answer (the request failed, or the region had no profile capability yet):
                // ask again a little later, a few times
                if (entry.mQueued && entry.mRequested && entry.mTries < MAX_TRIES &&
                    LLFrameTimer::getElapsedSeconds() - entry.mRequestTime > RETRY_AFTER)
                {
                    entry.mQueued = false;
                }
                if (!entry.mQueued)
                {
                    entry.mQueued = true;
                    entry.mRequested = false;
                    mQueue.push_back(avatar_id);
                }
                has_picture = false;
                return nullptr;
            }
            has_picture = entry.mImage.notNull();
            if (!has_picture)
            {
                return nullptr;
            }
            if (entry.mTexture.isNull())
            {
                // At full resolution, kept as long as the session: a UI texture, which the discard bias
                // doesn't shrink and nothing scales down. As a scene texture (LOD_TEXTURE, no boost) on no
                // object, the priority pass set its wanted size back to nothing whenever the bias was above
                // 1.5 (LLViewerTextureList::updateImageDecodePriority), and it often never loaded. As an
                // icon (BOOST_ICON) it was scaled to the draw size, and shared with the UI's avatar icons,
                // which set theirs as small as 32 pixels.
                entry.mTexture = LLViewerTextureManager::getFetchedTexture(entry.mImage, FTT_DEFAULT, true,
                    LLGLTexture::BOOST_UI, LLViewerTexture::FETCHED_TEXTURE);
            }
            if (entry.mTexture->isMissingAsset())
            {
                has_picture = false;
                return nullptr;
            }
            entry.mTexture->fsRequestNameTagFullResolution(); // also applies to already-cached textures
            return entry.mTexture->getDiscardLevel() >= 0 ? entry.mTexture.get() : nullptr;
        }

        void idle()
        {
            prune();
            constexpr F32 REQUEST_INTERVAL = 0.5f;
            if (mQueue.empty() || mRequestTimer.getElapsedTimeF32() < REQUEST_INTERVAL)
            {
                return;
            }
            mRequestTimer.reset();
            const LLUUID avatar_id = mQueue.front();
            mQueue.pop_front();
            Entry& entry = mEntries[avatar_id];
            if (entry.mKnown)
            {
                return;
            }
            entry.mRequested = true;
            entry.mRequestTime = LLFrameTimer::getElapsedSeconds();
            ++entry.mTries;
            LLAvatarPropertiesProcessor::getInstance()->addObserver(avatar_id, this);
            LLAvatarPropertiesProcessor::getInstance()->sendAvatarPropertiesRequest(avatar_id);
        }

        void processProperties(void* data, EAvatarProcessorType type) override
        {
            LLUUID avatar_id;
            LLUUID image_id;
            if (type == APT_PROPERTIES && data)
            {
                const LLAvatarData* props = static_cast<const LLAvatarData*>(data);
                avatar_id = props->avatar_id;
                image_id = props->image_id;
            }
            else if (type == APT_PROPERTIES_LEGACY && data)
            {
                const LLAvatarLegacyData* props = static_cast<const LLAvatarLegacyData*>(data);
                avatar_id = props->avatar_id;
                image_id = props->image_id;
            }
            else
            {
                return;
            }
            Entry& entry = mEntries[avatar_id];
            if (!entry.mKnown || entry.mImage != image_id)
            {
                entry.mTexture = nullptr;
            }
            entry.mImage = image_id;
            entry.mKnown = true;
            LLAvatarPropertiesProcessor::getInstance()->removeObserver(avatar_id, this);
        }

    private:
        // Entries only grew, each holding its picture at full resolution as a UI texture for the session: hours
        // at a busy place kept hundreds resident. A picture not drawn for 2 minutes is let go (fetched again if its tag
        // shows), and an entry not asked for in 30 minutes is forgotten.
        void prune()
        {
            constexpr F32 PRUNE_INTERVAL = 30.f;
            constexpr F64 TEXTURE_IDLE = 120.0;
            constexpr F64 ENTRY_IDLE = 1800.0;
            if (mPruneTimer.getElapsedTimeF32() < PRUNE_INTERVAL)
            {
                return;
            }
            mPruneTimer.reset();
            const F64 now = LLFrameTimer::getElapsedSeconds();
            for (auto it = mEntries.begin(); it != mEntries.end(); )
            {
                Entry& entry = it->second;
                const F64 idle_for = now - entry.mLastUsed;
                if (idle_for > ENTRY_IDLE && !entry.mQueued)
                {
                    if (entry.mRequested && !entry.mKnown)
                    {
                        LLAvatarPropertiesProcessor::getInstance()->removeObserver(it->first, this);
                    }
                    it = mEntries.erase(it);
                    continue;
                }
                if (idle_for > TEXTURE_IDLE)
                {
                    entry.mTexture = nullptr;
                }
                ++it;
            }
        }

        struct Entry
        {
            F64     mLastUsed = 0.0; // LLFrameTimer::getElapsedSeconds when get() last asked
            LLUUID  mImage;
            bool    mKnown = false;
            bool    mQueued = false;
            bool    mRequested = false;
            S32     mTries = 0;
            F64     mRequestTime = 0.0;
            LLPointer<LLViewerFetchedTexture> mTexture;
        };
        static constexpr S32 MAX_TRIES = 3;
        static constexpr F64 RETRY_AFTER = 20.0;
        std::map<LLUUID, Entry> mEntries;
        std::deque<LLUUID>      mQueue;
        LLFrameTimer            mRequestTimer;
        LLFrameTimer            mPruneTimer;
    };

    bool fs_pill_style()
    {
        static LLCachedControl<bool> pill(gSavedSettings, "FSNameTagPillStyle", true);
        return pill;
    }

    bool fs_pill_pictures()
    {
        static LLCachedControl<bool> pictures(gSavedSettings, "FSNameTagProfilePictures", true);
        return pictures;
    }

    // Beyond this distance (m) a tag with a profile picture shows only the picture; 0 never
    F32 fs_pill_picture_only_distance()
    {
        static LLCachedControl<F32> distance(gSavedSettings, "FSNameTagPictureOnlyDistance", 3.f);
        return distance;
    }

    bool fs_pill_ring()
    {
        static LLCachedControl<bool> ring(gSavedSettings, "FSNameTagChatRangeRing", true);
        return ring;
    }

    // Size of a pill tag this far from the camera: full size close by, then shrinking with the square root of the
    // distance, half way between a fixed size and the perspective of the world (0.71 at 10 m, 0.5 at 20 m), down
    // to FSNameTagDistanceMinScale. A straight ramp from 8 to 40 m left most of a crowd at 80 to 100 percent.
    F32 fs_pill_scale(F32 distance)
    {
        static LLCachedControl<bool> scale_with_distance(gSavedSettings, "FSNameTagScaleWithDistance", true);
        static LLCachedControl<F32> min_scale(gSavedSettings, "FSNameTagDistanceMinScale", 0.5f);
        if (!scale_with_distance || distance <= FS_PILL_FULL_SIZE_DIST)
        {
            return 1.f;
        }
        return llclamp(sqrtf(FS_PILL_FULL_SIZE_DIST / distance), llclamp((F32)min_scale, 0.3f, 1.f), 1.f);
    }

    // The tag's scale for a distance, snapped to steps of FS_PILL_SCALE_STEP: the text of a shrunk tag is drawn with
    // a font rasterised at that size (see FSPillFont), and a few sizes keep the number of fonts small. It changes
    // only once the wanted scale is well past the half way point to the next step, so the tag doesn't flip between
    // two sizes at one distance.
    F32 fs_pill_step_scale(F32 distance, F32 current)
    {
        const F32 wanted = fs_pill_scale(distance);
        if (wanted >= 1.f)
        {
            return 1.f;
        }
        if (fabsf(wanted - current) <= 0.5f * FS_PILL_SCALE_STEP + FS_PILL_SCALE_HYSTERESIS)
        {
            return current;
        }
        return llclamp((F32)ll_round(wanted / FS_PILL_SCALE_STEP) * FS_PILL_SCALE_STEP, FS_PILL_SCALE_STEP, 1.f);
    }

    // The font a line of a shrunk tag is drawn with. Scaling the glyphs of the full size font minified them from the
    // font's texture (no mipmaps) into blurry, broken text; instead, the same font (same files, fallbacks for other
    // scripts and emoji, style) rasterised at the smaller size, a derived font size of the registry ("Small@70").
    // It keeps the UI scale and the font size adjustment, as both are part of the named size and of the font's DPI.
    // Made once per font and step, on first use; the fonts belong to the registry, alive to the end of the session.
    // Should one fail to load, the full size font with its glyphs scaled, as before.
    struct FSPillFont
    {
        const LLFontGL* mFont;
        F32 mGlyphScale;    // 1, unless no smaller font could be made

        FSPillFont(const LLFontGL* base, F32 scale)
        :   mFont(base),
            mGlyphScale(1.f)
        {
            const S32 percent = ll_round(scale * 100.f);
            if (!base || percent >= 100)
            {
                return;
            }
            static std::map<std::pair<const LLFontGL*, S32>, const LLFontGL*> fonts;
            auto found = fonts.find(std::make_pair(base, percent));
            if (found == fonts.end())
            {
                const LLFontDescriptor& base_desc = base->getFontDesc();
                LLFontDescriptor desc = base_desc.normalize();
                desc.setTabnum(base_desc.isTabnum());
                desc.setSize(llformat("%s@%d", desc.getSize().c_str(), percent));
                const LLFontGL* font = LLFontGL::getFont(desc);
                if (!font)
                {
                    LL_WARNS_ONCE("NameTags") << "No " << desc.getName() << " font of size " << desc.getSize()
                                              << " for a shrunk name tag; its glyphs are scaled instead" << LL_ENDL;
                }
                found = fonts.emplace(std::make_pair(base, percent), font).first;
            }
            if (found->second)
            {
                mFont = found->second;
            }
            else
            {
                mGlyphScale = scale;
            }
        }

        // in the tag's own (unscaled) pixels
        F32 lineHeight(F32 scale) const
        {
            return (F32)mFont->getLineHeight() * mGlyphScale / scale;
        }
    };

    // hud_render_text at a pixel position: x_vec and y_vec are the tag's pixel vectors, already scaled, and the
    // offsets are in the tag's own (unscaled) pixels
    void fs_pill_text(const LLWString& wstr, const LLVector3& pos_agent, const LLVector3& x_vec, const LLVector3& y_vec,
                      const FSPillFont& pill_font, U8 style, F32 x_offset, F32 y_offset, const LLColor4& color)
    {
        if (wstr.empty())
        {
            return;
        }
        const LLVector3 render_pos = pos_agent + x_vec * x_offset + y_vec * y_offset;
        const LLRect world_view_rect = gViewerWindow->getWorldViewRectRaw();
        const glm::ivec4 viewport(world_view_rect.mLeft, world_view_rect.mBottom, world_view_rect.getWidth(), world_view_rect.getHeight());
        glm::vec3 win_coord = glm::project(glm::vec3(render_pos), get_current_modelview(), get_current_projection(), viewport);

        gGL.matrixMode(LLRender::MM_PROJECTION);
        gGL.pushMatrix();
        gGL.matrixMode(LLRender::MM_MODELVIEW);
        gGL.pushMatrix();
        LLUI::pushMatrix();

        gl_state_for_2d(world_view_rect.getWidth(), world_view_rect.getHeight());
        gViewerWindow->setup3DViewport();

        win_coord.x -= world_view_rect.mLeft;
        win_coord.y -= world_view_rect.mBottom;
        LLUI::loadIdentity();
        gGL.loadIdentity();
        // in raw pixels (the font applies the UI scale itself); glyphs scaled only if no smaller font could be made
        gGL.translatef(floorf(win_coord.x + 0.5f), floorf(win_coord.y + 0.5f), -((win_coord.z * 2.f) - 1.f));
        if (pill_font.mGlyphScale != 1.f)
        {
            gGL.scalef(pill_font.mGlyphScale, pill_font.mGlyphScale, 1.f);
        }
        F32 right_x;
        pill_font.mFont->render(wstr, 0, 0, 0, color, LLFontGL::LEFT, LLFontGL::BASELINE, style, LLFontGL::NO_SHADOW,
                    static_cast<S32>(wstr.length()), 1000, &right_x, /*use_ellipses*/false, /*use_color*/true);

        LLUI::popMatrix();
        gGL.popMatrix();
        gGL.matrixMode(LLRender::MM_PROJECTION);
        gGL.popMatrix();
        gGL.matrixMode(LLRender::MM_MODELVIEW);
    }

    // A point of the tag's plane, x and y in screen pixels from its anchor
    inline void fs_pill_vertex(const LLVector3& origin, const LLVector3& x_vec, const LLVector3& y_vec, F32 x, F32 y)
    {
        gGL.vertex3fv((origin + x_vec * x + y_vec * y).mV);
    }

    // A rounded rectangle, corners of the given radius (half the height makes a pill), untextured
    void fs_rounded_rect(const LLVector3& origin, const LLVector3& x_vec, const LLVector3& y_vec,
                         F32 left, F32 bottom, F32 right, F32 top, F32 radius, const LLColor4& color)
    {
        constexpr S32 CORNER_SEGMENTS = 8;
        radius = llmax(0.f, llmin(radius, llmin((right - left) * 0.5f, (top - bottom) * 0.5f)));
        const F32 cx = (left + right) * 0.5f;
        const F32 cy = (bottom + top) * 0.5f;
        const F32 corner_x[4] = { right - radius, left + radius, left + radius, right - radius };
        const F32 corner_y[4] = { top - radius, top - radius, bottom + radius, bottom + radius };
        std::vector<LLVector2> outline;
        outline.reserve(4 * (CORNER_SEGMENTS + 1));
        for (S32 corner = 0; corner < 4; ++corner)
        {
            for (S32 i = 0; i <= CORNER_SEGMENTS; ++i)
            {
                const F32 angle = F_PI_BY_TWO * ((F32)corner + (F32)i / (F32)CORNER_SEGMENTS);
                outline.emplace_back(corner_x[corner] + radius * cosf(angle), corner_y[corner] + radius * sinf(angle));
            }
        }
        gGL.getTexUnit(0)->bind(LLViewerFetchedTexture::sWhiteImagep);
        gGL.color4fv(color.mV);
        gGL.begin(LLRender::TRIANGLES);
        for (size_t i = 0; i < outline.size(); ++i)
        {
            const LLVector2& a = outline[i];
            const LLVector2& b = outline[(i + 1) % outline.size()];
            gGL.texCoord2f(0.5f, 0.5f);
            fs_pill_vertex(origin, x_vec, y_vec, cx, cy);
            fs_pill_vertex(origin, x_vec, y_vec, a.mV[VX], a.mV[VY]);
            fs_pill_vertex(origin, x_vec, y_vec, b.mV[VX], b.mV[VY]);
        }
        gGL.end();
    }

    // A disc; textured (the bound texture, centre cropped to a square) or plain white
    void fs_disc(const LLVector3& origin, const LLVector3& x_vec, const LLVector3& y_vec,
                 F32 cx, F32 cy, F32 radius, const LLColor4& color, LLViewerTexture* texture)
    {
        constexpr S32 SEGMENTS = 32;
        F32 su = 0.5f;
        F32 sv = 0.5f;
        if (texture)
        {
            gGL.getTexUnit(0)->bind(texture);
            const F32 w = (F32)llmax(texture->getFullWidth(), 1);
            const F32 h = (F32)llmax(texture->getFullHeight(), 1);
            if (w > h)
            {
                su *= h / w;
            }
            else
            {
                sv *= w / h;
            }
        }
        else
        {
            gGL.getTexUnit(0)->bind(LLViewerFetchedTexture::sWhiteImagep);
        }
        gGL.color4fv(color.mV);
        gGL.begin(LLRender::TRIANGLES);
        for (S32 i = 0; i < SEGMENTS; ++i)
        {
            const F32 a0 = F_TWO_PI * (F32)i / (F32)SEGMENTS;
            const F32 a1 = F_TWO_PI * (F32)(i + 1) / (F32)SEGMENTS;
            gGL.texCoord2f(0.5f, 0.5f);
            fs_pill_vertex(origin, x_vec, y_vec, cx, cy);
            gGL.texCoord2f(0.5f + su * cosf(a0), 0.5f + sv * sinf(a0));
            fs_pill_vertex(origin, x_vec, y_vec, cx + radius * cosf(a0), cy + radius * sinf(a0));
            gGL.texCoord2f(0.5f + su * cosf(a1), 0.5f + sv * sinf(a1));
            fs_pill_vertex(origin, x_vec, y_vec, cx + radius * cosf(a1), cy + radius * sinf(a1));
        }
        gGL.end();
    }
}

void LLHUDNameTag::setFSPill(const LLUUID& avatar_id, bool has_ring, const LLColor4& ring_color)
{
    mFSPill = true;
    mFSAvatarID = avatar_id;
    mFSHasRing = has_ring;
    mFSRingColor = ring_color;
}

// Chat bubbles keep the stock look: their label sits on top of the text
bool LLHUDNameTag::fsPillMode() const
{
    return mFSPill && mLabelSegments.empty() && fs_pill_style();
}

void LLHUDNameTag::fsRenderPill(const LLVector3& render_position, const LLVector3& x_pixel_vec_in, const LLVector3& y_pixel_vec_in,
                                const LLColor4& bg_color, F32 alpha_factor)
{
    // mWidth, mHeight and mOffsetY include the distance scale; below, everything is in the tag's own pixels
    // and the pixel vectors are scaled instead
    const F32 scale = llmax(mFSScale, 0.01f);
    const LLVector3 x_pixel_vec = x_pixel_vec_in * scale;
    const LLVector3 y_pixel_vec = y_pixel_vec_in * scale;
    const F32 width = mWidth / scale;
    const F32 height = mHeight / scale;
    const F32 left = -0.5f * width;
    const F32 right = 0.5f * width;
    const F32 top = (F32)mOffsetY / scale;
    const F32 bottom = top - height;
    const F32 mid_y = (top + bottom) * 0.5f;

    // Far away, a tag with a picture shrinks into it (mFSShrink): the box is already part way between the whole
    // tag and the picture on its own, and the picture moves and grows from the tag's round end to the middle
    const F32 shrink = mFSPortrait ? fs_pill_ease(mFSShrink) : 0.f;
    F32 disc_cx = left + height * 0.5f;
    F32 disc_cy = mid_y;
    F32 disc_r = height * 0.5f;
    F32 text_top = top;
    if (shrink > 0.f)
    {
        const F32 above = (mVertAlignment == ALIGN_VERT_CENTER) ? 0.5f : 1.f;   // part of the box above its anchor
        const F32 anchor = top - above * height;
        const F32 full_top = anchor + above * mFSFullHeight;
        const F32 full_r = mFSFullHeight * 0.5f;
        const F32 solo_r = mFSSoloSize * 0.5f;
        const F32 solo_cy = anchor + above * mFSSoloSize - solo_r;
        disc_cx = lerp(-0.5f * mFSFullWidth + full_r, 0.f, shrink);
        disc_cy = lerp(full_top - full_r, solo_cy, shrink);
        disc_r = lerp(full_r, solo_r, shrink);
        text_top = full_top;
    }

    // the background fades as it shrinks, the text faster still
    if (shrink < 1.f)
    {
        LLColor4 bg = bg_color;
        bg.mV[VALPHA] *= 1.f - shrink;
        fs_rounded_rect(render_position, x_pixel_vec, y_pixel_vec, left, bottom, right, top, height * 0.5f, bg);
    }
    const F32 text_fade = llclamp(1.f - 2.f * shrink, 0.f, 1.f);

    // the picture (or the range dot) on the left, then the text after it
    F32 text_left = left + height * 0.5f;
    LLColor4 ring = mFSHasRing && fs_pill_ring() ? mFSRingColor : LLColor4(0.85f, 0.85f, 0.85f, 1.f);
    ring.mV[VALPHA] *= alpha_factor;
    if (mFSPortrait)
    {   // the picture fills the pill's round end, edge to edge
        bool has_picture = false;
        LLViewerFetchedTexture* picture = FSNameTagPortraits::instance().get(mFSAvatarID, has_picture);
        LLColor4 inner = picture ? LLColor4(1.f, 1.f, 1.f, alpha_factor) : LLColor4(0.2f, 0.2f, 0.2f, alpha_factor);
        fs_disc(render_position, x_pixel_vec, y_pixel_vec, disc_cx, disc_cy, disc_r, inner, picture);
        text_left = disc_cx + disc_r + FS_PILL_GAP;
    }
    else if (mFSHasRing && fs_pill_ring())
    {
        const F32 cx = left + height * 0.5f;
        fs_disc(render_position, x_pixel_vec, y_pixel_vec, cx, mid_y, FS_PILL_DOT * 0.5f, ring, nullptr);
        text_left = cx + FS_PILL_DOT * 0.5f + FS_PILL_GAP;
    }
    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    gGL.getTexUnit(0)->enable(LLTexUnit::TT_TEXTURE);

    const bool centered = !mFSPortrait && !(mFSHasRing && fs_pill_ring()) && mTextAlignment == ALIGN_TEXT_CENTER;
    S32 max_lines = getMaxLines();
    S32 start_segment = max_lines < 0 ? 0 : llmax((S32)0, (S32)mTextSegments.size() - max_lines);
    if (text_fade <= 0.f)
    {
        start_segment = (S32)mTextSegments.size();
    }
    F32 y_offset = text_top - FS_PILL_PAD_TOP;
    for (auto segment_iter = mTextSegments.begin() + start_segment; segment_iter != mTextSegments.end(); ++segment_iter)
    {
        const FSPillFont pill_font(segment_iter->mFont, scale);
        y_offset -= pill_font.lineHeight(scale);
        const F32 x_offset = centered ? -0.5f * segment_iter->getWidth(pill_font.mFont) * pill_font.mGlyphScale / scale : text_left;
        LLColor4 text_color = segment_iter->mColor;
        text_color.mV[VALPHA] *= alpha_factor * text_fade;
        fs_pill_text(segment_iter->getText(), render_position, x_pixel_vec, y_pixel_vec, pill_font, segment_iter->mStyle,
                     x_offset, y_offset, text_color);
        y_offset -= FS_PILL_LINE_PAD;
    }
    gGL.color4f(1.0f, 1.0f, 1.0f, 1.0f);
}

// LLHUDNameTag::updateSize: Pill style: less padding, round ends, room for the picture or the range dot
bool LLHUDNameTag::fsUpdatePillSize(S32 start_segment, F32& width)
{
    if (fsPillMode())
    {
        // Sized for the fonts the text is drawn with at this distance (FSPillFont), in the tag's own pixels: a
        // smaller font isn't exactly the full size font scaled, and the box must fit the text it holds
        mFSScale = fs_pill_step_scale(mLastDistance, mFSScale);
        S32 lines = 0;
        F32 text_height = 0.f;
        width = 0.f;
        for (auto seg = mTextSegments.begin() + start_segment; seg != mTextSegments.end(); ++seg)
        {
            const FSPillFont pill_font(seg->mFont, mFSScale);
            text_height += pill_font.lineHeight(mFSScale);
            ++lines;
            const F32 full_width = seg->getWidth(seg->mFont);
            F32 line_width = llmin(full_width, NAMETAG_MAX_WIDTH);
            if (pill_font.mFont != seg->mFont && full_width > 0.f)
            {   // the same share of the line, measured with the font it is drawn with
                line_width *= seg->getWidth(pill_font.mFont) * pill_font.mGlyphScale / (mFSScale * full_width);
            }
            width = llmax(width, line_width);
        }
        mHeight = text_height + FS_PILL_LINE_PAD * (F32)llmax(lines - 1, 0) + FS_PILL_PAD_TOP + FS_PILL_PAD_BOTTOM;

        bool has_picture = false;
        if (fs_pill_pictures() && mFSAvatarID.notNull())
        {
            FSNameTagPortraits::instance().get(mFSAvatarID, has_picture);
        }
        mFSPortrait = has_picture && mHeight >= FS_PILL_MIN_PICTURE;
        const F32 end = mHeight * 0.5f;     // a round end's width
        if (mFSPortrait)
        {
            mWidth = mHeight + FS_PILL_GAP + width + end;
        }
        else if (mFSHasRing && fs_pill_ring())
        {
            mWidth = end + FS_PILL_DOT + FS_PILL_GAP + width + end;
        }
        else
        {
            mWidth = width + 2.f * end;
        }

        // far away, a tag with a picture shrinks into the picture: a disc half as high again as a one line tag
        const F32 picture_only_distance = fs_pill_picture_only_distance();
        const bool picture_only = mFSPortrait && picture_only_distance > 0.f && mLastDistance > picture_only_distance &&
                                  start_segment < (S32)mTextSegments.size();
        const F64 now = LLFrameTimer::getElapsedSeconds();
        const F32 elapsed = (F32)(now - mFSShrinkTime);
        mFSShrinkTime = now;
        const F32 target = picture_only ? 1.f : 0.f;
        if (!mFSPortrait || elapsed > 1.f)
        {   // no picture, or a tag not updated for a while (just made): no animation
            mFSShrink = target;
        }
        else
        {
            const F32 step = elapsed / FS_PILL_SHRINK_SECONDS;
            mFSShrink = target > mFSShrink ? llmin(target, mFSShrink + step) : llmax(target, mFSShrink - step);
        }
        if (mFSPortrait && start_segment < (S32)mTextSegments.size())
        {
            mFSFullWidth = mWidth;
            mFSFullHeight = mHeight;
            const FSPillFont first_font(mTextSegments[start_segment].mFont, mFSScale);
            mFSSoloSize = 1.5f * (first_font.lineHeight(mFSScale) + FS_PILL_PAD_TOP + FS_PILL_PAD_BOTTOM);
            const F32 shrink = fs_pill_ease(mFSShrink);
            mWidth = lerp(mFSFullWidth, mFSSoloSize, shrink);
            mHeight = lerp(mFSFullHeight, mFSSoloSize, shrink);
        }
        else
        {
            mFSShrink = 0.f;
        }
        mWidth *= mFSScale;
        mHeight *= mFSScale;
        return true;
    }
    mFSPortrait = false;
    mFSShrink = 0.f;
    mFSScale = 1.f;
    return false;
}

// LLHUDNameTag::updateAll: Pill style name tags: ask for the next profile picture
void fsNameTagPortraitsIdle()
{
    if (fs_pill_style() && fs_pill_pictures())
    {
        FSNameTagPortraits::instance().idle();
    }
}
