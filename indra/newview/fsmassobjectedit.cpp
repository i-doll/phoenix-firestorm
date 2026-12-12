/**
 * @file fsmassobjectedit.cpp
 * @brief Region-wide multi-object task inventory editor.
 */

#include "llviewerprecompiledheaders.h"

#include "fsmassobjectedit.h"

#include "fscommon.h"
#include "llagent.h"
#include "llagentcamera.h"
#include "llassetstorage.h"
#include "llavatarnamecache.h"
#include "llbutton.h"
#include "llcachename.h"
#include "llcallbacklist.h"
#include "llcoros.h"
#include "lleventcoro.h"
#include "llevents.h"
#include "llinventorydefines.h"
#include "llinventorymodel.h"
#include "lllineeditor.h"
#include "llmenugl.h"
#include "message.h"
#include "llnotificationsutil.h"
#include "llprogressbar.h"
#include "llscrolllistctrl.h"
#include "llselectmgr.h"
#include "lltextbox.h"
#include "lltooldraganddrop.h"
#include "llviewerinventory.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerregion.h"
#include "llviewerassetupload.h"
#include "llviewercontrol.h"
#include "llvoinventorylistener.h"
#include "llviewermenu.h"
#include "lluicolortable.h"
#include "lluictrlfactory.h"
#include "roles_constants.h"

#include <algorithm>
#include <memory>
#include <set>

namespace
{
    constexpr F32 INVENTORY_TIMEOUT = 20.f;
    constexpr F32 TARGET_LIST_UPDATE_BUDGET = 0.003f;
    constexpr F32 FILTER_REFRESH_DELAY = 0.25f;
    constexpr F32 NAME_LIST_REFRESH_DELAY = 0.5f;

    std::string avatarSearchTerms(const LLAvatarName& av_name)
    {
        return av_name.getCompleteName() + " " + av_name.getDisplayName(true) + " " +
            av_name.getAccountName() + " " + av_name.getLegacyName() + " " +
            av_name.getUserName();
    }

    bool matchesCountFilter(S32 count, std::string filter)
    {
        LLStringUtil::trim(filter);
        if (filter.empty()) return true;

        const auto parse = [](const std::string& value, S32& result)
        {
            return LLStringUtil::convertToS32(value, result);
        };
        S32 value = 0;
        if (filter.compare(0, 2, ">=") == 0) return parse(filter.substr(2), value) && count >= value;
        if (filter.compare(0, 2, "<=") == 0) return parse(filter.substr(2), value) && count <= value;
        if (filter.compare(0, 1, ">") == 0) return parse(filter.substr(1), value) && count > value;
        if (filter.compare(0, 1, "<") == 0) return parse(filter.substr(1), value) && count < value;
        if (filter.compare(0, 1, "=") == 0) return parse(filter.substr(1), value) && count == value;

        const size_t dash = filter.find('-', 1);
        if (dash != std::string::npos)
        {
            S32 minimum = 0;
            S32 maximum = 0;
            return parse(filter.substr(0, dash), minimum) &&
                parse(filter.substr(dash + 1), maximum) &&
                count >= minimum && count <= maximum;
        }
        return parse(filter, value) && count >= value;
    }

    class InventoryFetcher final : public LLVOInventoryListener
    {
    public:
        InventoryFetcher(LLEventPump& pump, LLViewerObject* object) : mPump(pump)
        {
            registerVOInventoryListener(object, nullptr);
        }

        void fetch() { requestVOInventory(); }
        const LLInventoryObject::object_list_t& inventory() const { return mInventory; }

        void inventoryChanged(LLViewerObject*, LLInventoryObject::object_list_t* inventory,
            S32, void*) override
        {
            mInventory.clear();
            if (inventory)
            {
                mInventory.assign(inventory->begin(), inventory->end());
            }
            mPump.post(LLSDMap("inventory", true));
        }

    private:
        LLEventPump& mPump;
        LLInventoryObject::object_list_t mInventory;
    };

    class ExistingScriptAssetUpload final : public LLScriptAssetUpload
    {
    public:
        ExistingScriptAssetUpload(const LLUUID& task_id, const LLUUID& item_id,
            const LLUUID& asset_id, const std::string& target, taskUploadFinish_f finish,
            uploadFailed_f failed) :
            LLScriptAssetUpload(task_id, item_id, target, false, LLUUID::null,
                std::string(), finish, failed)
        {
            setAssetId(asset_id);
        }

        LLSD prepareUpload() override { return LLSDMap("success", true); }
    };

    void assetFetched(const LLUUID& asset_id, LLAssetType::EType, void* userdata,
        S32 status, LLExtStat)
    {
        std::unique_ptr<std::string> pump_name(static_cast<std::string*>(userdata));
        LLEventPumps::instance().post(*pump_name,
            LLSDMap("asset_id", asset_id)("status", status));
    }

    // <FS:Trish> Each request waits on a mail drop of its own: on one shared by every wait, a reply that came after
    // its wait timed out stayed queued and woke the next wait at once (an empty inventory taken as fetched, the wrong
    // item taken as the one just added)
    std::string ownPumpName(const char* prefix)
    {
        return std::string(prefix) + LLUUID::generateNewID().asString();
    }
    // </FS:Trish>

    bool fetchScriptAsset(LLViewerObject* object, LLViewerInventoryItem* item)
    {
        if (!object || !item || !gAssetStorage)
        {
            return false;
        }
        LLEventMailDrop pump(ownPumpName("FSMassEditAsset-"), true);
        std::string* pump_name = new std::string(pump.getName());
        gAssetStorage->getInvItemAsset(LLHost(), gAgent.getID(), gAgent.getSessionID(),
            item->getPermissions().getOwner(), object->getID(), item->getUUID(),
            item->getAssetUUID(), item->getType(), &assetFetched, pump_name, true);
        LLSD result = llcoro::suspendUntilEventOnWithTimeout(pump, INVENTORY_TIMEOUT,
            LLSDMap("timeout", true));
        if (result.has("timeout") || result["status"].asInteger() != LL_ERR_NOERR ||
            result["asset_id"].asUUID().isNull())
        {
            return false;
        }
        item->setAssetUUID(result["asset_id"].asUUID());
        return true;
    }

    void uploadSucceeded(const std::string& pump_name, const LLSD& result)
    {
        LLEventPumps::instance().post(pump_name, result);
    }

    bool uploadFailed(const std::string& pump_name, LLSD result, const std::string& reason)
    {
        result["compiled"] = false;
        result["reason"] = reason;
        LLEventPumps::instance().post(pump_name, result);
        return true;
    }

    bool compileScript(LLViewerObject* object, LLViewerInventoryItem* item,
        const std::string& target, LLSD& result)
    {
        if (!object || !object->getRegion() || !item || item->getAssetUUID().isNull())
        {
            return false;
        }
        const std::string url = object->getRegion()->getCapability("UpdateScriptTask");
        if (url.empty())
        {
            return false;
        }
        LLEventMailDrop pump(ownPumpName("FSMassEditCompile-"), true);
        LLResourceUploadInfo::ptr_t upload = std::make_shared<ExistingScriptAssetUpload>(
            object->getID(), item->getUUID(), item->getAssetUUID(), target,
            boost::bind(&uploadSucceeded, pump.getName(), _4),
            boost::bind(&uploadFailed, pump.getName(), _3, _4));
        LLViewerAssetUpload::EnqueueInventoryUpload(url, upload);
        result = llcoro::suspendUntilEventOnWithTimeout(pump, INVENTORY_TIMEOUT,
            LLSDMap("timeout", true));
        return !result.has("timeout") && result["compiled"].asBoolean() &&
            result["new_asset"].asUUID().notNull();
    }

    void setScriptRunning(LLViewerObject* object, const LLUUID& item_id, bool running)
    {
        if (!object || !object->getRegion()) return;
        LLMessageSystem* msg = gMessageSystem;
        msg->newMessageFast(_PREHASH_SetScriptRunning);
        msg->nextBlockFast(_PREHASH_AgentData);
        msg->addUUIDFast(_PREHASH_AgentID, gAgent.getID());
        msg->addUUIDFast(_PREHASH_SessionID, gAgent.getSessionID());
        msg->nextBlockFast(_PREHASH_Script);
        msg->addUUIDFast(_PREHASH_ObjectID, object->getID());
        msg->addUUIDFast(_PREHASH_ItemID, item_id);
        msg->addBOOLFast(_PREHASH_Running, running);
        msg->sendReliable(object->getRegion()->getHost());
    }

