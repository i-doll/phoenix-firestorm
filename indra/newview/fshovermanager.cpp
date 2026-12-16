/**
 * @file fshovermanager.cpp
 * @brief Hover height per outfit and while sitting, over the general hover height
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
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

#include "llviewerprecompiledheaders.h"

#include "fshovermanager.h"

#include "llappearancemgr.h"
#include "llcallbacklist.h"
#include "llcheckboxctrl.h"
#include "llfloater.h"
#include "llinventorymodel.h"
#include "lloutfitobserver.h"
#include "lltextbox.h"
#include "llviewercontrol.h"
#include "llvoavatarself.h"

namespace
{
    constexpr char HOVER_IN_USE[] = "AvatarHoverOffsetZ";
    constexpr char HOVER_GENERAL[] = "FSHoverGeneralOffsetZ";
    constexpr char HOVER_OUTFITS[] = "FSHoverOutfitOffsets";
    constexpr char HOVER_SIT_SEPARATE[] = "FSHoverSitSeparate";
    constexpr char HOVER_SITTING[] = "FSHoverSitOffsetZ";
    constexpr char HOVER_MIGRATED[] = "FSHoverMigrated";
}

FSHoverManager::FSHoverManager()
{
}

FSHoverManager::~FSHoverManager()
{
    gIdleCallbacks.deleteFunction(onIdle, this);
}

void FSHoverManager::initSingleton()
{
    // The hover in use until now was the only one: it becomes the general hover
    if (!gSavedPerAccountSettings.getBOOL(HOVER_MIGRATED))
    {
        gSavedPerAccountSettings.setF32(HOVER_GENERAL, gSavedPerAccountSettings.getF32(HOVER_IN_USE));
        gSavedPerAccountSettings.setBOOL(HOVER_MIGRATED, true);
    }

    // The settings and the outfit observer outlive this singleton: the callbacks look it up instead of holding it
    gSavedPerAccountSettings.getControl(HOVER_IN_USE)->getSignal()->connect([](LLControlVariable*, const LLSD& value, const LLSD&)
    {
        if (instanceExists())
        {
            instance().onHoverChanged(value);
        }
    });
    gSavedPerAccountSettings.getControl(HOVER_SIT_SEPARATE)->getSignal()->connect([](LLControlVariable*, const LLSD&, const LLSD&)
    {
        if (instanceExists())
        {
            instance().apply();
            instance().refreshFloater();
        }
    });

    LLOutfitObserver& outfits = LLOutfitObserver::instance();
    outfits.addBOFReplacedCallback([]() { if (instanceExists()) { instance().mOutfitDirty = true; } });
    outfits.addBOFChangedCallback([]() { if (instanceExists()) { instance().mOutfitDirty = true; } });

    gIdleCallbacks.addFunction(onIdle, this);
}

// static
void FSHoverManager::onIdle(void* user_data)
{
    FSHoverManager* self = static_cast<FSHoverManager*>(user_data);
    if (!isAgentAvatarValid())
    {
        return;
    }

    // The first time: the hover in use was saved at logout, maybe for another state (sitting, another outfit)
    bool changed = !self->mStarted;
    self->mStarted = true;
    changed |= self->refreshState();

    // A change made before the outfit was known is kept now, for the state it is worn in
    if (self->mHasPendingHover && !self->mOutfitDirty)
    {
        self->mHasPendingHover = false;
        self->storeHover(self->mPendingHover);
        self->apply();
        self->refreshFloater();
    }
    else if (changed)
    {
        self->apply();
        self->refreshFloater();
    }
}

bool FSHoverManager::refreshState()
{
    bool changed = false;
    const bool sitting = isAgentAvatarValid() && gAgentAvatarp->isSitting();
    if (sitting != mSitting)
    {
        mSitting = sitting;
        changed = true;
    }
    if (mOutfitDirty && gInventory.isInventoryUsable())
    {
        mOutfitDirty = false;
        const LLUUID outfit_id = LLAppearanceMgr::instance().getBaseOutfitUUID();
        if (outfit_id != mOutfitID)
        {
            mOutfitID = outfit_id;
            changed = true;
        }
    }
    return changed;
}

FSHoverManager::ESlot FSHoverManager::currentSlot() const
{
    if (mSitting && gSavedPerAccountSettings.getBOOL(HOVER_SIT_SEPARATE))
    {
        return ESlot::SITTING;
    }
    if (mOutfitID.notNull() && gSavedPerAccountSettings.getLLSD(HOVER_OUTFITS).has(mOutfitID.asString()))
    {
        return ESlot::OUTFIT;
    }
    return ESlot::GENERAL;
}

F32 FSHoverManager::slotValue(ESlot slot) const
{
    switch (slot)
    {
        case ESlot::SITTING:
            return gSavedPerAccountSettings.getF32(HOVER_SITTING);
        case ESlot::OUTFIT:
            return (F32)gSavedPerAccountSettings.getLLSD(HOVER_OUTFITS)[mOutfitID.asString()].asReal();
        case ESlot::GENERAL:
        default:
            return gSavedPerAccountSettings.getF32(HOVER_GENERAL);
    }
}

void FSHoverManager::apply()
{
    const F32 target = llclamp(slotValue(currentSlot()), MIN_HOVER_Z, MAX_HOVER_Z);
    if (gSavedPerAccountSettings.getF32(HOVER_IN_USE) == target)
    {
        return;
    }
    mApplying = true;
    gSavedPerAccountSettings.setF32(HOVER_IN_USE, target);
    mApplying = false;
}

void FSHoverManager::onHoverChanged(const LLSD& value)
{
    if (mApplying)
    {
        return;
    }
    // A change by the user (or RLVa): kept for the state it was made in, which may be newer than the last idle's
    // (sat down, or changed outfit, this frame)
    const F32 hover = (F32)value.asReal();
    const bool state_changed = refreshState();
    if (mOutfitDirty)
    {
        // the outfit isn't known yet (inventory still loading): kept once it is
        mPendingHover = hover;
        mHasPendingHover = true;
        return;
    }
    mHasPendingHover = false;
    storeHover(hover);
    if (state_changed)
    {
        refreshFloater();
    }
}

void FSHoverManager::storeHover(F32 hover)
{
    switch (currentSlot())
    {
        case ESlot::SITTING:
            gSavedPerAccountSettings.setF32(HOVER_SITTING, hover);
            break;
        case ESlot::OUTFIT:
        {
            LLSD outfits = gSavedPerAccountSettings.getLLSD(HOVER_OUTFITS);
            outfits[mOutfitID.asString()] = hover;
            gSavedPerAccountSettings.setLLSD(HOVER_OUTFITS, outfits);
            break;
        }
        case ESlot::GENERAL:
        default:
            gSavedPerAccountSettings.setF32(HOVER_GENERAL, hover);
            break;
    }
}

void FSHoverManager::onRememberForOutfit(bool remember)
{
    if (mOutfitID.isNull())
    {
        return;
    }
    LLSD outfits = gSavedPerAccountSettings.getLLSD(HOVER_OUTFITS);
    if (!outfits.isMap())
    {
        outfits = LLSD::emptyMap();
    }
    if (remember)
    {
        // the outfit starts from the hover it is worn with now
        outfits[mOutfitID.asString()] = gSavedPerAccountSettings.getF32(HOVER_IN_USE);
    }
    else
    {
        outfits.erase(mOutfitID.asString());
    }
    gSavedPerAccountSettings.setLLSD(HOVER_OUTFITS, outfits);
    apply();
    refreshFloater();
}

void FSHoverManager::attachFloater(LLFloater* floater)
{
    mFloater = floater->getHandle();
    if (LLCheckBoxCtrl* check = floater->findChild<LLCheckBoxCtrl>("FSHoverOutfitCheck"))
    {
        check->setCommitCallback([this](LLUICtrl* ctrl, const LLSD&) { onRememberForOutfit(ctrl->getValue().asBoolean()); });
    }
    refreshFloater();
}

void FSHoverManager::refreshFloater()
{
    LLFloater* floater = mFloater.get();
    if (!floater)
    {
        return;
    }

    std::string outfit_name;
    if (mOutfitID.notNull())
    {
        LLAppearanceMgr::instance().getBaseOutfitName(outfit_name);
    }
    LLStringUtil::format_map_t args;
    args["[NAME]"] = outfit_name;

    if (LLCheckBoxCtrl* check = floater->findChild<LLCheckBoxCtrl>("FSHoverOutfitCheck"))
    {
        check->setEnabled(mOutfitID.notNull());
        check->setValue(mOutfitID.notNull() && gSavedPerAccountSettings.getLLSD(HOVER_OUTFITS).has(mOutfitID.asString()));
        check->setToolTip(mOutfitID.notNull() ? floater->getString("outfit_tooltip", args) : floater->getString("no_outfit_tooltip"));
    }
    if (LLTextBox* editing = floater->findChild<LLTextBox>("FSHoverEditingText"))
    {
        switch (currentSlot())
        {
            case ESlot::SITTING:
                editing->setText(floater->getString("editing_sitting"));
                break;
            case ESlot::OUTFIT:
                editing->setText(floater->getString("editing_outfit", args));
                break;
            case ESlot::GENERAL:
            default:
                editing->setText(floater->getString("editing_general"));
                break;
        }
    }
}