    bool fetchInventory(LLViewerObject* object,
        LLInventoryObject::object_list_t& inventory, bool force_server = false)
    {
        if (!object)
        {
            return false;
        }
        if (force_server)
        {
            object->dirtyInventory();
        }

        LLEventMailDrop pump(ownPumpName("FSMassEditInventory-"), true);
        std::shared_ptr<InventoryFetcher> fetcher = std::make_shared<InventoryFetcher>(pump, object);
        fetcher->fetch();
        LLSD result = llcoro::suspendUntilEventOnWithTimeout(pump, INVENTORY_TIMEOUT,
            LLSDMap("timeout", true));
        if (result.has("timeout"))
        {
            return false;
        }
        inventory.assign(fetcher->inventory().begin(), fetcher->inventory().end());
        return true;
    }

    LLPointer<LLViewerInventoryItem> findNewItem(
        const LLInventoryObject::object_list_t& before,
        const LLInventoryObject::object_list_t& after,
        LLAssetType::EType type)
    {
        std::set<LLUUID> ids;
        for (const LLPointer<LLInventoryObject>& item : before)
        {
            ids.insert(item->getUUID());
        }
        for (const LLPointer<LLInventoryObject>& object : after)
        {
            LLViewerInventoryItem* item = dynamic_cast<LLViewerInventoryItem*>(object.get());
            if (item && item->getType() == type && ids.find(item->getUUID()) == ids.end())
            {
                return item;
            }
        }
        return nullptr;
    }

    LLPointer<LLViewerInventoryItem> copyTaskItemToAgent(LLViewerObject* source,
        const LLViewerInventoryItem* source_item)
    {
        if (!source || !source_item)
        {
            return nullptr;
        }

        LLUUID folder_id = gInventory.findCategoryUUIDForType(
            LLFolderType::assetTypeToFolderType(source_item->getType()));
        if (folder_id.isNull())
        {
            folder_id = gInventory.getRootFolderID();
        }

        std::set<LLUUID> before;
        LLInventoryModel::cat_array_t* categories = nullptr;
        LLInventoryModel::item_array_t* items = nullptr;
        gInventory.getDirectDescendentsOf(folder_id, categories, items);
        if (items)
        {
            for (const LLPointer<LLViewerInventoryItem>& item : *items)
            {
                before.insert(item->getUUID());
            }
        }

        source->moveInventory(folder_id, source_item->getUUID());
        for (F32 elapsed = 0.f; elapsed < INVENTORY_TIMEOUT; elapsed += 0.25f)
        {
            llcoro::suspendUntilTimeout(0.25f);
            categories = nullptr;
            items = nullptr;
            gInventory.getDirectDescendentsOf(folder_id, categories, items);
            if (!items)
            {
                continue;
            }
            for (const LLPointer<LLViewerInventoryItem>& item : *items)
            {
                if (before.find(item->getUUID()) == before.end() &&
                    item->getType() == source_item->getType() &&
                    item->getName() == source_item->getName() && item->isFinished())
                {
                    return item;
                }
            }
        }
        return nullptr;
    }

    std::string contentKey(const std::string& name, LLAssetType::EType type)
    {
        return llformat("%d|", static_cast<S32>(type)) + name;
    }

    std::string assetTypeName(LLAssetType::EType type)
    {
        std::string name = LLAssetType::lookupHumanReadable(type);
        return name.empty() ? LLAssetType::lookup(type) : name;
    }
}

FSMassObjectEdit::FSMassObjectEdit(const LLSD& key) : LLFloater(key)
{
}

FSMassObjectEdit::~FSMassObjectEdit()
{
    gIdleCallbacks.deleteFunction(onIdle, this);
    for (const auto& connection : mNameCacheConnections)
    {
        connection.second.disconnect();
    }
    if (LLContextMenu* menu = mContextMenuHandle.get())
    {
        menu->die();
    }
}

bool FSMassObjectEdit::postBuild()
{
    mNameFilter = getChild<LLLineEditor>("name_filter");
    mCreatorFilter = getChild<LLLineEditor>("creator_filter");
    mOwnerFilter = getChild<LLLineEditor>("owner_filter");
    mContentNameFilter = getChild<LLLineEditor>("content_name_filter");
    mContentTypeFilter = getChild<LLLineEditor>("content_type_filter");
    mContentCountFilter = getChild<LLLineEditor>("content_count_filter");
    mTargetList = getChild<LLScrollListCtrl>("target_list");
    mSourceList = getChild<LLScrollListCtrl>("source_list");
    mTargetContentsList = getChild<LLScrollListCtrl>("target_contents_list");
    mOccurrenceList = getChild<LLScrollListCtrl>("occurrence_list");
    mSourceLabel = getChild<LLTextBox>("source_label");
    mTargetContentsLabel = getChild<LLTextBox>("target_contents_label");
    mOccurrenceLabel = getChild<LLTextBox>("occurrence_label");
    mOperationScopeLabel = getChild<LLTextBox>("operation_scope_label");
    mStatusText = getChild<LLTextBox>("status_text");
    mProgressBar = getChild<LLProgressBar>("scan_progress");
    mAddButton = getChild<LLButton>("add_btn");
    mReplaceButton = getChild<LLButton>("replace_btn");
    mDeleteButton = getChild<LLButton>("delete_btn");
    mRefreshOccurrencesButton = getChild<LLButton>("refresh_occurrences_btn");

    getChild<LLButton>("refresh_btn")->setCommitCallback(
        boost::bind(&FSMassObjectEdit::refreshObjects, this));
    getChild<LLButton>("use_source_btn")->setCommitCallback(
        boost::bind(&FSMassObjectEdit::useSelectedSource, this));
    getChild<LLButton>("scan_contents_btn")->setCommitCallback(
        boost::bind(&FSMassObjectEdit::scanTargetContents, this));
    mRefreshOccurrencesButton->setCommitCallback(
        boost::bind(&FSMassObjectEdit::refreshOccurrenceInventories, this));
    getChild<LLButton>("select_all_targets_btn")->setCommitCallback(
        boost::bind(&FSMassObjectEdit::selectAllTargets, this));
    getChild<LLButton>("clear_targets_btn")->setCommitCallback(
        boost::bind(&FSMassObjectEdit::clearTargetSelection, this));
    mAddButton->setCommitCallback(boost::bind(&FSMassObjectEdit::beginOperation, this, Operation::ADD));
    mReplaceButton->setCommitCallback(boost::bind(&FSMassObjectEdit::beginOperation, this, Operation::REPLACE));
    mDeleteButton->setCommitCallback(boost::bind(&FSMassObjectEdit::beginOperation, this, Operation::DELETE_ITEMS));
    mTargetList->setCommitCallback(boost::bind(&FSMassObjectEdit::updateButtons, this));
    mSourceList->setCommitCallback(boost::bind(&FSMassObjectEdit::updateButtons, this));
    mTargetContentsList->setCommitCallback(boost::bind(&FSMassObjectEdit::refreshOccurrenceList, this));
    mOccurrenceList->setCommitCallback(boost::bind(&FSMassObjectEdit::updateButtons, this));
    mNameFilter->setKeystrokeCallback(
        boost::bind(&FSMassObjectEdit::requestTargetListRebuild, this), nullptr);
    mCreatorFilter->setKeystrokeCallback(
        boost::bind(&FSMassObjectEdit::requestTargetListRebuild, this), nullptr);
    mOwnerFilter->setKeystrokeCallback(
        boost::bind(&FSMassObjectEdit::requestTargetListRebuild, this), nullptr);
    mContentNameFilter->setKeystrokeCallback(
        boost::bind(&FSMassObjectEdit::requestTargetContentsListRefresh, this), nullptr);
    mContentTypeFilter->setKeystrokeCallback(
        boost::bind(&FSMassObjectEdit::requestTargetContentsListRefresh, this), nullptr);
    mContentCountFilter->setKeystrokeCallback(
        boost::bind(&FSMassObjectEdit::requestTargetContentsListRefresh, this), nullptr);
    mTargetList->setRightMouseDownCallback(boost::bind(
        &FSMassObjectEdit::onObjectListRightClick, this, _1, _2, _3, _4, mTargetList));
    mOccurrenceList->setRightMouseDownCallback(boost::bind(
        &FSMassObjectEdit::onObjectListRightClick, this, _1, _2, _3, _4, mOccurrenceList));
    mTargetContentsList->sortByColumn("name", true);
    mTargetContentsList->setAlternateSort();
    mTargetList->sortByColumn("name", true);
    mOccurrenceList->sortByColumn("name", true);
    mProgressBar->setValue(0.0);

    // <FS:Trish> The region scan reports back through these
    mScanner.onReady = [this]() { refreshObjects(); };
    mScanner.onObjectReceived = [this](const LLUUID& id)
    {
        mTargetRebuildIDs.push_back(id);
        gIdleCallbacks.addFunction(onIdle, this);
    };
    mScanner.onScanFinished = [this]() { finishObjectScan(); };
    mScanner.onStatus = [this](const std::string& status) { setStatus(status); };
    mScanner.onStateChanged = [this]() { updateButtons(); };
    mScanner.isReconcilePaused = [this]() { return mBusy; }; // no late-object pass while prims change
    // </FS:Trish>

    updateButtons();
    return LLFloater::postBuild();
}

void FSMassObjectEdit::draw()
{
    LLFloater::draw();

    if (LLViewerObject* object = gObjectList.findObject(mBeaconObjectID))
    {
        static LLCachedControl<S32> beacon_line_width(gSavedSettings, "DebugBeaconLineWidth");
        static LLUIColor beacon_color = LLUIColorTable::getInstance()->getColor("AreaSearchBeaconColor");
        static LLUIColor beacon_text_color = LLUIColorTable::getInstance()->getColor("PathfindingDefaultBeaconTextColor");
        const auto found = mObjects.find(mBeaconObjectID);
        const std::string name = found != mObjects.end() ? found->second.name : "Mass edit target";
        gObjectList.addDebugBeacon(object->getPositionAgent(), name,
            beacon_color, beacon_text_color, beacon_line_width);
    }
}

void FSMassObjectEdit::onOpen(const LLSD&)
{
    // <FS:Trish> 360 interest list, waiting for it and region changes: FSRegionObjectScanner
    mScanner.open();
    updateButtons();
}

void FSMassObjectEdit::onClose(bool app_quitting)
{
    mScanner.close(app_quitting);
    LLFloater::onClose(app_quitting);
}

void FSMassObjectEdit::setStatus(const std::string& status)
{
    if (mStatusText)
    {
        mStatusText->setText(status);
    }
}

void FSMassObjectEdit::updateButtons()
{
    const uuid_vec_t operation_targets = getOperationTargets();
    const bool targets = !operation_targets.empty();
    const bool source = mSourceList && !mSourceList->getAllSelected().empty();
    const bool contents = mTargetContentsList && !mTargetContentsList->getAllSelected().empty();
    const bool ready = !mBusy && !mScanner.isScanning() && !mScanner.isWaiting() && !mTargetRebuildPending &&
        !mTargetFilterRefreshPending && !mContentFilterRefreshPending &&
        !mTargetContentsRebuildPending && !mOccurrenceRebuildPending;
    getChild<LLButton>("refresh_btn")->setEnabled(ready);
    getChild<LLButton>("select_all_targets_btn")->setEnabled(ready &&
        mTargetList && mTargetList->getItemCount() > 0);
    getChild<LLButton>("clear_targets_btn")->setEnabled(ready &&
        mTargetList && !mTargetList->getAllSelected().empty());
    getChild<LLButton>("scan_contents_btn")->setEnabled(ready &&
        mTargetList && !mTargetList->getAllSelected().empty());
    mAddButton->setEnabled(ready && targets && source);
    mReplaceButton->setEnabled(ready && targets && source);
    mDeleteButton->setEnabled(ready && targets && contents);
    mRefreshOccurrencesButton->setEnabled(ready && mOccurrenceList &&
        mOccurrenceList->getItemCount() > 0);
    if (mOperationScopeLabel)
    {
        std::string scope = "selected target prims";
        if (mOccurrenceList && !mOccurrenceList->getAllSelected().empty())
        {
            scope = "selected occurrences";
        }
        mOperationScopeLabel->setText(llformat("Operation scope: %d %s",
            static_cast<S32>(operation_targets.size()), scope.c_str()));
    }
}

void FSMassObjectEdit::refreshObjects()
{
    if (mBusy || mScanner.isScanning() || mScanner.isWaiting() || mTargetRebuildPending)
    {
        return;
    }
    LLViewerRegion* region = gAgent.getRegion();
    if (!region)
    {
        return;
    }

    mTargetContentKeys.clear();
    mTargetContentsRebuildPending = false;
    mTargetContentsRebuildClearing = false;
    mTargetContentsRebuildDirty = false;
    mTargetContentsRebuildKeys.clear();
    mTargetContentsRebuildSelection.clear();
    mOccurrenceRebuildPending = false;
    mOccurrenceRebuildClearing = false;
    mOccurrenceRebuildDirty = false;
    mOccurrenceRebuildIDs.clear();
    mOccurrenceRebuildSelection.clear();
    refreshTargetContentsList();
    refreshOccurrenceList();
    mOccurrenceLabel->setText(LLStringExplicit("4. Select content to see where it exists"));
    mProgressBar->setValue(0.0);
    mCreatorRefreshPending = false;
    gIdleCallbacks.deleteFunction(onIdle, this);
    for (const auto& connection : mNameCacheConnections)
    {
        connection.second.disconnect();
    }
    mNameCacheConnections.clear();
    mObjects.clear();
    mCreatorObjectIDs.clear();
    mOwnerObjectIDs.clear();

    // Clear the previous scan over multiple frames, then append each prim as
    // its properties arrive so discovery is visible instead of appearing
    // frozen until the entire region has replied.
    mTargetRebuildSelection.clear();
    for (LLScrollListItem* row : mTargetList->getAllSelected())
    {
        mTargetRebuildSelection.insert(row->getValue().asUUID());
    }
    mTargetRebuildIDs.clear();
    mTargetRebuildIndex = 0;
    mTargetRebuildEditableCount = 0;
    mTargetRebuildClearing = mTargetList->getItemCount() > 0;
    mTargetRebuildPending = true;

    // <FS:Trish> FSRegionObjectScanner sends the property requests and calls finishObjectScan()
    gIdleCallbacks.addFunction(onIdle, this);
    mScanner.refresh();
    updateButtons();
}

void FSMassObjectEdit::onIdle(void* userdata)
{
    FSMassObjectEdit* self = static_cast<FSMassObjectEdit*>(userdata);
    if (!self)
    {
        return;
    }
    if (self->mTargetRebuildPending)
    {
        self->processTargetListRebuild();
    }
    if (self->mTargetContentsRebuildPending)
    {
        self->processTargetContentsListRebuild();
    }
    if (self->mOccurrenceRebuildPending)
    {
        self->processOccurrenceListRebuild();
    }
    if (self->mTargetFilterRefreshPending && !self->mTargetRebuildPending &&
        self->mTargetFilterRefreshTimer.getElapsedTimeF32() >= FILTER_REFRESH_DELAY)
    {
        self->mTargetFilterRefreshPending = false;
        self->rebuildTargetList();
    }
    if (self->mContentFilterRefreshPending && !self->mTargetContentsRebuildPending &&
        self->mContentFilterRefreshTimer.getElapsedTimeF32() >= FILTER_REFRESH_DELAY)
    {
        self->mContentFilterRefreshPending = false;
        self->refreshTargetContentsList();
    }
    if (self->mCreatorRefreshPending && !self->mTargetRebuildPending &&
        self->mCreatorRefreshTimer.getElapsedTimeF32() >= NAME_LIST_REFRESH_DELAY)
    {
        self->mCreatorRefreshPending = false;
        self->rebuildTargetList();
    }
    if (!self->mScanner.isScanning() && !self->mCreatorRefreshPending &&
        !self->mTargetFilterRefreshPending && !self->mContentFilterRefreshPending &&
        !self->mTargetRebuildPending && !self->mTargetContentsRebuildPending &&
        !self->mOccurrenceRebuildPending)
    {
        gIdleCallbacks.deleteFunction(onIdle, self);
    }
}

void FSMassObjectEdit::finishObjectScan()
{
    mCreatorObjectIDs.clear();
    mOwnerObjectIDs.clear();
    for (auto& entry : mObjects)
    {
        ObjectInfo& info = entry.second;
        if (!info.received || !gAgent.allowOperation(PERM_MODIFY, info.permissions,
            GP_OBJECT_MANIPULATE))
        {
            continue;
        }

        if (info.creator_id.notNull())
        {
            mCreatorObjectIDs[info.creator_id].push_back(info.id);
        }
        if (info.owner_id.notNull())
        {
            mOwnerObjectIDs[info.owner_id].push_back(info.id);
        }

        LLAvatarName avatar_name;
        if (LLAvatarNameCache::get(info.creator_id, &avatar_name))
        {
            info.creator_name = avatar_name.getCompleteName();
            info.creator_search_name = avatarSearchTerms(avatar_name);
        }
        else if (info.creator_id.notNull() &&
            mNameCacheConnections.find(info.creator_id) == mNameCacheConnections.end())
        {
            mNameCacheConnections.emplace(info.creator_id,
                LLAvatarNameCache::get(info.creator_id,
                    boost::bind(&FSMassObjectEdit::avatarNameCallback, this, _1, _2)));
        }

        if (info.group_owned)
        {
            bool is_group = false;
            if (!gCacheName->getIfThere(info.owner_id, info.owner_name, is_group) &&
                info.owner_id.notNull() &&
                mNameCacheConnections.find(info.owner_id) == mNameCacheConnections.end())
            {
                mNameCacheConnections.emplace(info.owner_id,
                    gCacheName->get(info.owner_id, true,
                        boost::bind(&FSMassObjectEdit::ownerNameCallback, this, _1, _2)));
            }
            else
            {
                info.owner_search_name = info.owner_name;
            }
        }
        else if (LLAvatarNameCache::get(info.owner_id, &avatar_name))
        {
            info.owner_name = avatar_name.getCompleteName();
            info.owner_search_name = avatarSearchTerms(avatar_name);
        }
        else if (info.owner_id.notNull() &&
            mNameCacheConnections.find(info.owner_id) == mNameCacheConnections.end())
        {
            mNameCacheConnections.emplace(info.owner_id,
                LLAvatarNameCache::get(info.owner_id,
                    boost::bind(&FSMassObjectEdit::avatarNameCallback, this, _1, _2)));
        }
    }
    rebuildTargetList();
}

void FSMassObjectEdit::rebuildTargetList()
{
    if (!mTargetList)
    {
        return;
    }

    if (!mTargetRebuildPending)
    {
        mTargetRebuildSelection.clear();
    }
    for (LLScrollListItem* row : mTargetList->getAllSelected())
    {
        mTargetRebuildSelection.insert(row->getValue().asUUID());
    }

    mTargetNameFilter = mNameFilter ? mNameFilter->getText() : std::string();
    mTargetCreatorFilter = mCreatorFilter ? mCreatorFilter->getText() : std::string();
    mTargetOwnerFilter = mOwnerFilter ? mOwnerFilter->getText() : std::string();
    LLStringUtil::trim(mTargetNameFilter);
    LLStringUtil::trim(mTargetCreatorFilter);
    LLStringUtil::trim(mTargetOwnerFilter);
    LLStringUtil::toLower(mTargetNameFilter);
    LLStringUtil::toLower(mTargetCreatorFilter);
    LLStringUtil::toLower(mTargetOwnerFilter);

    mTargetRebuildIDs.clear();
    mTargetRebuildIDs.reserve(mObjects.size());
    for (const auto& entry : mObjects)
    {
        mTargetRebuildIDs.push_back(entry.first);
    }
    mTargetRebuildIndex = 0;
    mTargetRebuildEditableCount = 0;
    mTargetRebuildClearing = mTargetList->getItemCount() > 0;
    mTargetRebuildPending = true;
    setStatus(llformat("Updating target list: 0/%d prims...",
        static_cast<S32>(mTargetRebuildIDs.size())));
    updateButtons();
    gIdleCallbacks.deleteFunction(onIdle, this);
    gIdleCallbacks.addFunction(onIdle, this);
}

void FSMassObjectEdit::requestTargetListRebuild()
{
    mTargetFilterRefreshPending = true;
    mTargetFilterRefreshTimer.reset();
    gIdleCallbacks.addFunction(onIdle, this);
    updateButtons();
}

void FSMassObjectEdit::processTargetListRebuild()
{
    LLFrameTimer budget;
    budget.reset();
    while (mTargetRebuildClearing && mTargetList->getItemCount() > 0 &&
        budget.getElapsedTimeF32() < TARGET_LIST_UPDATE_BUDGET)
    {
        mTargetList->deleteSingleItem(mTargetList->getItemCount() - 1);
    }
    if (mTargetRebuildClearing)
    {
        if (mTargetList->getItemCount() > 0)
        {
            return;
        }
        mTargetRebuildClearing = false;
        budget.reset();
    }

    while (mTargetRebuildIndex < mTargetRebuildIDs.size() &&
        budget.getElapsedTimeF32() < TARGET_LIST_UPDATE_BUDGET)
    {
        const LLUUID id = mTargetRebuildIDs[mTargetRebuildIndex++];
        const auto found = mObjects.find(id);
        if (found == mObjects.end())
        {
            continue;
        }
        const ObjectInfo& info = found->second;
        if (!info.received || !gAgent.allowOperation(PERM_MODIFY, info.permissions,
            GP_OBJECT_MANIPULATE))
        {
            continue;
        }
        ++mTargetRebuildEditableCount;

        std::string object_name = info.name;
        std::string creator = info.creator_name.empty() ?
            info.creator_id.asString() : info.creator_name;
        std::string owner = info.owner_name.empty() ?
            info.owner_id.asString() : info.owner_name;
        std::string creator_search = (info.creator_search_name.empty() ? creator :
            info.creator_search_name) + " " + info.creator_id.asString();
        std::string owner_search = (info.owner_search_name.empty() ? owner :
            info.owner_search_name) + " " + info.owner_id.asString();
        if (info.owner_id == gAgent.getID())
        {
            owner_search += " me";
        }
        LLStringUtil::toLower(object_name);
        LLStringUtil::toLower(creator_search);
        LLStringUtil::toLower(owner_search);
        if ((!mTargetNameFilter.empty() && object_name.find(mTargetNameFilter) == std::string::npos) ||
            (!mTargetCreatorFilter.empty() && creator_search.find(mTargetCreatorFilter) == std::string::npos) ||
            (!mTargetOwnerFilter.empty() && owner_search.find(mTargetOwnerFilter) == std::string::npos))
        {
            continue;
        }

        LLSD row;
        row["id"] = info.id;
        row["columns"][0]["column"] = "name";
        row["columns"][0]["value"] = info.name;
        row["columns"][1]["column"] = "creator";
        row["columns"][1]["value"] = creator;
        row["columns"][2]["column"] = "owner";
        row["columns"][2]["value"] = info.owner_id == gAgent.getID() ? "Me" :
            owner;
        LLScrollListItem* added = mTargetList->addElement(row, ADD_BOTTOM);
        if (added && mTargetRebuildSelection.find(info.id) != mTargetRebuildSelection.end())
        {
            added->setSelected(true);
        }
    }
    if (mTargetRebuildIndex < mTargetRebuildIDs.size())
    {
        setStatus(llformat("Updating target list: %d/%d prims...",
            static_cast<S32>(mTargetRebuildIndex),
            static_cast<S32>(mTargetRebuildIDs.size())));
        return;
    }

    if (mScanner.isScanning())
    {
        setStatus(llformat("Discovering target prims: %d/%d replies, %d editable shown...",
            static_cast<S32>(mObjects.size()) - mScanner.getPendingProperties(),
            static_cast<S32>(mObjects.size()), mTargetRebuildEditableCount));
        return;
    }

    mTargetRebuildPending = false;
    mTargetList->setNeedsSort();
    setStatus(llformat("Showing %d of %d editable prims.",
        mTargetList->getItemCount(), mTargetRebuildEditableCount));
    updateButtons();
}

void FSMassObjectEdit::avatarNameCallback(const LLUUID& id, const LLAvatarName& av_name)
{
    const std::string complete_name = av_name.getCompleteName();
    if (const auto creators = mCreatorObjectIDs.find(id); creators != mCreatorObjectIDs.end())
    {
        for (const LLUUID& object_id : creators->second)
        {
            if (auto object = mObjects.find(object_id); object != mObjects.end())
            {
                object->second.creator_name = complete_name;
                object->second.creator_search_name = avatarSearchTerms(av_name);
            }
        }
    }
    if (const auto owners = mOwnerObjectIDs.find(id); owners != mOwnerObjectIDs.end())
    {
        for (const LLUUID& object_id : owners->second)
        {
            if (auto object = mObjects.find(object_id);
                object != mObjects.end() && !object->second.group_owned)
            {
                object->second.owner_name = complete_name;
                object->second.owner_search_name = avatarSearchTerms(av_name);
            }
        }
    }
    if (auto found = mNameCacheConnections.find(id); found != mNameCacheConnections.end())
    {
        found->second.disconnect();
        mNameCacheConnections.erase(found);
    }
    if (!mCreatorRefreshPending)
    {
        mCreatorRefreshPending = true;
        gIdleCallbacks.addFunction(onIdle, this);
    }
    mCreatorRefreshTimer.reset();
}

void FSMassObjectEdit::ownerNameCallback(const LLUUID& id, const std::string& name)
{
    if (const auto owners = mOwnerObjectIDs.find(id); owners != mOwnerObjectIDs.end())
    {
        for (const LLUUID& object_id : owners->second)
        {
            if (auto object = mObjects.find(object_id);
                object != mObjects.end() && object->second.group_owned)
            {
                object->second.owner_name = name;
                object->second.owner_search_name = name;
            }
        }
    }
    if (auto found = mNameCacheConnections.find(id); found != mNameCacheConnections.end())
    {
        found->second.disconnect();
        mNameCacheConnections.erase(found);
    }
    if (!mCreatorRefreshPending)
    {
        mCreatorRefreshPending = true;
        gIdleCallbacks.addFunction(onIdle, this);
    }
    mCreatorRefreshTimer.reset();
}

uuid_vec_t FSMassObjectEdit::getSelectedTargets() const
{
    uuid_vec_t ids;
    for (LLScrollListItem* row : mTargetList->getAllSelected())
    {
        ids.push_back(row->getValue().asUUID());
    }
    return ids;
}

uuid_vec_t FSMassObjectEdit::getOperationTargets() const
{
    std::set<LLUUID> ids;
    if (mOccurrenceList)
    {
        for (LLScrollListItem* row : mOccurrenceList->getAllSelected())
        {
            ids.insert(row->getValue().asUUID());
        }
    }
    if (ids.empty())
    {
        const uuid_vec_t selected_targets = getSelectedTargets();
        ids.insert(selected_targets.begin(), selected_targets.end());
    }
    return uuid_vec_t(ids.begin(), ids.end());
}

void FSMassObjectEdit::useSelectedSource()
{
    LLViewerObject* object = LLSelectMgr::getInstance()->getSelection()->getFirstObject();
    if (!object || object->isAvatar() || object->isAttachment())
    {
        setStatus("Select one rezzed prim, then click Use Selected Prim as Source.");
        return;
    }
    mSourceObjectID = object->getID();
    const auto source_info = mObjects.find(mSourceObjectID);
    mSourceLabel->setText(source_info != mObjects.end() ?
        source_info->second.name : object->getID().asString());
    mSourceList->deleteAllItems();
    mSourceItems.clear();
    LLCoros::instance().launch("FSMassObjectEdit::fetchSourceInventory",
        boost::bind(&FSMassObjectEdit::fetchSourceInventoryCoro, this, mSourceObjectID, ++mSourceFetchGen));
}

void FSMassObjectEdit::fetchSourceInventoryCoro(LLUUID source_id, U32 generation)
{
    // <FS:Trish> The window can close during the wait (closing destroys it): nothing of it is touched after
    //LLUUID pump_id = LLUUID::generateNewID();
    //LLEventMailDrop pump("MassObjectSource-" + pump_id.asString(), true);
    LLHandle<LLFloater> handle = getHandle();
    LLViewerObject* object = gObjectList.findObject(source_id);
    LLInventoryObject::object_list_t inventory;
    //if (!fetchInventory(object, pump, inventory))
    const bool fetched = fetchInventory(object, inventory);
    // Closed, or another fetch started meanwhile (even for the same prim: both would add the rows)
    if (handle.isDead() || source_id != mSourceObjectID || generation != mSourceFetchGen)
    {
        return;
    }
    if (!fetched)
    // </FS:Trish>
    {
        setStatus("Could not retrieve source inventory.");
        return;
    }

    for (const LLPointer<LLInventoryObject>& inv_object : inventory)
    {
        LLViewerInventoryItem* item = dynamic_cast<LLViewerInventoryItem*>(inv_object.get());
        if (!item)
        {
            continue;
        }
        mSourceItems[item->getUUID()] = new LLViewerInventoryItem(item);
        LLSD row;
        row["id"] = item->getUUID();
        row["columns"][0]["column"] = "name";
        row["columns"][0]["value"] = item->getName();
        row["columns"][1]["column"] = "type";
        row["columns"][1]["value"] = assetTypeName(item->getType());
        row["columns"][2]["column"] = "permissions";
        row["columns"][2]["value"] = item->getPermissions().allowCopyBy(
            gAgent.getID(), gAgent.getGroupID()) ? "Yes" : "No";
        mSourceList->addElement(row, ADD_BOTTOM);
    }
    mSourceLabel->setText(llformat("%d source items", mSourceList->getItemCount()));
    setStatus("Source inventory loaded.");
    updateButtons();
}

void FSMassObjectEdit::scanTargetContents()
{
    const uuid_vec_t targets = getSelectedTargets();
    if (mBusy || mScanner.isScanning() || mTargetRebuildPending || targets.empty())
    {
        return;
    }
    mBusy = true;
    updateButtons();
    setStatus(llformat("Starting target-content scan for %d prims...",
        static_cast<S32>(targets.size())));
    LLCoros::instance().launch("FSMassObjectEdit::scanTargetContents",
        boost::bind(&FSMassObjectEdit::scanTargetContentsCoro, this, targets, false));
}

void FSMassObjectEdit::refreshOccurrenceInventories()
{
    uuid_vec_t targets;
    if (mOccurrenceList)
    {
        for (LLScrollListItem* row : mOccurrenceList->getAllData())
        {
            targets.push_back(row->getValue().asUUID());
        }
    }
    if (mBusy || targets.empty())
    {
        return;
    }

    mBusy = true;
    updateButtons();
    setStatus(llformat("Refreshing inventory for %d occurrence objects...",
        static_cast<S32>(targets.size())));
    LLCoros::instance().launch("FSMassObjectEdit::refreshOccurrenceInventories",
        boost::bind(&FSMassObjectEdit::scanTargetContentsCoro, this, targets, true));
}

void FSMassObjectEdit::scanTargetContentsCoro(uuid_vec_t targets, bool refresh_existing)
{
    if (!refresh_existing)
    {
        mTargetContentKeys.clear();
        mTargetContentsRebuildPending = false;
        mTargetContentsRebuildClearing = false;
        mTargetContentsRebuildDirty = false;
        mTargetContentsRebuildKeys.clear();
        refreshTargetContentsList();
    }
    mTargetScanTotal = static_cast<S32>(targets.size());
    mTargetScanProcessed = 0;
    mTargetScanSucceeded = 0;
    mTargetScanFailed = 0;
    mTargetContentRefreshTimer.reset();
    mProgressBar->setValue(0.0);
    if (!refresh_existing)
    {
        mOccurrenceRebuildPending = false;
        mOccurrenceRebuildClearing = false;
        mOccurrenceRebuildDirty = false;
        mOccurrenceRebuildIDs.clear();
        refreshOccurrenceList();
        mOccurrenceLabel->setText(LLStringExplicit("Objects containing the selected content"));
    }

    // <FS:Trish> Worker pool and retries: FSRegionObjectScanner::fetchContents. Its callbacks use this window, which
    // closing destroys: the scan stops with it (cancelled is checked before every callback)
    LLHandle<LLFloater> handle = getHandle();
    const FSRegionObjectScanner::ContentsResult result = FSRegionObjectScanner::fetchContents(targets,
        refresh_existing,
        [this, refresh_existing](const LLUUID& id, const LLInventoryObject::object_list_t& inventory)
        {
            if (refresh_existing)
            {
                removeTargetContents(id);
            }
            std::set<std::string> seen;
            for (const LLPointer<LLInventoryObject>& object : inventory)
            {
                LLViewerInventoryItem* item = dynamic_cast<LLViewerInventoryItem*>(object.get());
                if (!item)
                {
                    continue;
                }
                const std::string key = contentKey(item->getName(), item->getType());
                if (seen.insert(key).second)
                {
                    ContentKey& content = mTargetContentKeys[key];
                    content.name = item->getName();
                    content.type = item->getType();
                    content.targets.insert(id);
                    content.count = static_cast<S32>(content.targets.size());
                }
            }
        },
        [this](S32 processed, S32 total, S32 failed)
        {
            mTargetScanProcessed = processed;
            mTargetScanFailed = failed;
            mTargetScanSucceeded = processed - failed;
            updateTargetScanProgress();
        },
        [this](S32 count, S32 attempt, S32 max_attempts)
        {
            refreshTargetContentsList();
            setStatus(llformat("Retrying %d unavailable target inventories (attempt %d/%d)...",
                count, attempt, max_attempts));
        },
        [handle]() { return handle.isDead(); });
    if (handle.isDead())
    {
        return;
    }
    mTargetScanFailed = result.failed;
    mTargetScanSucceeded = result.succeeded;
    const S32 retries_used = result.retries_used;
    // </FS:Trish>

    refreshTargetContentsList();
    mProgressBar->setValue(100.0);
    mBusy = false;
    setStatus(llformat(refresh_existing ?
        "Refreshed %d of %d occurrence objects; %d unavailable after %d retries. Found %d unique contents." :
        "Scanned %d of %d targets; %d unavailable after %d retries. Found %d unique contents.",
        mTargetScanSucceeded, mTargetScanTotal, mTargetScanFailed,
        retries_used,
        static_cast<S32>(mTargetContentKeys.size())));
    updateButtons();
}
void FSMassObjectEdit::removeTargetContents(const LLUUID& target_id)
{
    for (auto iter = mTargetContentKeys.begin(); iter != mTargetContentKeys.end();)
    {
        ContentKey& content = iter->second;
        content.targets.erase(target_id);
        content.count = static_cast<S32>(content.targets.size());
        if (content.targets.empty())
        {
            iter = mTargetContentKeys.erase(iter);
        }
        else
        {
            ++iter;
        }
    }
}

void FSMassObjectEdit::refreshTargetContentsList()
{
    if (!mTargetContentsList)
    {
        return;
    }
    if (mTargetContentsRebuildPending)
    {
        mTargetContentsRebuildDirty = true;
        return;
    }

    mTargetContentsRebuildSelection.clear();
    for (LLScrollListItem* row : mTargetContentsList->getAllSelected())
    {
        mTargetContentsRebuildSelection.insert(row->getValue().asString());
    }
    std::string name_filter = mContentNameFilter ? mContentNameFilter->getText() : std::string();
    std::string type_filter = mContentTypeFilter ? mContentTypeFilter->getText() : std::string();
    std::string count_filter = mContentCountFilter ? mContentCountFilter->getText() : std::string();
    LLStringUtil::trim(name_filter);
    LLStringUtil::trim(type_filter);
    LLStringUtil::trim(count_filter);
    LLStringUtil::toLower(name_filter);
    LLStringUtil::toLower(type_filter);

    mTargetContentsRebuildKeys.clear();
    mTargetContentsRebuildKeys.reserve(mTargetContentKeys.size());
    for (const auto& entry : mTargetContentKeys)
    {
        const ContentKey& content = entry.second;
        std::string searchable_name = content.name;
        std::string type_name = assetTypeName(content.type);
        std::string searchable_type = type_name;
        LLStringUtil::toLower(searchable_name);
        LLStringUtil::toLower(searchable_type);
        if (!matchesCountFilter(content.count, count_filter) ||
            (!name_filter.empty() && searchable_name.find(name_filter) == std::string::npos) ||
            (!type_filter.empty() && searchable_type.find(type_filter) == std::string::npos))
        {
            continue;
        }
        mTargetContentsRebuildKeys.push_back(entry.first);
    }
    mTargetContentsRebuildIndex = 0;
    mTargetContentsRebuildClearing = mTargetContentsList->getItemCount() > 0;
    mTargetContentsRebuildPending = true;
    if (mTargetContentsLabel)
    {
        mTargetContentsLabel->setText(llformat("3. Review contents (updating 0/%d)",
            static_cast<S32>(mTargetContentsRebuildKeys.size())));
    }
    gIdleCallbacks.addFunction(onIdle, this);
    updateButtons();
}

void FSMassObjectEdit::requestTargetContentsListRefresh()
{
    mContentFilterRefreshPending = true;
    mContentFilterRefreshTimer.reset();
    gIdleCallbacks.addFunction(onIdle, this);
    updateButtons();
}

void FSMassObjectEdit::processTargetContentsListRebuild()
{
    LLFrameTimer budget;
    budget.reset();
    while (mTargetContentsRebuildClearing && mTargetContentsList->getItemCount() > 0 &&
        budget.getElapsedTimeF32() < TARGET_LIST_UPDATE_BUDGET)
    {
        mTargetContentsList->deleteSingleItem(mTargetContentsList->getItemCount() - 1);
    }
    if (mTargetContentsRebuildClearing)
    {
        if (mTargetContentsList->getItemCount() > 0)
        {
            return;
        }
        mTargetContentsRebuildClearing = false;
        budget.reset();
    }

    while (mTargetContentsRebuildIndex < mTargetContentsRebuildKeys.size() &&
        budget.getElapsedTimeF32() < TARGET_LIST_UPDATE_BUDGET)
    {
        const std::string& key = mTargetContentsRebuildKeys[mTargetContentsRebuildIndex++];
        const auto found = mTargetContentKeys.find(key);
        if (found == mTargetContentKeys.end())
        {
            continue;
        }
        const ContentKey& content = found->second;
        LLSD row;
        row["id"] = key;
        row["columns"][0]["column"] = "name";
        row["columns"][0]["value"] = content.name;
        row["columns"][1]["column"] = "type";
        row["columns"][1]["value"] = assetTypeName(content.type);
        row["columns"][2]["column"] = "count";
        row["columns"][2]["value"] = content.count;
        row["columns"][2]["alt_value"] = llformat("%010d", content.count);
        LLScrollListItem* added = mTargetContentsList->addElement(row, ADD_BOTTOM);
        if (added && mTargetContentsRebuildSelection.find(key) != mTargetContentsRebuildSelection.end())
        {
            added->setSelected(true);
        }
    }
    if (mTargetContentsRebuildIndex < mTargetContentsRebuildKeys.size())
    {
        if (mTargetContentsLabel)
        {
            mTargetContentsLabel->setText(llformat("3. Review contents (updating %d/%d)",
                static_cast<S32>(mTargetContentsRebuildIndex),
                static_cast<S32>(mTargetContentsRebuildKeys.size())));
        }
        return;
    }

    mTargetContentsRebuildPending = false;
    mTargetContentsList->setNeedsSort();
    if (mTargetContentsRebuildDirty)
    {
        mTargetContentsRebuildDirty = false;
        refreshTargetContentsList();
        return;
    }
    if (mTargetContentsLabel)
    {
        mTargetContentsLabel->setText(llformat("3. Review contents (%d shown)",
            mTargetContentsList->getItemCount()));
    }
    refreshOccurrenceList();
    updateButtons();
}

void FSMassObjectEdit::refreshOccurrenceList()
{
    if (!mOccurrenceList)
    {
        return;
    }
    if (mOccurrenceRebuildPending)
    {
        mOccurrenceRebuildDirty = true;
        return;
    }

    mOccurrenceRebuildSelection.clear();
    for (LLScrollListItem* row : mOccurrenceList->getAllSelected())
    {
        mOccurrenceRebuildSelection.insert(row->getValue().asUUID());
    }
    std::set<LLUUID> target_ids;
    for (LLScrollListItem* row : mTargetContentsList->getAllSelected())
    {
        auto found = mTargetContentKeys.find(row->getValue().asString());
        if (found != mTargetContentKeys.end())
        {
            target_ids.insert(found->second.targets.begin(), found->second.targets.end());
        }
    }

    mOccurrenceRebuildIDs.assign(target_ids.begin(), target_ids.end());
    mOccurrenceRebuildIndex = 0;
    mOccurrenceRebuildClearing = mOccurrenceList->getItemCount() > 0;
    mOccurrenceRebuildPending = true;
    gIdleCallbacks.addFunction(onIdle, this);
    updateButtons();
}

void FSMassObjectEdit::processOccurrenceListRebuild()
{
    LLFrameTimer budget;
    budget.reset();
    while (mOccurrenceRebuildClearing && mOccurrenceList->getItemCount() > 0 &&
        budget.getElapsedTimeF32() < TARGET_LIST_UPDATE_BUDGET)
    {
        mOccurrenceList->deleteSingleItem(mOccurrenceList->getItemCount() - 1);
    }
    if (mOccurrenceRebuildClearing)
    {
        if (mOccurrenceList->getItemCount() > 0)
        {
            return;
        }
        mOccurrenceRebuildClearing = false;
        budget.reset();
    }

    while (mOccurrenceRebuildIndex < mOccurrenceRebuildIDs.size() &&
        budget.getElapsedTimeF32() < TARGET_LIST_UPDATE_BUDGET)
    {
        const LLUUID& id = mOccurrenceRebuildIDs[mOccurrenceRebuildIndex++];
        auto found = mObjects.find(id);
        if (found == mObjects.end())
        {
            continue;
        }
        const ObjectInfo& info = found->second;
        LLSD row;
        row["id"] = id;
        row["columns"][0]["column"] = "name";
        row["columns"][0]["value"] = info.name;
        row["columns"][1]["column"] = "owner";
        row["columns"][1]["value"] = info.owner_id == gAgent.getID() ? "Me" :
            (info.owner_name.empty() ? info.owner_id.asString() : info.owner_name);
        LLScrollListItem* added = mOccurrenceList->addElement(row, ADD_BOTTOM);
        if (added && mOccurrenceRebuildSelection.find(id) != mOccurrenceRebuildSelection.end())
        {
            added->setSelected(true);
        }
    }
    if (mOccurrenceRebuildIndex < mOccurrenceRebuildIDs.size())
    {
        return;
    }

    mOccurrenceRebuildPending = false;
    mOccurrenceList->setNeedsSort();
    mOccurrenceLabel->setText(mOccurrenceRebuildIDs.empty() ?
        "4. Select content to see where it exists" :
        llformat("4. Objects containing selected content (%d)",
            mOccurrenceList->getItemCount()));
    if (mOccurrenceRebuildDirty)
    {
        mOccurrenceRebuildDirty = false;
        refreshOccurrenceList();
        return;
    }
    updateButtons();
}

void FSMassObjectEdit::updateTargetScanProgress()
{
    if (mTargetContentRefreshTimer.getElapsedTimeF32() < 0.5f &&
        mTargetScanProcessed < mTargetScanTotal)
    {
        return;
    }
    refreshTargetContentsList();
    mProgressBar->setValue(mTargetScanTotal > 0 ?
        100.0 * static_cast<F64>(mTargetScanProcessed) / static_cast<F64>(mTargetScanTotal) : 0.0);
    setStatus(llformat("Scanning target contents: %d/%d processed, %d unavailable, %d unique contents...",
        mTargetScanProcessed, mTargetScanTotal, mTargetScanFailed,
        static_cast<S32>(mTargetContentKeys.size())));
    mTargetContentRefreshTimer.reset();
    updateButtons();
}

void FSMassObjectEdit::selectAllTargets()
{
    if (mScanner.isScanning() || mTargetRebuildPending)
    {
        return;
    }
    for (LLScrollListItem* row : mTargetList->getAllData())
    {
        row->setSelected(true);
    }
    updateButtons();
}

void FSMassObjectEdit::clearTargetSelection()
{
    if (mScanner.isScanning() || mTargetRebuildPending)
    {
        return;
    }
    for (LLScrollListItem* row : mTargetList->getAllSelected())
    {
        row->setSelected(false);
    }
    updateButtons();
}

void FSMassObjectEdit::onObjectListRightClick(LLUICtrl*, S32 x, S32 y, MASK,
    LLScrollListCtrl* list)
{
    if (!list)
    {
        return;
    }
    list->selectItemAt(x, y, MASK_NONE);
    showObjectContextMenu(list, x, y);
}

void FSMassObjectEdit::showObjectContextMenu(LLScrollListCtrl* list, S32 x, S32 y)
{
    LLScrollListItem* selected = list ? list->getFirstSelected() : nullptr;
    if (!selected)
    {
        return;
    }
    const LLUUID id = selected->getValue().asUUID();
    const bool loaded = gObjectList.findObject(id) != nullptr;

    if (LLContextMenu* old_menu = mContextMenuHandle.get())
    {
        old_menu->die();
        mContextMenuHandle.markDead();
    }

    LLContextMenu::Params menu_params;
    menu_params.name("mass_object_edit_context_menu");
    menu_params.visible(false);
    LLContextMenu* menu = LLUICtrlFactory::create<LLContextMenu>(menu_params);
    auto add_item = [&](const std::string& name, const std::string& label,
        const std::function<void()>& action)
    {
        LLMenuItemCallGL::Params params;
        params.name(name);
        params.label(label);
        params.enabled.set(loaded);
        params.on_click.function([action](LLUICtrl*, const LLSD&) { action(); });
        menu->addChild(LLUICtrlFactory::create<LLMenuItemCallGL>(params));
    };
    add_item("edit", "Edit Object", [this, id]() { editObject(id); });
    add_item("zoom", "Zoom to Object", [this, id]() { zoomObject(id); });
    add_item("beacon", mBeaconObjectID == id ? "Hide Beacon" : "Show Beacon",
        [this, id]() { beaconObject(id); });

    mContextMenuHandle = menu->getHandle();
    gMenuHolder->addChild(menu);
    S32 screen_x = 0, screen_y = 0;
    list->localPointToScreen(x, y, &screen_x, &screen_y);
    menu->show(screen_x, screen_y, list);
}

void FSMassObjectEdit::editObject(const LLUUID& id)
{
    if (LLViewerObject* object = gObjectList.findObject(id))
    {
        LLSelectMgr::getInstance()->deselectAll();
        LLSelectMgr::getInstance()->selectObjectAndFamily(object);
        handle_object_edit();
    }
}

void FSMassObjectEdit::zoomObject(const LLUUID& id)
{
    if (LLViewerObject* object = gObjectList.findObject(id))
    {
        LLSelectMgr::getInstance()->deselectAll();
        LLSelectMgr::getInstance()->selectObjectAndFamily(object);
        handle_look_at_selection("zoom");
    }
}

void FSMassObjectEdit::beaconObject(const LLUUID& id)
{
    mBeaconObjectID = mBeaconObjectID == id ? LLUUID::null : id;
}

void FSMassObjectEdit::beginOperation(Operation operation)
{
    uuid_vec_t targets = getOperationTargets();
    uuid_vec_t source_items;
    std::vector<std::string> delete_keys;
    if (operation == Operation::DELETE_ITEMS)
    {
        for (LLScrollListItem* row : mTargetContentsList->getAllSelected())
        {
            delete_keys.push_back(row->getValue().asString());
        }
    }
    else
    {
        // Each item once, even if the list somehow holds duplicate rows
        std::set<LLUUID> seen;
        for (LLScrollListItem* row : mSourceList->getAllSelected())
        {
            const LLUUID id = row->getValue().asUUID();
            if (seen.insert(id).second)
            {
                source_items.push_back(id);
            }
        }
    }
    if (targets.empty() || (source_items.empty() && delete_keys.empty()))
    {
        return;
    }

    LLSD args;
    args["OPERATION"] = operation == Operation::ADD ? "Add" :
        (operation == Operation::REPLACE ? "Replace" : "Delete");
    args["ITEM_COUNT"] = static_cast<S32>(operation == Operation::DELETE_ITEMS ?
        delete_keys.size() : source_items.size());
    args["TARGET_COUNT"] = static_cast<S32>(targets.size());
    args["WARNING"] = operation == Operation::REPLACE ?
        "Other-owned objects require delete-before-add replacement and cannot be rolled back if adding fails." :
        (operation == Operation::DELETE_ITEMS ? "Deletion cannot be undone." : "");
    LLSD payload;
    payload["operation"] = static_cast<S32>(operation);
    for (const LLUUID& id : targets) payload["targets"].append(id);
    for (const LLUUID& id : source_items) payload["source_items"].append(id);
    for (const std::string& key : delete_keys) payload["delete_keys"].append(key);
    // <FS:Trish> The dialog can outlive the window
    //LLNotificationsUtil::add("ConfirmMassObjectEdit", args, payload,
    //    boost::bind(&FSMassObjectEdit::confirmOperation, this, _1, _2));
    LLNotificationsUtil::add("ConfirmMassObjectEdit", args, payload,
        [handle = getDerivedHandle<FSMassObjectEdit>()](const LLSD& notification, const LLSD& response)
        {
            FSMassObjectEdit* self = handle.get();
            return self ? self->confirmOperation(notification, response) : false;
        });
    // </FS:Trish>
}

bool FSMassObjectEdit::confirmOperation(const LLSD& notification, const LLSD& response)
{
    if (LLNotificationsUtil::getSelectedOption(notification, response) != 0 || mBusy)
    {
        return false;
    }
    const LLSD& payload = notification["payload"];
    uuid_vec_t targets, source_items;
    std::vector<std::string> delete_keys;
    for (const LLSD& value : llsd::inArray(payload["targets"])) targets.push_back(value.asUUID());
    for (const LLSD& value : llsd::inArray(payload["source_items"])) source_items.push_back(value.asUUID());
    for (const LLSD& value : llsd::inArray(payload["delete_keys"])) delete_keys.push_back(value.asString());
    mBusy = true;
    updateButtons();
    LLCoros::instance().launch("FSMassObjectEdit::operation",
        boost::bind(&FSMassObjectEdit::operationCoro, this,
            static_cast<Operation>(payload["operation"].asInteger()), targets,
            source_items, delete_keys));
    return false;
}

void FSMassObjectEdit::operationCoro(Operation operation, uuid_vec_t targets,
    uuid_vec_t source_item_ids, std::vector<std::string> delete_keys)
{
    // <FS:Trish> Every wait below can outlast the window (closing destroys it) and the prims: the window is checked
    // after each and the run stops with it, the temporary inventory copies still removed; the prims are held and
    // checked. Each request has its own mail drop (see ownPumpName).
    //LLUUID pump_id = LLUUID::generateNewID();
    //LLEventMailDrop pump("MassObjectApply-" + pump_id.asString(), true);
    //LLViewerObject* source_object = gObjectList.findObject(mSourceObjectID);
    LLHandle<LLFloater> handle = getHandle();
    LLPointer<LLViewerObject> source_object = gObjectList.findObject(mSourceObjectID);
    // </FS:Trish>
    std::map<LLUUID, LLPointer<LLViewerInventoryItem>> agent_items;
    uuid_vec_t temporary_items;
    S32 changes = 0;
    S32 failures = 0;
    // <FS:Trish>
    auto remove_temporary_items = [&temporary_items]()
    {
        for (const LLUUID& id : temporary_items)
        {
            remove_inventory_item(id, nullptr, true);
        }
        temporary_items.clear();
    };
    // </FS:Trish>

    if (operation != Operation::DELETE_ITEMS)
    {
        for (const LLUUID& source_id : source_item_ids)
        {
            auto found = mSourceItems.find(source_id);
            if (found == mSourceItems.end() ||
                !found->second->getPermissions().allowCopyBy(gAgent.getID(), gAgent.getGroupID()))
            {
                ++failures;
                continue;
            }
            // <FS:Trish>
            //LLPointer<LLViewerInventoryItem> item = copyTaskItemToAgent(source_object, found->second);
            LLPointer<LLViewerInventoryItem> source_item = found->second; // mSourceItems may change meanwhile
            LLPointer<LLViewerInventoryItem> item = (source_object && !source_object->isDead()) ?
                copyTaskItemToAgent(source_object, source_item) : nullptr;
            if (item)
            {
                temporary_items.push_back(item->getUUID());
            }
            if (handle.isDead())
            {
                remove_temporary_items();
                return;
            }
            // </FS:Trish>
            if (!item)
            {
                ++failures;
                continue;
            }
            agent_items[source_id] = item;
            //temporary_items.push_back(item->getUUID()); // <FS:Trish/> above
        }
    }

    for (const LLUUID& target_id : targets)
    {
        // <FS:Trish> The prim is held, and what is needed of its entry copied: mObjects can change during the waits
        //LLViewerObject* target = gObjectList.findObject(target_id);
        LLPointer<LLViewerObject> target = gObjectList.findObject(target_id);
        auto object_info = mObjects.find(target_id);
        if (!target || object_info == mObjects.end() || !gAgent.allowOperation(
            PERM_MODIFY, object_info->second.permissions, GP_OBJECT_MANIPULATE))
        {
            ++failures;
            continue;
        }
        const LLUUID target_owner_id = object_info->second.owner_id;
        const std::string target_name = object_info->second.name;
        // true when the run must stop (the window closed: the temporary copies are removed) or skip this prim
        bool closed = false;
        auto interrupted = [&]()
        {
            if (handle.isDead())
            {
                remove_temporary_items();
                closed = true;
                return true;
            }
            return target->isDead();
        };

        LLInventoryObject::object_list_t inventory;
        //if (!fetchInventory(target, pump, inventory))
        const bool fetched = fetchInventory(target, inventory);
        if (interrupted())
        {
            if (closed)
            {
                return;
            }
            ++failures;
            continue;
        }
        if (!fetched)
        // </FS:Trish>
        {
            ++failures;
            continue;
        }

        if (operation == Operation::DELETE_ITEMS)
        {
            std::set<std::string> selected(delete_keys.begin(), delete_keys.end());
            for (const LLPointer<LLInventoryObject>& object : inventory)
            {
                LLViewerInventoryItem* item = dynamic_cast<LLViewerInventoryItem*>(object.get());
                if (item && selected.find(contentKey(item->getName(), item->getType())) != selected.end())
                {
                    target->removeInventory(item->getUUID());
                    ++changes;
                }
            }
            continue;
        }

        for (const LLUUID& source_id : source_item_ids)
        {
            auto found = agent_items.find(source_id);
            if (found == agent_items.end())
            {
                continue;
            }
            LLPointer<LLViewerInventoryItem> agent_item = found->second;
            std::vector<LLUUID> matches;
            for (const LLPointer<LLInventoryObject>& object : inventory)
            {
                LLViewerInventoryItem* item = dynamic_cast<LLViewerInventoryItem*>(object.get());
                if (item && item->getName() == agent_item->getName() &&
                    item->getType() == agent_item->getType())
                {
                    matches.push_back(item->getUUID());
                }
            }

            const bool replace = operation == Operation::REPLACE && !matches.empty();
            //const bool own_object = object_info->second.owner_id == gAgent.getID();
            const bool own_object = target_owner_id == gAgent.getID(); // <FS:Trish/>
            LLInventoryObject::object_list_t before_add = inventory;
            LLPointer<LLViewerInventoryItem> item_to_add = new LLViewerInventoryItem(agent_item.get());
            if (replace && !own_object)
            {
                for (const LLUUID& id : matches) target->removeInventory(id);
                bool removal_confirmed = false;
                for (S32 attempt = 0; attempt < 10 && !removal_confirmed; ++attempt)
                {
                    before_add.clear();
                    //if (fetchInventory(target, pump, before_add, true))
                    const bool refetched = fetchInventory(target, before_add, true); // <FS:Trish/>
                    // <FS:Trish>
                    if (interrupted())
                    {
                        break;
                    }
                    if (refetched)
                    // </FS:Trish>
                    {
                        removal_confirmed = true;
                        for (const LLPointer<LLInventoryObject>& object : before_add)
                        {
                            if (std::find(matches.begin(), matches.end(), object->getUUID()) != matches.end())
                            {
                                removal_confirmed = false;
                                break;
                            }
                        }
                    }
                    if (!removal_confirmed) llcoro::suspendUntilTimeout(0.25f);
                }
                // <FS:Trish>
                if (closed)
                {
                    return;
                }
                if (target->isDead())
                {
                    ++failures;
                    break;
                }
                // </FS:Trish>
                if (!removal_confirmed)
                {
                    ++failures;
                    continue;
                }
            }
            else if (replace)
            {
                item_to_add->rename("__FS_MASS_EDIT_" + item_to_add->getUUID().asString());
            }

            if (item_to_add->getType() == LLAssetType::AT_LSL_TEXT)
            {
                target->saveScript(item_to_add, false, true, LLUUID::null);
            }
            else
            {
                LLToolDragAndDrop::dropInventory(target, item_to_add,
                    LLToolDragAndDrop::SOURCE_AGENT, LLUUID::null);
            }

            LLInventoryObject::object_list_t after_add;
            LLPointer<LLViewerInventoryItem> added;
            for (S32 attempt = 0; attempt < 10 && !added; ++attempt)
            {
                //if (fetchInventory(target, pump, after_add, true))
                const bool refetched = fetchInventory(target, after_add, true); // <FS:Trish/>
                // <FS:Trish>
                if (interrupted())
                {
                    break;
                }
                if (refetched)
                // </FS:Trish>
                {
                    added = findNewItem(before_add, after_add, item_to_add->getType());
                }
                if (!added) llcoro::suspendUntilTimeout(0.25f);
            }
            // <FS:Trish>
            if (closed)
            {
                return;
            }
            if (target->isDead())
            {
                ++failures;
                break;
            }
            // </FS:Trish>
            if (!added)
            {
                ++failures;
                continue;
            }

            if (added->getType() == LLAssetType::AT_LSL_TEXT)
            {
                LLSD compile_result;
                // <FS:Trish>
                //bool compiled = fetchScriptAsset(target, added, pump) &&
                //    compileScript(target, added, "lsl-luau",
                //        pump, compile_result);
                //if (!compiled)
                //{
                //    compiled = compileScript(target, added, "luau",
                //        pump, compile_result);
                //}
                const bool fetched_asset = fetchScriptAsset(target, added);
                if (interrupted())
                {
                    if (closed)
                    {
                        return;
                    }
                    ++failures;
                    break;
                }
                bool compiled = fetched_asset && compileScript(target, added, "lsl-luau", compile_result);
                if (interrupted())
                {
                    if (closed)
                    {
                        return;
                    }
                    ++failures;
                    break;
                }
                if (!compiled)
                {
                    compiled = compileScript(target, added, "luau", compile_result);
                    if (interrupted())
                    {
                        if (closed)
                        {
                            return;
                        }
                        ++failures;
                        break;
                    }
                }
                // </FS:Trish>
                if (!compiled)
                {
                    target->removeInventory(added->getUUID());
                    ++failures;
                    FSCommon::report_to_nearby_chat(std::string(
                        "Warning: mass edit script compilation failed for object \"") +
                        target_name + "\", script \"" + agent_item->getName() + // <FS:Trish/> was object_info->second.name
                        "\" using both LSL-Luau and Lua." +
                        (replace && !own_object ? " The original had already been removed." : ""));
                    continue;
                }
                added->setAssetUUID(compile_result["new_asset"].asUUID());
            }

            if (replace && own_object)
            {
                for (const LLUUID& id : matches) target->removeInventory(id);
                LLPointer<LLViewerInventoryItem> renamed = new LLViewerInventoryItem(added.get());
                renamed->rename(agent_item->getName());
                target->updateInventory(renamed, TASK_INVENTORY_ITEM_KEY, false);
            }
            if (added->getType() == LLAssetType::AT_LSL_TEXT)
            {
                setScriptRunning(target, added->getUUID(), true);
            }
            ++changes;
            inventory = after_add;
            llcoro::suspend();
            // <FS:Trish>
            if (interrupted())
            {
                if (closed)
                {
                    return;
                }
                break;
            }
            // </FS:Trish>
        }
    }

    // <FS:Trish>
    //for (const LLUUID& id : temporary_items)
    //{
    //    remove_inventory_item(id, nullptr, true);
    //}
    remove_temporary_items();
    // </FS:Trish>
    mBusy = false;
    setStatus(llformat("Mass object edit complete: %d changes, %d failures.", changes, failures));
    updateButtons();
}
