/**
 * @file idmcptools_contents.cpp
 * @brief <ID> MCP server: object.contents, addContents, copyContents, removeContents, renameContents,
 *        setScriptExperience, resetScripts, setScriptsRunning and getScriptsRunning (task inventory),
 *        experience.list, and the in-object halves of notecard.read/write and script.read/write.
 *
 * Part of Five's custom Firestorm fork. Custom code carries an `ID` prefix.
 *
 * Adding follows dropInventory/dropScript without calling them: they return
 * silently while the user is mid-drag, and dropInventory switches an open
 * Build floater to its Contents tab. The drop rules come from the public
 * isInventoryDropAcceptable. Copying out follows move_inv_category_world_to_agent
 * without its confirmation dialog. Main thread only; never touches the selection.
 */

#include "llviewerprecompiledheaders.h"

#include "idmcptools_object.h"
#include "idmcp.h"                   // idmcp::onScriptRunningReply
#include "idmcptools.h"
#include "idmcpserver.h"
#include "idmcprlvgate.h"
#include "idmcptools_headless.h"

#include "llagent.h"
#include "llassetstorage.h"         // gAssetStorage
#include "llcallbacklist.h"         // doAfterInterval
#include "llcorehttputil.h"
#include "llexperiencecache.h"
#include "llfilesystem.h"
#include "llinventorydefines.h"     // TASK_INVENTORY_ITEM_KEY
#include "llinventorymodel.h"       // gInventory
#include "llnotecard.h"
#include "llpermissionsflags.h"   // PERM_ITEM_UNRESTRICTED
#include "lltexteditor.h"          // FIRST_EMBEDDED_CHAR
#include "llinventoryobserver.h"
#include "lltimer.h"                // time_corrected
#include "lltooldraganddrop.h"      // isInventoryDropAcceptable (public static)
#include "llviewerinventory.h"
#include "llviewerassetupload.h"    // LLScriptAssetUpload
#include "llviewerobject.h"
#include "llviewerobjectlist.h"     // gObjectList
#include "llviewerregion.h"
#include "message.h"
#include "roles_constants.h"       // GP_OBJECT_MANIPULATE
#include "rlvactions.h"
#include "rlvdefines.h"
#include "rlvlocks.h"               // gRlvAttachmentLocks

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <vector>

using namespace idmcp_obj;

namespace
{
    constexpr F64    LIST_LIMIT   = 15.0;   // spec: 15 s
    constexpr F64    ADD_LIMIT    = 45.0;
    constexpr F64    VERIFY_LIMIT = 20.0;
    constexpr F64    REFETCH_GAP  = 2.0;
    constexpr size_t MAX_ITEMS    = 32;

    // As edit, plus willObjectAcceptInventory's RLVa rules, reported as RLV errors.
    IDMCPGateResult rlv_add_contents(LLViewerObject* root)
    {
        IDMCPGateResult g = rlvEdit(root);
        if (!g.allowed || !IDMCPRlvGate::isEnabled() || !root) return g;
        if (gRlvAttachmentLocks.isLockedAttachment(root))
        {
            return IDMCPRlvGate::deny(RLV_BHVR_DETACH, "detach");
        }
        if (agentSittingOn(root))
        {
            if (RlvActions::hasBehaviour(RLV_BHVR_UNSIT)) return IDMCPRlvGate::deny(RLV_BHVR_UNSIT, "unsit");
            if (RlvActions::hasBehaviour(RLV_BHVR_SITTP)) return IDMCPRlvGate::deny(RLV_BHVR_SITTP, "sittp");
        }
        return g;
    }

    IDMCPGateResult gate_add_contents(const boost::json::object& args, IDMCPGatePhase)
    {
        return rlv_add_contents(findRoot(args));
    }

    // ---- object.contents ---------------------------------------------------------

    class ListJob : public Job
    {
    public:
        ListJob(const IDMCPCallPtr& call, const Target& t)
            : Job(call, LIST_LIMIT), mRootId(t.root->getID()), mPrimId(t.prim->getID()), mLink(t.link) {}

        void begin()
        {
            if (LLViewerObject* p = gObjectList.findObject(mPrimId)) mFetch.start(p);
        }

    protected:
        void tick(F64) override
        {
            LLViewerObject* p = gObjectList.findObject(mPrimId);
            if (!p || p->isDead())
            {
                fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                return;
            }
            if (!mFetch.done()) return;
            if (mFetch.failed())
            {
                fail(IDMCP_ERR_CAP_UNAVAIL, "the region couldn't send the object's contents; try again");
                return;
            }
            boost::json::array items;
            for (const LLPointer<LLViewerInventoryItem>& item : mFetch.items())
            {
                items.push_back(itemJson(item.get()));
            }
            boost::json::object out;
            out["object_id"] = mRootId.asString();
            if (mLink) out["link"] = mLink;
            out["items"] = std::move(items);
            succeed(std::move(out));
        }

        void teardown() override { mFetch.stop(); }

        std::string timeoutMessage() const override { return "the object's contents didn't arrive in time; try again"; }

    private:
        LLUUID        mRootId;
        LLUUID        mPrimId;
        S32           mLink = 0;
        ContentsFetch mFetch;
    };

    void run_contents(const boost::json::object& args, const IDMCPCallPtr& call)
    {
        Target t;
        if (!resolve(args, call, t)) return;
        auto job = std::make_shared<ListJob>(call, t);
        Job::launch(job);
        job->begin();
    }

    // Reads args[key] as up to MAX_ITEMS item UUIDs. On failure answers `call`, returns false.
    bool arg_item_ids(const boost::json::object& args, const char* key, const IDMCPCallPtr& call,
                      std::vector<LLUUID>& out)
    {
        auto it = args.find(key);
        if (it == args.end() || !it->value().is_array() || it->value().as_array().empty())
        {
            idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, std::string(key) + " must be a list of item UUIDs");
            return false;
        }
        if (it->value().as_array().size() > MAX_ITEMS)
        {
            idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, llformat("at most %d items per call", (S32)MAX_ITEMS));
            return false;
        }
        for (const boost::json::value& v : it->value().as_array())
        {
            const std::string s = v.is_string() ? std::string(v.as_string().c_str()) : std::string();
            if (!isUuid(s))
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, std::string(key) + " must hold item UUIDs");
                return false;
            }
            out.emplace_back(s);
        }
        return true;
    }

    // ---- object.addContents ------------------------------------------------------

    struct AddEntry
    {
        LLUUID             item_id;
        std::string        name;
        LLAssetType::EType type = LLAssetType::AT_NONE;
        std::string        result;   // "added", "not_found", or why it wasn't sent
        bool               sent = false;
    };

    std::map<S32, S32> count_by_type(const std::vector<LLPointer<LLViewerInventoryItem>>& items)
    {
        std::map<S32, S32> out;
        for (const LLPointer<LLViewerInventoryItem>& item : items)
        {
            ++out[(S32)item->getType()];
        }
        return out;
    }

    std::set<std::string> names_of(const std::vector<LLPointer<LLViewerInventoryItem>>& items)
    {
        std::set<std::string> out;
        for (const LLPointer<LLViewerInventoryItem>& item : items) out.insert(item->getName());
        return out;
    }

    class AddJob : public Job
    {
    public:
        AddJob(const IDMCPCallPtr& call, const Target& t, const std::vector<LLUUID>& items, bool running)
            : Job(call, ADD_LIMIT), mRootId(t.root->getID()), mPrimId(t.prim->getID()), mLink(t.link),
              mRunning(running)
        {
            for (const LLUUID& id : items)
            {
                AddEntry e;
                e.item_id = id;
                mEntries.push_back(e);
            }
        }

        void begin()
        {
            if (LLViewerObject* p = gObjectList.findObject(mPrimId)) mFetch.start(p);
        }

    protected:
        void tick(F64 now) override
        {
            LLViewerObject* prim = gObjectList.findObject(mPrimId);
            if (!prim || prim->isDead())
            {
                fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                return;
            }
            switch (mStep)
            {
            case Step::Baseline:
                if (!mFetch.done()) return;
                if (mFetch.failed())
                {
                    fail(IDMCP_ERR_CAP_UNAVAIL, "the region couldn't send the object's contents; try again");
                    return;
                }
                mBaseline = count_by_type(mFetch.items());
                mBaselineNames = names_of(mFetch.items());
                mFetch.stop();
                // Commit point: a restriction may have arrived while the contents loaded.
                if (failIfDenied(rlv_add_contents(prim->getRootEdit()))) return;
                mStep = Step::Adding;
                return;

            case Step::Adding:
                if (mNext < mEntries.size())
                {
                    const IDMCPGateResult g = rlv_add_contents(prim->getRootEdit());
                    if (!g.allowed)
                    {
                        if (!any_sent())
                        {
                            failIfDenied(g);
                            return;
                        }
                        // Some items are already out: report the rest as refused and verify.
                        for (; mNext < mEntries.size(); ++mNext)
                        {
                            mEntries[mNext].result = "refused: " + rlvErrorMessage(g);
                        }
                        return;
                    }
                    add_one(prim, mEntries[mNext++]);   // one item per frame, in order
                    return;
                }
                if (!any_sent())
                {
                    fail(IDMCP_ERR_INVALID_PARAMS, "none of the items could be added", result_data());
                    return;
                }
                mStep        = Step::Verifying;
                mVerifyUntil = std::min(now + VERIFY_LIMIT, mDeadline - 0.5);   // answer before the job deadline
                mFetchedAt   = now;
                mFetch.start(prim);
                return;

            case Step::Verifying:
                if (mFetch.done() && !mFetch.failed() && confirm(mFetch.items()))
                {
                    succeed(result_data());
                    return;
                }
                if (now >= mVerifyUntil)
                {
                    for (AddEntry& e : mEntries)
                    {
                        if (e.sent && e.result.empty()) e.result = "not_found";
                    }
                    succeed(result_data());
                    return;
                }
                if (mFetch.done() && now - mFetchedAt >= REFETCH_GAP)
                {
                    mFetchedAt = now;
                    mFetch.start(prim);
                }
                return;
            }
        }

        void teardown() override { mFetch.stop(); }

        std::string timeoutMessage() const override
        {
            if (mStep == Step::Baseline) return "the object's contents didn't arrive in time; try again";
            return "items were sent but the region didn't confirm them in time; check object.contents before retrying";
        }

        boost::json::object timeoutData() const override
        {
            return mStep == Step::Baseline ? boost::json::object() : result_data();
        }

    private:
        enum class Step { Baseline, Adding, Verifying };

        // The core of dropInventory/dropScript (lltooldraganddrop.cpp:1828-1885, 2064-2126).
        void add_one(LLViewerObject* prim, AddEntry& e)
        {
            LLViewerInventoryItem* item = agentItem(e.item_id);
            if (!item)
            {
                e.result = "not in your inventory";
                return;
            }
            e.name = item->getName();
            e.type = item->getType();
            if (inLibrary(item->getUUID()))
            {
                e.result = "Library items can't be added; copy the item to your inventory first";
                return;
            }
            if (!item->isFinished())
            {
                e.result = "the item hasn't finished loading; try again";
                return;
            }
            if (!LLToolDragAndDrop::isInventoryDropAcceptable(prim, item))
            {
                e.result = "refused: the object must be yours and modifiable or accept drops, the item must be "
                           "transferable or yours, and worn items can't be added";
                return;
            }
            LLPointer<LLViewerInventoryItem> copy = new LLViewerInventoryItem(item);
            const bool no_copy = !item->getPermissions().allowCopyBy(gAgent.getID());
            if (no_copy)
            {
                // The region moves a no-copy item; drop it locally the way a drag does.
                gInventory.deleteObject(item->getUUID());   // `item` is gone after this line
                gInventory.notifyObservers();
            }
            if (e.type == LLAssetType::AT_LSL_TEXT)
            {
                prim->saveScript(copy.get(), mRunning, true, LLUUID::null);
            }
            else
            {
                copy->setCreationDate(time_corrected());
                prim->updateInventory(copy.get(), TASK_INVENTORY_ITEM_KEY, true);
            }
            e.sent = true;
        }

        bool any_sent() const
        {
            return std::any_of(mEntries.begin(), mEntries.end(), [](const AddEntry& e) { return e.sent; });
        }

        // Exact name first: an entry whose name is new in the contents is added.
        // The rest are matched by asset type count, which covers a region-renamed duplicate.
        bool confirm(const std::vector<LLPointer<LLViewerInventoryItem>>& items)
        {
            const std::set<std::string> now_names = names_of(items);
            std::map<S32, S32>          fresh;
            for (const auto& kv : count_by_type(items))
            {
                auto b = mBaseline.find(kv.first);
                fresh[kv.first] = kv.second - (b == mBaseline.end() ? 0 : b->second);
            }
            std::vector<AddEntry*> rest;
            for (AddEntry& e : mEntries)
            {
                if (!e.sent) continue;
                if (now_names.count(e.name) && !mBaselineNames.count(e.name))
                {
                    e.result = "added";
                    S32& left = fresh[(S32)e.type];
                    if (left > 0) --left;
                }
                else
                {
                    rest.push_back(&e);
                }
            }
            bool all = true;
            for (AddEntry* e : rest)
            {
                S32& left = fresh[(S32)e->type];
                if (left > 0)
                {
                    e->result = "added";
                    --left;
                }
                else
                {
                    e->result.clear();
                    all = false;
                }
            }
            return all;
        }

        boost::json::object result_data() const
        {
            boost::json::array items;
            for (const AddEntry& e : mEntries)
            {
                boost::json::object r;
                r["item_id"] = e.item_id.asString();
                if (!e.name.empty()) r["name"] = e.name;
                r["result"] = e.result;
                items.push_back(std::move(r));
            }
            boost::json::object o;
            o["object_id"] = mRootId.asString();
            if (mLink) o["link"] = mLink;
            o["items"] = std::move(items);
            return o;
        }

        LLUUID                mRootId;
        LLUUID                mPrimId;
        S32                   mLink    = 0;
        bool                  mRunning = true;
        Step                  mStep    = Step::Baseline;
        std::vector<AddEntry> mEntries;
        size_t                mNext        = 0;
        std::map<S32, S32>    mBaseline;
        std::set<std::string> mBaselineNames;
        F64                   mVerifyUntil = 0.0;
        F64                   mFetchedAt   = 0.0;
        ContentsFetch         mFetch;
    };

    void run_add_contents(const boost::json::object& args, const IDMCPCallPtr& call)
    {
        Target t;
        if (!resolve(args, call, t)) return;
        std::vector<LLUUID> ids;
        if (!arg_item_ids(args, "item_ids", call, ids)) return;
        auto job = std::make_shared<AddJob>(call, t, ids, argBool(args, "running", true));
        Job::launch(job);
        job->begin();
    }

    const LLViewerInventoryItem* find_item(const std::vector<LLPointer<LLViewerInventoryItem>>& items,
                                           const LLUUID& id)
    {
        for (const LLPointer<LLViewerInventoryItem>& item : items)
        {
            if (item->getUUID() == id) return item.get();
        }
        return nullptr;
    }

    // A copy may not land in an RLV-locked folder, as inventory.copy.
    IDMCPGateResult rlv_dest_folder(const LLUUID& dest)
    {
        if (!IDMCPRlvGate::isEnabled() || dest.isNull()) return IDMCPGateResult();
        if (!RlvFolderLocks::instance().isLockedFolder(dest, RLV_LOCK_ANY,
                                                       RlvFolderLocks::ST_MASK_ANY & ~RlvFolderLocks::ST_ROOTFOLDER))
        {
            return IDMCPGateResult();
        }
        IDMCPGateResult g;
        g.allowed   = false;
        g.behaviour = "locked-folder";
        return g;
    }

    LLUUID arg_dest(const boost::json::object& args)
    {
        const std::string s = argStr(args, "dest");
        if (s == "root") return gInventory.getRootFolderID();
        return isUuid(s) ? LLUUID(s) : LLUUID::null;
    }

    IDMCPGateResult gate_copy_contents(const boost::json::object& args, IDMCPGatePhase phase)
    {
        IDMCPGateResult g = gate_add_contents(args, phase);
        if (!g.allowed) return g;
        return rlv_dest_folder(args.contains("dest") ? arg_dest(args) : idmcp_headless::runFolder());
    }

    // ---- object.copyContents -----------------------------------------------------

    struct CopyEntry
    {
        LLUUID             item_id;
        std::string        name;
        LLAssetType::EType type = LLAssetType::AT_NONE;
        bool               move = false;   // no-copy: the item leaves the object
        bool               sent = false;
        LLUUID             new_id;
        std::string        result;
    };

    // Collects what arrives in the agent's inventory while a copy runs.
    class AddedItems : public LLInventoryObserver
    {
    public:
        void changed(U32 mask) override
        {
            if (!(mask & LLInventoryObserver::ADD)) return;
            for (const LLUUID& id : gInventory.getAddedIDs()) mIds.push_back(id);
        }
        std::vector<LLUUID> mIds;
    };

    class CopyOutJob : public Job
    {
    public:
        CopyOutJob(const IDMCPCallPtr& call, const Target& t, const std::vector<LLUUID>& items, const LLUUID& dest)
            : Job(call, ADD_LIMIT), mRootId(t.root->getID()), mPrimId(t.prim->getID()), mLink(t.link), mDest(dest),
              mAll(items.empty())
        {
            for (const LLUUID& id : items)
            {
                CopyEntry e;
                e.item_id = id;
                mEntries.push_back(e);
            }
        }

        void begin()
        {
            if (LLViewerObject* p = gObjectList.findObject(mPrimId)) mFetch.start(p);
        }

    protected:
        void tick(F64 now) override
        {
            LLViewerObject* prim = gObjectList.findObject(mPrimId);
            if (mStep == Step::Listing)
            {
                if (!prim || prim->isDead())
                {
                    fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                    return;
                }
                if (!mFetch.done()) return;
                if (mFetch.failed())
                {
                    fail(IDMCP_ERR_CAP_UNAVAIL, "the region couldn't send the object's contents; try again");
                    return;
                }
                const std::vector<LLPointer<LLViewerInventoryItem>> items = mFetch.items();
                mFetch.stop();
                if (mAll)
                {
                    for (const LLPointer<LLViewerInventoryItem>& item : items)
                    {
                        CopyEntry e;
                        e.item_id = item->getUUID();
                        mEntries.push_back(e);
                    }
                    if (mEntries.empty())
                    {
                        fail(IDMCP_ERR_NOT_FOUND, "the object has no contents");
                        return;
                    }
                }
                // Commit point: a restriction may have arrived while the contents loaded.
                if (failIfDenied(rlv_add_contents(prim->getRootEdit()))) return;
                if (failIfDenied(rlv_dest_folder(mDest))) return;
                send(prim, items);
                if (!any_sent())
                {
                    fail(IDMCP_ERR_INVALID_PARAMS, "none of the items could be copied", result_data());
                    return;
                }
                mStep        = Step::Waiting;
                mVerifyUntil = std::min(now + VERIFY_LIMIT, mDeadline - 0.5);   // answer before the job deadline
                return;
            }

            // Step::Waiting
            if (match() || now >= mVerifyUntil)
            {
                for (CopyEntry& e : mEntries)
                {
                    if (e.sent && e.new_id.isNull()) e.result = "not_found";
                }
                succeed(result_data());
            }
        }

        void teardown() override
        {
            mFetch.stop();
            if (mObserving) gInventory.removeObserver(&mAdded);
            mObserving = false;
        }

        std::string timeoutMessage() const override
        {
            if (mStep == Step::Listing) return "the object's contents didn't arrive in time; try again";
            return "items were sent but didn't arrive in time; check your inventory before retrying";
        }

        boost::json::object timeoutData() const override
        {
            return mStep == Step::Listing ? boost::json::object() : result_data();
        }

    private:
        enum class Step { Listing, Waiting };

        // move_inv_category_world_to_agent's rules (llinventorybridge.cpp:3741).
        void send(LLViewerObject* prim, const std::vector<LLPointer<LLViewerInventoryItem>>& items)
        {
            gInventory.addObserver(&mAdded);
            mObserving = true;
            for (CopyEntry& e : mEntries)
            {
                const LLViewerInventoryItem* item = find_item(items, e.item_id);
                if (!item)
                {
                    e.result = "not in the object's contents";
                    continue;
                }
                e.name = item->getName();
                e.type = item->getType();
                const LLPermissions& perm = item->getPermissions();
                if (!perm.allowCopyBy(gAgent.getID(), gAgent.getGroupID()) || !perm.allowTransferTo(gAgent.getID()))
                {
                    if (!prim->permYouOwner())
                    {
                        e.result = "refused: you can't copy this item and the object isn't yours";
                        continue;
                    }
                    e.move = true;
                }
                LLUUID folder = mDest;
                if (folder.isNull()) folder = gInventory.findCategoryUUIDForType(LLFolderType::assetTypeToFolderType(e.type));
                if (folder.isNull()) folder = gInventory.getRootFolderID();
                prim->moveInventory(folder, e.item_id);
                e.sent = true;
            }
        }

        bool any_sent() const
        {
            return std::any_of(mEntries.begin(), mEntries.end(), [](const CopyEntry& e) { return e.sent; });
        }

        // Pairs each sent entry with an arrived item of the same name and type.
        bool match()
        {
            bool all = true;
            for (CopyEntry& e : mEntries)
            {
                if (!e.sent || e.new_id.notNull()) continue;
                for (auto it = mAdded.mIds.begin(); it != mAdded.mIds.end(); ++it)
                {
                    const LLViewerInventoryItem* item = gInventory.getItem(*it);
                    if (item && item->getName() == e.name && item->getType() == e.type)
                    {
                        e.new_id = *it;
                        e.result = e.move ? "moved" : "copied";
                        mAdded.mIds.erase(it);
                        break;
                    }
                }
                if (e.new_id.isNull()) all = false;
            }
            return all;
        }

        boost::json::object result_data() const
        {
            boost::json::array items;
            for (const CopyEntry& e : mEntries)
            {
                boost::json::object r;
                r["item_id"] = e.item_id.asString();
                if (!e.name.empty()) r["name"] = e.name;
                r["result"] = e.result;
                if (e.new_id.notNull()) r["new_item_id"] = e.new_id.asString();
                items.push_back(std::move(r));
            }
            boost::json::object o;
            o["object_id"] = mRootId.asString();
            if (mLink) o["link"] = mLink;
            o["items"] = std::move(items);
            return o;
        }

        LLUUID                 mRootId;
        LLUUID                 mPrimId;
        S32                    mLink = 0;
        LLUUID                 mDest;   // null: each item goes to its type's default folder
        bool                   mAll  = false;
        Step                   mStep = Step::Listing;
        std::vector<CopyEntry> mEntries;
        F64                    mVerifyUntil = 0.0;
        AddedItems             mAdded;
        bool                   mObserving = false;
        ContentsFetch          mFetch;
    };

    void run_copy_contents(const boost::json::object& args, const IDMCPCallPtr& call)
    {
        Target t;
        if (!resolve(args, call, t)) return;
        std::vector<LLUUID> ids;
        if (args.contains("item_ids") && !arg_item_ids(args, "item_ids", call, ids)) return;
        LLUUID dest;
        if (args.contains("dest"))
        {
            dest = arg_dest(args);
            if (dest.isNull() || !gInventory.getCategory(dest) || inLibrary(dest))
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "dest must be a folder in your inventory, or \"root\"");
                return;
            }
        }
        std::string why;
        if (!idmcp_headless::applyDest(args.contains("dest"), dest, why))
        {
            idmcp_tool_err(call, IDMCP_ERR_PERMISSION, why);
            return;
        }
        auto job = std::make_shared<CopyOutJob>(call, t, ids, dest);
        Job::launch(job);
        job->begin();
    }

    // ---- object.removeContents ---------------------------------------------------

    struct RemoveEntry
    {
        LLUUID      item_id;
        std::string name;
        bool        sent = false;
        std::string result;
    };

    class RemoveJob : public Job
    {
    public:
        RemoveJob(const IDMCPCallPtr& call, const Target& t, const std::vector<LLUUID>& items)
            : Job(call, ADD_LIMIT), mRootId(t.root->getID()), mPrimId(t.prim->getID()), mLink(t.link)
        {
            for (const LLUUID& id : items)
            {
                RemoveEntry e;
                e.item_id = id;
                mEntries.push_back(e);
            }
        }

        void begin()
        {
            if (LLViewerObject* p = gObjectList.findObject(mPrimId)) mFetch.start(p);
        }

    protected:
        void tick(F64 now) override
        {
            LLViewerObject* prim = gObjectList.findObject(mPrimId);
            if (!prim || prim->isDead())
            {
                fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                return;
            }
            switch (mStep)
            {
            case Step::Listing:
            {
                if (!mFetch.done()) return;
                if (mFetch.failed())
                {
                    fail(IDMCP_ERR_CAP_UNAVAIL, "the region couldn't send the object's contents; try again");
                    return;
                }
                const std::vector<LLPointer<LLViewerInventoryItem>> items = mFetch.items();
                mFetch.stop();
                // Commit point: a restriction may have arrived while the contents loaded.
                if (failIfDenied(rlv_add_contents(prim->getRootEdit()))) return;
                for (RemoveEntry& e : mEntries)
                {
                    const LLViewerInventoryItem* item = find_item(items, e.item_id);
                    if (!item)
                    {
                        e.result = "not in the object's contents";
                        continue;
                    }
                    e.name = item->getName();
                    prim->removeInventory(e.item_id);
                    e.sent = true;
                }
                if (std::none_of(mEntries.begin(), mEntries.end(), [](const RemoveEntry& e) { return e.sent; }))
                {
                    fail(IDMCP_ERR_NOT_FOUND, "none of the items are in the object's contents", result_data());
                    return;
                }
                mStep        = Step::Verifying;
                mVerifyUntil = std::min(now + VERIFY_LIMIT, mDeadline - 0.5);   // answer before the job deadline
                mFetchedAt   = now;
                mFetch.start(prim);
                return;
            }

            case Step::Verifying:
                if (mFetch.done() && !mFetch.failed() && confirm(mFetch.items()))
                {
                    succeed(result_data());
                    return;
                }
                if (now >= mVerifyUntil)
                {
                    for (RemoveEntry& e : mEntries)
                    {
                        if (e.sent && e.result.empty()) e.result = "still_there";
                    }
                    succeed(result_data());
                    return;
                }
                if (mFetch.done() && now - mFetchedAt >= REFETCH_GAP)
                {
                    mFetchedAt = now;
                    mFetch.start(prim);
                }
                return;
            }
        }

        void teardown() override { mFetch.stop(); }

        std::string timeoutMessage() const override
        {
            if (mStep == Step::Listing) return "the object's contents didn't arrive in time; try again";
            return "removals were sent but the region didn't confirm them in time; check object.contents";
        }

        boost::json::object timeoutData() const override
        {
            return mStep == Step::Listing ? boost::json::object() : result_data();
        }

    private:
        enum class Step { Listing, Verifying };

        bool confirm(const std::vector<LLPointer<LLViewerInventoryItem>>& items)
        {
            bool all = true;
            for (RemoveEntry& e : mEntries)
            {
                if (!e.sent) continue;
                if (find_item(items, e.item_id))
                {
                    e.result.clear();
                    all = false;
                }
                else
                {
                    e.result = "removed";
                }
            }
            return all;
        }

        boost::json::object result_data() const
        {
            boost::json::array items;
            for (const RemoveEntry& e : mEntries)
            {
                boost::json::object r;
                r["item_id"] = e.item_id.asString();
                if (!e.name.empty()) r["name"] = e.name;
                r["result"] = e.result;
                items.push_back(std::move(r));
            }
            boost::json::object o;
            o["object_id"] = mRootId.asString();
            if (mLink) o["link"] = mLink;
            o["items"] = std::move(items);
            return o;
        }

        LLUUID                   mRootId;
        LLUUID                   mPrimId;
        S32                      mLink = 0;
        Step                     mStep = Step::Listing;
        std::vector<RemoveEntry> mEntries;
        F64                      mVerifyUntil = 0.0;
        F64                      mFetchedAt   = 0.0;
        ContentsFetch            mFetch;
    };

    void run_remove_contents(const boost::json::object& args, const IDMCPCallPtr& call)
    {
        if (!argBool(args, "confirm", false))
        {
            idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "removing contents requires confirm:true");
            return;
        }
        Target t;
        if (!resolve(args, call, t)) return;
        if (!requireModify(t, call)) return;
        std::vector<LLUUID> ids;
        if (!arg_item_ids(args, "item_ids", call, ids)) return;
        auto job = std::make_shared<RemoveJob>(call, t, ids);
        Job::launch(job);
        job->begin();
    }

    // ---- experience.list ---------------------------------------------------------------

    // The experiences the agent can compile scripts for, as the script editor's
    // experience list. False when the region has no GetCreatorExperiences cap.
    bool fetch_creator_experiences(const std::function<void(bool ok, const std::vector<LLUUID>& ids)>& fn)
    {
        LLViewerRegion* region = gAgent.getRegion();
        const std::string url = region ? region->getCapability("GetCreatorExperiences") : std::string();
        if (url.empty()) return false;
        LLCoreHttpUtil::HttpCoroutineAdapter::callbackHttpGet(url,
            [fn](const LLSD& result)
            {
                std::vector<LLUUID> ids;
                for (const LLSD& id : llsd::inArray(result["experience_ids"])) ids.push_back(id.asUUID());
                fn(true, ids);
            },
            [fn](const LLSD&) { fn(false, std::vector<LLUUID>()); });
        return true;
    }

    constexpr F32 NAMES_LIMIT = 5.f;

    void run_list_experiences(const IDMCPCallPtr& call)
    {
        const bool sent = fetch_creator_experiences([call](bool ok, const std::vector<LLUUID>& ids)
        {
            if (!ok)
            {
                idmcp_tool_err(call, IDMCP_ERR_CAP_UNAVAIL, "couldn't fetch your experiences; try again");
                return;
            }
            // A name lookup can stay unanswered, so after NAMES_LIMIT the reply
            // goes out with whatever names arrived.
            struct Names
            {
                std::vector<LLUUID>           ids;
                std::map<LLUUID, std::string> names;
                std::set<LLUUID>              answered;
                bool                          done = false;
            };
            auto names = std::make_shared<Names>();
            for (const LLUUID& id : ids)
            {
                if (id.notNull() && std::find(names->ids.begin(), names->ids.end(), id) == names->ids.end())
                {
                    names->ids.push_back(id);
                }
            }
            auto reply = [call, names]()
            {
                if (names->done) return;
                names->done = true;
                boost::json::array list;
                for (const LLUUID& id : names->ids)
                {
                    boost::json::object e;
                    e["experience_id"] = id.asString();
                    auto it = names->names.find(id);
                    if (it != names->names.end()) e["name"] = it->second;
                    list.push_back(std::move(e));
                }
                boost::json::object o;
                o["experiences"] = std::move(list);
                idmcp_tool_ok(call, o);
            };
            if (names->ids.empty())
            {
                reply();
                return;
            }
            doAfterInterval(reply, NAMES_LIMIT);
            for (const LLUUID& id : names->ids)
            {
                LLExperienceCache::instance().get(id, [names, reply, id](const LLSD& exp)
                {
                    if (exp.has(LLExperienceCache::NAME)) names->names[id] = exp[LLExperienceCache::NAME].asString();
                    names->answered.insert(id);
                    if (names->answered.size() == names->ids.size()) reply();
                });
            }
        });
        if (!sent) idmcp_tool_err(call, IDMCP_ERR_CAP_UNAVAIL, "GetCreatorExperiences capability unavailable");
    }

    // ---- object.setScriptExperience ------------------------------------------------

    IDMCPGateResult rlv_script_experience(const LLViewerObject* root)
    {
        IDMCPGateResult g = rlvEdit(root);
        if (!g.allowed) return g;
        // As the script editor, which won't save a script in a locked attachment.
        if (IDMCPRlvGate::isEnabled() && root && gRlvAttachmentLocks.isLockedAttachment(root))
        {
            return IDMCPRlvGate::deny(RLV_BHVR_DETACH, "detach");
        }
        return IDMCPRlvGate::checkBehaviour(RLV_BHVR_VIEWSCRIPT, "viewscript");
    }

    IDMCPGateResult gate_script_experience(const boost::json::object& args, IDMCPGatePhase)
    {
        return rlv_script_experience(findRoot(args));
    }

    struct ScriptState
    {
        bool        running = false;
        bool        mono    = false;
        std::string target;   // lsl2, mono, luau or lsl-luau
    };

    struct ScriptStateWaiter
    {
        std::weak_ptr<Job>                      owner;
        LLUUID                                  object_id;
        LLUUID                                  item_id;
        std::function<void(const ScriptState&)> on_reply;
    };
    std::vector<ScriptStateWaiter> g_script_state_waiters;

    // Sends GetScriptRunning for the script item_id in prim. on_reply runs once, for
    // the first reply about that script, and only while owner is alive and
    // unfinished. Returns false when there is no region to ask.
    bool request_script_state(const std::weak_ptr<Job>& owner, LLViewerObject* prim, const LLUUID& item_id,
                              std::function<void(const ScriptState&)> on_reply)
    {
        if (!prim || !prim->getRegion()) return false;
        g_script_state_waiters.erase(
            std::remove_if(g_script_state_waiters.begin(), g_script_state_waiters.end(),
                           [](const ScriptStateWaiter& w)
                           {
                               std::shared_ptr<Job> j = w.owner.lock();
                               return !j || j->finished();
                           }),
            g_script_state_waiters.end());
        g_script_state_waiters.push_back({ owner, prim->getID(), item_id, std::move(on_reply) });

        LLMessageSystem* msg = gMessageSystem;
        msg->newMessageFast(_PREHASH_GetScriptRunning);
        msg->nextBlockFast(_PREHASH_Script);
        msg->addUUIDFast(_PREHASH_ObjectID, prim->getID());
        msg->addUUIDFast(_PREHASH_ItemID, item_id);
        msg->sendReliable(prim->getRegion()->getHost());
        return true;
    }

    // The experience is only set when a script compiles, so this downloads the
    // script's source and recompiles it with the new experience, as saving it
    // from the script editor does. Like the editor, it asks the region for the
    // script's compiler and running state and keeps them unless told otherwise.
    class ExperienceJob : public Job
    {
    public:
        // An empty target or running == nullopt means keep the script's own.
        ExperienceJob(const IDMCPCallPtr& call, const Target& t, const LLUUID& item_id, const LLUUID& experience_id,
                      const std::string& target, std::optional<bool> running)
            : Job(call, ADD_LIMIT), mRootId(t.root->getID()), mPrimId(t.prim->getID()), mLink(t.link),
              mItemId(item_id), mExperienceId(experience_id), mTarget(target), mRunning(running)
        {
        }

        void begin(const std::weak_ptr<ExperienceJob>& self)
        {
            mSelf = self;
            LLViewerObject* prim = gObjectList.findObject(mPrimId);
            if (prim) mFetch.start(prim);
            if (mTarget.empty() || !mRunning.has_value())
            {
                mStatePending = request_script_state(self, prim, mItemId,
                                                     [this](const ScriptState& s) { onScriptState(s); });
            }
            if (mExperienceId.isNull()) return;

            mExperiencesPending = fetch_creator_experiences([self](bool ok, const std::vector<LLUUID>& ids)
            {
                std::shared_ptr<ExperienceJob> job = self.lock();
                if (!job) return;
                job->mExperiencesPending = false;
                job->mExperiencesFailed  = !ok;
                job->mAllowed            = ids;
            });
            mExperiencesFailed = !mExperiencesPending;
        }

    protected:
        void tick(F64) override
        {
            if (mStep != Step::Listing) return;   // the download and upload callbacks finish the job

            LLViewerObject* prim = gObjectList.findObject(mPrimId);
            if (!prim || prim->isDead() || !prim->getRegion())
            {
                fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                return;
            }
            if (!mFetch.done()) return;
            mContentsArrived = true;
            if (mExperiencesPending) return;
            if (mFetch.failed())
            {
                fail(IDMCP_ERR_CAP_UNAVAIL, "the region couldn't send the object's contents; try again");
                return;
            }
            const LLViewerInventoryItem* item = find_item(mFetch.items(), mItemId);
            if (!item)
            {
                fail(IDMCP_ERR_NOT_FOUND, "that item isn't in the object's contents");
                return;
            }
            if (item->getType() != LLAssetType::AT_LSL_TEXT)
            {
                fail(IDMCP_ERR_INVALID_PARAMS, "that item isn't a script");
                return;
            }
            if (!gAgent.allowOperation(PERM_COPY, item->getPermissions(), GP_OBJECT_MANIPULATE) ||
                !gAgent.allowOperation(PERM_MODIFY, item->getPermissions(), GP_OBJECT_MANIPULATE))
            {
                fail(IDMCP_ERR_PERMISSION, "you need copy and modify permission on the script");
                return;
            }
            if (mExperienceId.notNull())
            {
                if (mExperiencesFailed)
                {
                    fail(IDMCP_ERR_CAP_UNAVAIL, "couldn't fetch the experiences you can use; try again");
                    return;
                }
                if (std::find(mAllowed.begin(), mAllowed.end(), mExperienceId) == mAllowed.end())
                {
                    fail(IDMCP_ERR_INVALID_PARAMS, "you can't add scripts to that experience; experience.list shows the ones you can");
                    return;
                }
            }
            if (mStatePending) return;
            if (mTarget.empty() || !mRunning.has_value())
            {
                fail(IDMCP_ERR_CAP_UNAVAIL, "the region didn't report the script's state; try again");
                return;
            }
            mName = item->getName();
            const LLUUID owner_id = item->getPermissions().getOwner();
            const LLUUID asset_id = item->getAssetUUID();
            mFetch.stop();

            mStep = Step::Downloading;
            std::weak_ptr<ExperienceJob> self = mSelf;
            gAssetStorage->getInvItemAsset(
                prim->getRegion()->getHost(), gAgentID, gAgentSessionID, owner_id, mPrimId, mItemId, asset_id,
                LLAssetType::AT_LSL_TEXT,
                [self](const LLUUID& asset_uuid, LLAssetType::EType type, void*, S32 status, LLExtStat)
                {
                    std::shared_ptr<ExperienceJob> job = self.lock();
                    if (!job || job->finished()) return;
                    if (status != 0)
                    {
                        job->fail(IDMCP_ERR_NOT_FOUND, "couldn't download the script's source");
                        return;
                    }
                    LLFileSystem file(asset_uuid, type, LLFileSystem::READ);
                    std::string source(file.getSize(), '\0');
                    if (!source.empty()) file.read((U8*)source.data(), (S32)source.size());
                    while (!source.empty() && source.back() == '\0') source.pop_back();
                    job->upload(source);
                },
                nullptr, true);
        }

        void teardown() override { mFetch.stop(); }

        std::string timeoutMessage() const override
        {
            switch (mStep)
            {
            case Step::Listing:
                return mContentsArrived ? "the region didn't report the script's state in time; try again"
                                     : "the object's contents didn't arrive in time; try again";
            case Step::Downloading: return "the script's source didn't arrive in time; try again";
            default:                return "the script was sent but the region didn't answer in time; check it in the script editor";
            }
        }

    private:
        enum class Step { Listing, Downloading, Uploading };

        void onScriptState(const ScriptState& s)
        {
            mStatePending = false;
            if (mTarget.empty()) mTarget = s.target;
            if (!mRunning.has_value()) mRunning = s.running;
        }

        void upload(const std::string& source)
        {
            LLViewerObject* prim = gObjectList.findObject(mPrimId);
            if (!prim || prim->isDead() || !prim->getRegion())
            {
                fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                return;
            }
            // Commit point: a restriction may have arrived while the source downloaded.
            if (failIfDenied(rlv_script_experience(prim->getRootEdit()))) return;
            const std::string url = prim->getRegion()->getCapability("UpdateScriptTask");
            if (url.empty())
            {
                fail(IDMCP_ERR_CAP_UNAVAIL, "UpdateScriptTask capability unavailable");
                return;
            }

            mStep = Step::Uploading;
            std::weak_ptr<ExperienceJob> self = mSelf;
            LLResourceUploadInfo::ptr_t info = std::make_shared<LLScriptAssetUpload>(
                mPrimId, mItemId, mTarget, *mRunning, mExperienceId, source,
                [self](LLUUID, LLUUID, LLUUID, LLSD response)
                {
                    std::shared_ptr<ExperienceJob> job = self.lock();
                    if (job) job->succeed(job->result_data(response));
                },
                [self](LLUUID, LLUUID, LLSD, std::string reason) -> bool
                {
                    std::shared_ptr<ExperienceJob> job = self.lock();
                    if (job) job->fail(IDMCP_ERR_PERMISSION, "script upload failed: " + reason);
                    return false;
                });
            LLViewerAssetUpload::EnqueueInventoryUpload(url, info);
        }

        boost::json::object result_data(const LLSD& response) const
        {
            boost::json::object o;
            o["object_id"] = mRootId.asString();
            if (mLink) o["link"] = mLink;
            o["item_id"] = mItemId.asString();
            o["name"]    = mName;
            if (mExperienceId.notNull()) o["experience_id"] = mExperienceId.asString();
            else                         o["experience_id"] = nullptr;
            o["running"] = *mRunning;
            o["target"]  = mTarget;
            if (response.has("compiled")) o["compiled"] = response["compiled"].asBoolean();
            if (response.has("errors") && response["errors"].isArray())
            {
                boost::json::array errs;
                for (const LLSD& e : llsd::inArray(response["errors"]))
                {
                    boost::json::value ev;
                    ev = e.asString();
                    errs.push_back(std::move(ev));
                }
                o["errors"] = std::move(errs);
            }
            return o;
        }

        std::weak_ptr<ExperienceJob> mSelf;
        LLUUID              mRootId;
        LLUUID              mPrimId;
        S32                 mLink = 0;
        LLUUID              mItemId;
        LLUUID              mExperienceId;
        std::string         mTarget;
        std::optional<bool> mRunning;
        bool                mStatePending = false;
        bool                mContentsArrived = false;
        Step                mStep         = Step::Listing;
        std::string         mName;
        bool                mExperiencesPending = false;
        bool                mExperiencesFailed  = false;
        std::vector<LLUUID> mAllowed;
        ContentsFetch       mFetch;
    };

    void run_set_script_experience(const boost::json::object& args, const IDMCPCallPtr& call)
    {
        Target t;
        if (!resolve(args, call, t)) return;
        if (!requireModify(t, call)) return;
        const std::string item = argStr(args, "item_id");
        if (!isUuid(item))
        {
            idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "item_id must be a UUID");
            return;
        }
        const std::string exp = argStr(args, "experience_id");
        if (exp != "none" && !isUuid(exp))
        {
            idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "experience_id must be a UUID or \"none\"");
            return;
        }
        const std::string target = argStr(args, "target");
        if (!target.empty() && target != "lsl2" && target != "mono" && target != "luau" && target != "lsl-luau")
        {
            idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "target must be lsl2, mono, luau, or lsl-luau");
            return;
        }
        auto job = std::make_shared<ExperienceJob>(call, t, LLUUID(item), exp == "none" ? LLUUID::null : LLUUID(exp),
                                                   target,
                                                   args.contains("running") ? std::optional<bool>(argBool(args, "running", true))
                                                                            : std::nullopt);
        Job::launch(job);
        job->begin(job);
    }

    // ---- object.resetScripts, setScriptsRunning, getScriptsRunning -------------------

    constexpr F64 SCRIPTS_LIMIT  = 60.0;
    constexpr F64 STATE_LIMIT    = 8.0;
    constexpr F64 READBACK_DELAY = 1.0;

    // As the script editor's Reset and Running controls and the Contents tab's
    // Rename: edit rights, and no changes to the contents of a locked attachment.
    IDMCPGateResult rlv_edit_unlocked(const LLViewerObject* root)
    {
        IDMCPGateResult g = rlvEdit(root);
        if (!g.allowed) return g;
        if (IDMCPRlvGate::isEnabled() && root && gRlvAttachmentLocks.isLockedAttachment(root))
        {
            return IDMCPRlvGate::deny(RLV_BHVR_DETACH, "detach");
        }
        return g;
    }

    IDMCPGateResult gate_edit_unlocked(const boost::json::object& args, IDMCPGatePhase)
    {
        return rlv_edit_unlocked(findRoot(args));
    }

    enum class ScriptAction { Reset, SetRunning, Query };

    class ScriptJob : public Job
    {
    public:
        ScriptJob(const IDMCPCallPtr& call, const Target& t, ScriptAction action, bool running, const std::string& script)
            : Job(call, SCRIPTS_LIMIT), mAction(action), mRunning(running), mScript(script), mRootId(t.root->getID()),
              mLink(t.link)
        {
            if (t.link)
            {
                if (t.prim->flagScripted()) mPrims.push_back({ t.prim->getID(), t.link });
                return;
            }
            const std::vector<LLViewerObject*> links = linksOf(t.root);
            for (size_t i = 0; i < links.size(); ++i)
            {
                if (links[i]->flagScripted()) mPrims.push_back({ links[i]->getID(), (S32)i + 1 });
            }
        }

        void begin(const std::weak_ptr<ScriptJob>& self) { mSelf = self; }

    protected:
        void tick(F64 now) override
        {
            if (!gObjectList.findObject(mRootId))
            {
                fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                return;
            }
            switch (mStep)
            {
            case Step::Listing: list(); break;
            case Step::Settling:
                if (now >= mActedAt + READBACK_DELAY) readBack(now);
                break;
            case Step::Reading:
                if (mPending == 0 || now >= mStateDeadline) succeed(result());
                break;
            }
        }

        void teardown() override { mFetch.stop(); }

        std::string timeoutMessage() const override
        {
            return mStep == Step::Listing ? "the object's contents didn't arrive in time; try again"
                                          : "the region didn't report the scripts' state in time; try again";
        }

    private:
        enum class Step { Listing, Settling, Reading };

        struct Prim
        {
            LLUUID id;
            S32    link = 0;
        };

        struct Entry
        {
            S32                        link = 0;
            LLUUID                     prim_id;
            LLUUID                     item_id;
            std::string                name;
            std::optional<ScriptState> state;
        };

        bool matches(const LLViewerInventoryItem* item) const
        {
            if (item->getType() != LLAssetType::AT_LSL_TEXT) return false;
            if (mScript.empty()) return true;
            return item->getName() == mScript || (isUuid(mScript) && item->getUUID() == LLUUID(mScript));
        }

        void list()
        {
            if (mNext < mPrims.size())
            {
                const Prim& p = mPrims[mNext];
                LLViewerObject* prim = gObjectList.findObject(p.id);
                if (!prim || prim->isDead())
                {
                    fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                    return;
                }
                if (!mFetching)
                {
                    mFetching = true;
                    mFetch.start(prim);
                    return;
                }
                if (!mFetch.done()) return;
                if (mFetch.failed())
                {
                    fail(IDMCP_ERR_CAP_UNAVAIL, "the region couldn't send the object's contents; try again");
                    return;
                }
                for (const LLPointer<LLViewerInventoryItem>& item : mFetch.items())
                {
                    if (!matches(item.get())) continue;
                    if (mAction != ScriptAction::Query &&
                        !gAgent.allowOperation(PERM_MODIFY, item->getPermissions(), GP_OBJECT_MANIPULATE))
                    {
                        boost::json::object s;
                        s["name"]   = item->getName();
                        s["reason"] = "no modify";
                        mSkipped.push_back(std::move(s));
                        continue;
                    }
                    mEntries.push_back({ p.link, p.id, item->getUUID(), item->getName(), std::nullopt });
                }
                mFetch.stop();
                mFetching = false;
                ++mNext;
                return;
            }

            if (mEntries.empty())
            {
                if (!mSkipped.empty())
                {
                    boost::json::object data;
                    data["skipped"] = mSkipped;
                    fail(IDMCP_ERR_PERMISSION, "you can't modify any of the matching scripts", std::move(data));
                }
                else
                {
                    fail(IDMCP_ERR_NOT_FOUND, mScript.empty() ? "the object has no scripts"
                                                              : "no script by that name or id in the object");
                }
                return;
            }
            if (mAction == ScriptAction::Query)
            {
                readBack(LLTimer::getTotalSeconds());
                return;
            }
            act();
        }

        void act()
        {
            // Commit point: a restriction may have arrived while the contents downloaded.
            if (failIfDenied(rlv_edit_unlocked(gObjectList.findObject(mRootId)))) return;
            LLMessageSystem* msg = gMessageSystem;
            for (const Entry& e : mEntries)
            {
                LLViewerObject* prim = gObjectList.findObject(e.prim_id);
                if (!prim || prim->isDead() || !prim->getRegion())
                {
                    fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                    return;
                }
                msg->newMessageFast(mAction == ScriptAction::Reset ? _PREHASH_ScriptReset : _PREHASH_SetScriptRunning);
                msg->nextBlockFast(_PREHASH_AgentData);
                msg->addUUIDFast(_PREHASH_AgentID, gAgent.getID());
                msg->addUUIDFast(_PREHASH_SessionID, gAgent.getSessionID());
                msg->nextBlockFast(_PREHASH_Script);
                msg->addUUIDFast(_PREHASH_ObjectID, e.prim_id);
                msg->addUUIDFast(_PREHASH_ItemID, e.item_id);
                if (mAction == ScriptAction::SetRunning) msg->addBOOLFast(_PREHASH_Running, mRunning);
                msg->sendReliable(prim->getRegion()->getHost());
            }
            mActedAt = LLTimer::getTotalSeconds();
            mStep    = Step::Settling;
        }

        void readBack(F64 now)
        {
            mStep          = Step::Reading;
            mStateDeadline = now + STATE_LIMIT;
            mDeadline      = std::max(mDeadline, mStateDeadline + 1.0);
            for (size_t i = 0; i < mEntries.size(); ++i)
            {
                LLViewerObject* prim = gObjectList.findObject(mEntries[i].prim_id);
                if (request_script_state(mSelf, prim, mEntries[i].item_id,
                                         [this, i](const ScriptState& s)
                                         {
                                             mEntries[i].state = s;
                                             --mPending;
                                         }))
                {
                    ++mPending;
                }
            }
        }

        boost::json::object result() const
        {
            boost::json::array scripts;
            for (const Entry& e : mEntries)
            {
                boost::json::object s;
                s["link"]      = e.link;
                s["object_id"] = e.prim_id.asString();
                s["item_id"]   = e.item_id.asString();
                s["name"]      = e.name;
                if (e.state)
                {
                    s["running"] = e.state->running;
                    s["mono"]    = e.state->mono;
                }
                else
                {
                    s["running"] = nullptr;
                }
                scripts.push_back(std::move(s));
            }
            boost::json::object out;
            out["object_id"] = mRootId.asString();
            if (mLink) out["link"] = mLink;
            out["scripts"] = std::move(scripts);
            if (mAction == ScriptAction::Reset) out["reset"] = (S64)mEntries.size();
            if (!mSkipped.empty()) out["skipped"] = mSkipped;
            return out;
        }

        std::weak_ptr<ScriptJob> mSelf;
        ScriptAction             mAction;
        bool                     mRunning = false;
        std::string              mScript;
        LLUUID                   mRootId;
        S32                      mLink = 0;
        std::vector<Prim>        mPrims;
        size_t                   mNext     = 0;
        bool                     mFetching = false;
        ContentsFetch            mFetch;
        std::vector<Entry>       mEntries;
        boost::json::array       mSkipped;
        Step                     mStep          = Step::Listing;
        F64                      mActedAt       = 0.0;
        F64                      mStateDeadline = 0.0;
        S32                      mPending       = 0;
    };

    void run_scripts(const boost::json::object& args, const IDMCPCallPtr& call, ScriptAction action)
    {
        Target t;
        if (!resolve(args, call, t)) return;
        if (action == ScriptAction::SetRunning && !(args.contains("running") && args.at("running").is_bool()))
        {
            idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "running must be true or false");
            return;
        }
        auto job = std::make_shared<ScriptJob>(call, t, action, argBool(args, "running", false), argStr(args, "script"));
        Job::launch(job);
        job->begin(job);
    }

    // ---- items inside a prim: notecard.* and script.* with object_id, object.renameContents ----

    constexpr F64 ASSET_LIMIT   = 45.0;
    constexpr F64 RENAME_LIMIT  = 25.0;
    constexpr F64 RENAME_VERIFY = 5.0;

    std::string strip_nulls(std::string s)
    {
        while (!s.empty() && s.back() == '\0') s.pop_back();
        return s;
    }

    std::string read_cached_asset(const LLUUID& asset_id, LLAssetType::EType type)
    {
        LLFileSystem file(asset_id, type, LLFileSystem::READ);
        std::string raw(file.getSize(), '\0');
        if (!raw.empty()) file.read((U8*)raw.data(), (S32)raw.size());
        return raw;
    }

    // As the Contents tab's Open (llpanelobjectinventory.cpp:600-613), plus edit rights.
    IDMCPGateResult rlv_prim_asset(const LLViewerObject* root, bool script)
    {
        IDMCPGateResult g = rlv_edit_unlocked(root);
        if (!g.allowed) return g;
        return script ? IDMCPRlvGate::checkBehaviour(RLV_BHVR_VIEWSCRIPT, "viewscript")
                      : IDMCPRlvGate::checkBehaviour(RLV_BHVR_VIEWNOTE, "viewnote");
    }

    // An item by id or, failing that, by exact name.
    const LLViewerInventoryItem* find_item_spec(const std::vector<LLPointer<LLViewerInventoryItem>>& items,
                                                const std::string& spec)
    {
        if (isUuid(spec))
        {
            if (const LLViewerInventoryItem* item = find_item(items, LLUUID(spec))) return item;
        }
        for (const LLPointer<LLViewerInventoryItem>& item : items)
        {
            if (item->getName() == spec) return item.get();
        }
        return nullptr;
    }

    // Reads or writes a notecard or script inside a prim, as the notecard and
    // script editors do when opened from the Contents tab. A script write keeps
    // the script's running state and experience, and its compiler unless given one.
    class PrimAssetJob : public Job
    {
    public:
        PrimAssetJob(const IDMCPCallPtr& call, const Target& t, PrimAsset kind, const std::string& item,
                     const boost::json::object& args, const std::string& target)
            : Job(call, ASSET_LIMIT), mRootId(t.root->getID()), mPrimId(t.prim->getID()), mLink(t.link),
              mKind(kind), mItem(item), mArgs(args), mText(argStr(args, "text")), mTarget(target)
        {
        }

        void begin(const std::weak_ptr<PrimAssetJob>& self)
        {
            mSelf = self;
            if (LLViewerObject* p = gObjectList.findObject(mPrimId)) mFetch.start(p);
        }

    protected:
        void tick(F64) override
        {
            if (mStep == Step::Downloading || mStep == Step::Uploading) return;   // the callbacks finish the job

            LLViewerObject* prim = gObjectList.findObject(mPrimId);
            if (!prim || prim->isDead() || !prim->getRegion())
            {
                fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                return;
            }
            if (mStep == Step::Listing)
            {
                list(prim);
                return;
            }
            if (!mStatePending && !mExperiencePending) uploadScript(prim);
        }

        void teardown() override { mFetch.stop(); }

        std::string timeoutMessage() const override
        {
            switch (mStep)
            {
            case Step::Listing:     return "the object's contents didn't arrive in time; try again";
            case Step::Settings:    return "the region didn't report the script's state and experience in time; try again";
            case Step::Downloading: return "the item didn't download in time; try again";
            default:                return "the item was sent but the region didn't answer in time; read it back to check";
            }
        }

    private:
        enum class Step { Listing, Settings, Downloading, Uploading };

        bool isScript() const { return mKind == PrimAsset::ReadScript || mKind == PrimAsset::WriteScript; }
        bool isWrite() const { return mKind == PrimAsset::WriteNotecard || mKind == PrimAsset::WriteScript; }

        void list(LLViewerObject* prim)
        {
            if (!mFetch.done()) return;
            if (mFetch.failed())
            {
                fail(IDMCP_ERR_CAP_UNAVAIL, "the region couldn't send the object's contents; try again");
                return;
            }
            const LLViewerInventoryItem* item = find_item_spec(mFetch.items(), mItem);
            if (!item)
            {
                fail(IDMCP_ERR_NOT_FOUND, "no item by that name or id in the object's contents");
                return;
            }
            const bool script = isScript();
            if (item->getType() != (script ? LLAssetType::AT_LSL_TEXT : LLAssetType::AT_NOTECARD))
            {
                fail(IDMCP_ERR_INVALID_PARAMS, script ? "that item isn't a script" : "that item isn't a notecard");
                return;
            }
            // As LLLiveLSLEditor::loadAsset, LLPreviewNotecard::loadAsset and LLPreview::canModify.
            const LLPermissions& perm = item->getPermissions();
            const bool can_copy   = gAgent.allowOperation(PERM_COPY, perm, GP_OBJECT_MANIPULATE);
            const bool can_modify = gAgent.allowOperation(PERM_MODIFY, perm, GP_OBJECT_MANIPULATE);
            if (script && !(can_copy && can_modify))
            {
                fail(IDMCP_ERR_PERMISSION, "you need copy and modify permission on the script");
                return;
            }
            if (!script && !isWrite() && !can_copy)
            {
                fail(IDMCP_ERR_PERMISSION, "you need copy permission on the notecard");
                return;
            }
            if (isWrite() && !(prim->permModify() && can_modify))
            {
                fail(IDMCP_ERR_PERMISSION, script ? "you need modify permission on the object and the script"
                                                  : "you need modify permission on the object and the notecard");
                return;
            }
            mItemId  = item->getUUID();
            mName    = item->getName();
            mOwnerId = perm.getOwner();
            mAssetId = item->getAssetUUID();
            mFetch.stop();
            // Commit point: a restriction may have arrived while the contents loaded.
            if (failIfDenied(rlv_prim_asset(prim->getRootEdit(), script))) return;

            switch (mKind)
            {
            case PrimAsset::ReadNotecard:
            case PrimAsset::ReadScript:    download(prim); break;
            case PrimAsset::WriteNotecard:
                if (mArgs.contains("embedded_item_ids")) uploadNotecard(prim, std::string());
                else                                      download(prim);
                break;
            case PrimAsset::WriteScript:   readScriptSettings(prim); break;
            }
        }

        void download(LLViewerObject* prim)
        {
            if (!isScript() && mAssetId.isNull())
            {
                downloaded(std::string());   // a notecard that was never saved, as the notecard editor shows it
                return;
            }
            mStep = Step::Downloading;
            std::weak_ptr<PrimAssetJob> self = mSelf;
            gAssetStorage->getInvItemAsset(
                prim->getRegion()->getHost(), gAgentID, gAgentSessionID, mOwnerId, mPrimId, mItemId, mAssetId,
                isScript() ? LLAssetType::AT_LSL_TEXT : LLAssetType::AT_NOTECARD,
                [self](const LLUUID& asset_uuid, LLAssetType::EType type, void*, S32 status, LLExtStat)
                {
                    std::shared_ptr<PrimAssetJob> job = self.lock();
                    if (!job || job->finished()) return;
                    if (status != 0)
                    {
                        job->fail(IDMCP_ERR_NOT_FOUND,
                                  job->mKind == PrimAsset::WriteNotecard
                                      ? "couldn't read the notecard's current contents; pass embedded_item_ids to write without them"
                                      : "couldn't download the item");
                        return;
                    }
                    job->downloaded(read_cached_asset(asset_uuid, type));
                },
                nullptr, true);
        }

        void downloaded(const std::string& raw)
        {
            if (mKind != PrimAsset::WriteNotecard)
            {
                finishRead(raw);
                return;
            }
            LLViewerObject* prim = gObjectList.findObject(mPrimId);
            if (!prim || prim->isDead() || !prim->getRegion())
            {
                fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                return;
            }
            if (failIfDenied(rlv_prim_asset(prim->getRootEdit(), false))) return;
            uploadNotecard(prim, raw);
        }

        void finishRead(const std::string& raw)
        {
            boost::json::object o;
            if (isScript()) o["text"] = strip_nulls(raw);
            else            o = notecardFromAsset(raw);
            addIds(o);
            succeed(std::move(o));
        }

        void uploadNotecard(LLViewerObject* prim, const std::string& current_raw)
        {
            std::string asset, error;
            int code = 0;
            if (!notecardToAsset(mArgs, current_raw, asset, code, error))
            {
                fail(code, error);
                return;
            }
            const std::string url = prim->getRegion()->getCapability("UpdateNotecardTaskInventory");
            if (url.empty())
            {
                fail(IDMCP_ERR_CAP_UNAVAIL, "UpdateNotecardTaskInventory capability unavailable");
                return;
            }
            mStep = Step::Uploading;
            std::weak_ptr<PrimAssetJob> self = mSelf;
            LLResourceUploadInfo::ptr_t info = std::make_shared<LLBufferedAssetUploadInfo>(
                mPrimId, mItemId, LLAssetType::AT_NOTECARD, asset,
                [self](LLUUID, LLUUID, LLUUID new_asset_id, LLSD response)
                {
                    if (std::shared_ptr<PrimAssetJob> job = self.lock()) job->finishWrite(new_asset_id, response);
                },
                [self](LLUUID, LLUUID, LLSD, std::string reason) -> bool
                {
                    std::shared_ptr<PrimAssetJob> job = self.lock();
                    if (job) job->fail(IDMCP_ERR_PERMISSION, "notecard upload failed: " + reason);
                    return false;
                });
            LLViewerAssetUpload::EnqueueInventoryUpload(url, info);
        }

        // The running state and compiler from GetScriptRunning, and the experience
        // from the request LLExperienceCache::fetchAssociatedExperience makes. That
        // call drops its callback when the region reports a null experience, so it isn't used.
        void readScriptSettings(LLViewerObject* prim)
        {
            mStep = Step::Settings;
            mStatePending = request_script_state(mSelf, prim, mItemId, [this](const ScriptState& s)
            {
                mStatePending = false;
                mRunning      = s.running;
                if (mTarget.empty()) mTarget = s.target;
            });
            if (!mStatePending)
            {
                fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                return;
            }
            const std::string url = prim->getRegion()->getCapability("GetMetadata");
            if (url.empty()) return;   // the region has no experiences

            LLSD fields = LLSD::emptyArray();
            fields.append("experience");
            LLSD body;
            body["object-id"] = mPrimId;
            body["item-id"]   = mItemId;
            body["fields"]    = fields;
            mExperiencePending = true;
            std::weak_ptr<PrimAssetJob> self = mSelf;
            LLCoreHttpUtil::HttpCoroutineAdapter::callbackHttpPost(url, body,
                [self](const LLSD& result)
                {
                    std::shared_ptr<PrimAssetJob> job = self.lock();
                    if (!job || job->finished()) return;
                    job->mExperienceId      = result["experience"].asUUID();
                    job->mExperiencePending = false;
                },
                [self](const LLSD&)
                {
                    std::shared_ptr<PrimAssetJob> job = self.lock();
                    if (job) job->fail(IDMCP_ERR_CAP_UNAVAIL, "couldn't read the script's experience; try again");
                });
        }

        void uploadScript(LLViewerObject* prim)
        {
            // Commit point: a restriction may have arrived while the script's settings loaded.
            if (failIfDenied(rlv_prim_asset(prim->getRootEdit(), true))) return;
            const std::string url = prim->getRegion()->getCapability("UpdateScriptTask");
            if (url.empty())
            {
                fail(IDMCP_ERR_CAP_UNAVAIL, "UpdateScriptTask capability unavailable");
                return;
            }
            mStep = Step::Uploading;
            std::weak_ptr<PrimAssetJob> self = mSelf;
            LLResourceUploadInfo::ptr_t info = std::make_shared<LLScriptAssetUpload>(
                mPrimId, mItemId, mTarget, mRunning, mExperienceId, mText,
                [self](LLUUID, LLUUID, LLUUID new_asset_id, LLSD response)
                {
                    if (std::shared_ptr<PrimAssetJob> job = self.lock()) job->finishWrite(new_asset_id, response);
                },
                [self](LLUUID, LLUUID, LLSD, std::string reason) -> bool
                {
                    std::shared_ptr<PrimAssetJob> job = self.lock();
                    if (job) job->fail(IDMCP_ERR_PERMISSION, "script upload failed: " + reason);
                    return false;
                });
            LLViewerAssetUpload::EnqueueInventoryUpload(url, info);
        }

        void finishWrite(const LLUUID& new_asset_id, const LLSD& response)
        {
            // A task upload leaves the prim's copy of the item on the old asset.
            if (LLViewerObject* prim = gObjectList.findObject(mPrimId)) prim->dirtyInventory();
            boost::json::object o;
            o["accepted"]     = true;
            o["new_asset_id"] = new_asset_id.asString();
            if (isScript())
            {
                o["running"] = mRunning;
                o["target"]  = mTarget;
                if (mExperienceId.notNull()) o["experience_id"] = mExperienceId.asString();
                else                         o["experience_id"] = nullptr;
                if (response.has("compiled")) o["compiled"] = response["compiled"].asBoolean();
                if (response.has("errors") && response["errors"].isArray())
                {
                    boost::json::array errs;
                    for (const LLSD& e : llsd::inArray(response["errors"]))
                    {
                        boost::json::value ev;
                        ev = e.asString();
                        errs.push_back(std::move(ev));
                    }
                    o["errors"] = std::move(errs);
                }
            }
            addIds(o);
            succeed(std::move(o));
        }

        void addIds(boost::json::object& o) const
        {
            o["object_id"] = mRootId.asString();
            if (mLink) o["link"] = mLink;
            o["item_id"] = mItemId.asString();
            o["name"]    = mName;
        }

        std::weak_ptr<PrimAssetJob> mSelf;
        LLUUID        mRootId;
        LLUUID        mPrimId;
        S32           mLink = 0;
        PrimAsset     mKind;
        std::string   mItem;
        boost::json::object mArgs;
        std::string   mText;
        std::string   mTarget;   // script writes: empty keeps the script's own
        Step          mStep = Step::Listing;
        LLUUID        mItemId;
        std::string   mName;
        LLUUID        mOwnerId;
        LLUUID        mAssetId;
        bool          mRunning           = false;
        LLUUID        mExperienceId;
        bool          mStatePending      = false;
        bool          mExperiencePending = false;
        ContentsFetch mFetch;
    };

    class RenameJob : public Job
    {
    public:
        RenameJob(const IDMCPCallPtr& call, const Target& t, const std::string& item, const std::string& new_name)
            : Job(call, RENAME_LIMIT), mRootId(t.root->getID()), mPrimId(t.prim->getID()), mLink(t.link),
              mItem(item), mName(new_name)
        {
        }

        void begin()
        {
            if (LLViewerObject* p = gObjectList.findObject(mPrimId)) mFetch.start(p);
        }

    protected:
        void tick(F64 now) override
        {
            LLViewerObject* prim = gObjectList.findObject(mPrimId);
            if (!prim || prim->isDead() || !prim->getRegion())
            {
                fail(IDMCP_ERR_NOT_FOUND, "the object is gone (deleted, taken or out of range)");
                return;
            }
            if (mStep == Step::Listing)
            {
                list(prim, now);
                return;
            }
            if (mFetch.done() && !mFetch.failed() && confirm(mFetch.items()))
            {
                succeed(result());
                return;
            }
            if (now >= mVerifyUntil)
            {
                boost::json::object data = result();
                data.erase("item_id_changed");
                data["item_id"] = mOldId.asString();
                fail(IDMCP_ERR_TIMEOUT, "the rename was sent but the region didn't confirm it within 5 s; check object.contents",
                     std::move(data));
                return;
            }
            if (mFetch.done() && now - mFetchedAt >= REFETCH_GAP)
            {
                mFetchedAt = now;
                mFetch.start(prim);
            }
        }

        void teardown() override { mFetch.stop(); }

        std::string timeoutMessage() const override
        {
            if (mStep == Step::Listing) return "the object's contents didn't arrive in time; try again";
            return "the rename was sent but the region didn't confirm it in time; check object.contents";
        }

    private:
        enum class Step { Listing, Verifying };

        // LLTaskInvFVBridge::renameItem (llpanelobjectinventory.cpp:324-347).
        void list(LLViewerObject* prim, F64 now)
        {
            if (!mFetch.done()) return;
            if (mFetch.failed())
            {
                fail(IDMCP_ERR_CAP_UNAVAIL, "the region couldn't send the object's contents; try again");
                return;
            }
            const LLViewerInventoryItem* item = find_item_spec(mFetch.items(), mItem);
            if (!item)
            {
                fail(IDMCP_ERR_NOT_FOUND, "no item by that name or id in the object's contents");
                return;
            }
            if (!prim->permModify() ||
                !gAgent.allowOperation(PERM_MODIFY, item->getPermissions(), GP_OBJECT_MANIPULATE))
            {
                fail(IDMCP_ERR_PERMISSION, "you need modify permission on the object and the item");
                return;
            }
            // Commit point: a restriction may have arrived while the contents loaded.
            if (failIfDenied(rlv_edit_unlocked(prim->getRootEdit()))) return;

            LLPointer<LLViewerInventoryItem> copy = new LLViewerInventoryItem(item);
            copy->rename(mName);
            mOldId   = item->getUUID();
            mOldName = item->getName();
            mType    = item->getType();
            mName    = copy->getName();   // as the region will store it
            mFetch.stop();
            prim->updateInventory(copy.get(), TASK_INVENTORY_ITEM_KEY, false);

            mStep        = Step::Verifying;
            mVerifyUntil = std::min(now + RENAME_VERIFY, mDeadline - 0.5);
            mFetchedAt   = now;
            mFetch.start(prim);
        }

        // The region may give a renamed item a new id, so a new item of the same
        // type and the new name counts once the old id is gone.
        bool confirm(const std::vector<LLPointer<LLViewerInventoryItem>>& items)
        {
            if (const LLViewerInventoryItem* same = find_item(items, mOldId))
            {
                if (same->getName() != mName) return false;
                mNewId = mOldId;
                return true;
            }
            for (const LLPointer<LLViewerInventoryItem>& item : items)
            {
                if (item->getType() == mType && item->getName() == mName)
                {
                    mNewId = item->getUUID();
                    return true;
                }
            }
            return false;
        }

        boost::json::object result() const
        {
            boost::json::object o;
            o["object_id"] = mRootId.asString();
            if (mLink) o["link"] = mLink;
            o["item_id"]         = mNewId.asString();
            o["old_name"]        = mOldName;
            o["name"]            = mName;
            o["item_id_changed"] = mNewId != mOldId;
            return o;
        }

        LLUUID             mRootId;
        LLUUID             mPrimId;
        S32                mLink = 0;
        std::string        mItem;
        std::string        mName;
        Step               mStep = Step::Listing;
        LLUUID             mOldId;
        LLUUID             mNewId;
        std::string        mOldName;
        LLAssetType::EType mType        = LLAssetType::AT_NONE;
        F64                mVerifyUntil = 0.0;
        F64                mFetchedAt   = 0.0;
        ContentsFetch      mFetch;
    };

    void run_rename_contents(const boost::json::object& args, const IDMCPCallPtr& call)
    {
        const std::string item     = argStr(args, "item");
        const std::string new_name = argStr(args, "new_name");
        if (item.empty())
        {
            idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "item (a name or item_id from object.contents) is required");
            return;
        }
        if (new_name.empty())
        {
            idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "new_name must not be empty");
            return;
        }
        Target t;
        if (!resolve(args, call, t)) return;
        if (!requireModify(t, call)) return;
        auto job = std::make_shared<RenameJob>(call, t, item, new_name);
        Job::launch(job);
        job->begin();
    }
}

IDMCPGateResult idmcp_obj::gatePrimAsset(const boost::json::object& args, bool script)
{
    return rlv_prim_asset(findRoot(args), script);
}

void idmcp_obj::runPrimAsset(const boost::json::object& args, const IDMCPCallPtr& call, PrimAsset kind)
{
    if (args.contains("item_id"))
    {
        idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "pass item_id, or object_id with item, not both");
        return;
    }
    const std::string item = argStr(args, "item");
    if (item.empty())
    {
        idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "item (a name or item_id from object.contents) is required with object_id");
        return;
    }
    const std::string target = kind == PrimAsset::WriteScript ? argStr(args, "target") : std::string();
    if (!target.empty() && target != "lsl2" && target != "mono" && target != "luau" && target != "lsl-luau")
    {
        idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "target must be lsl2, mono, luau, or lsl-luau");
        return;
    }
    Target t;
    if (!resolve(args, call, t)) return;
    auto job = std::make_shared<PrimAssetJob>(call, t, kind, item, args, target);
    Job::launch(job);
    job->begin(job);
}

boost::json::object idmcp_obj::notecardFromAsset(const std::string& raw)
{
    boost::json::object o;
    LLNotecard nc;
    std::istringstream iss(raw);
    boost::json::array embedded;
    if (nc.importStream(iss))
    {
        const auto& items = nc.getItems();
        const LLWString text = utf8str_to_wstring(strip_nulls(nc.getText()));
        LLWString shown;
        for (llwchar c : text)
        {
            const S64 index = (S64)c - (S64)LLTextEditor::FIRST_EMBEDDED_CHAR;
            if (index >= 0 && index < (S64)items.size())
            {
                shown += utf8str_to_wstring("{{item:" + std::to_string(index) + "}}");
            }
            else
            {
                shown += c;
            }
        }
        o["text"] = wstring_to_utf8str(shown);
        for (size_t i = 0; i < items.size(); ++i)
        {
            boost::json::object e;
            e["index"]   = (std::int64_t)i;
            e["item_id"] = items[i]->getUUID().asString();
            e["name"]    = items[i]->getName();
            e["type"]    = LLAssetType::lookupHumanReadable(items[i]->getType());
            embedded.push_back(std::move(e));
        }
    }
    else
    {
        o["text"] = strip_nulls(raw);
    }
    o["has_embedded_items"] = !embedded.empty();
    o["embedded_items"]     = std::move(embedded);
    return o;
}

bool idmcp_obj::notecardToAsset(const boost::json::object& args, const std::string& current_raw,
                                std::string& asset, int& code, std::string& error)
{
    std::vector<LLPointer<LLInventoryItem>> items;
    auto ids = args.find("embedded_item_ids");
    if (ids != args.end())
    {
        if (!ids->value().is_array())
        {
            code  = IDMCP_ERR_INVALID_PARAMS;
            error = "embedded_item_ids must be an array of inventory item ids";
            return false;
        }
        const boost::json::array& list = ids->value().as_array();
        if (list.size() > (size_t)LLTextEditor::MAX_EMBEDDED_ITEMS)
        {
            code  = IDMCP_ERR_INVALID_PARAMS;
            error = "too many embedded items";
            return false;
        }
        for (const boost::json::value& v : list)
        {
            const std::string spec = v.is_string() ? std::string(v.as_string().c_str()) : std::string();
            if (!isUuid(spec))
            {
                code  = IDMCP_ERR_INVALID_PARAMS;
                error = "embedded_item_ids must be an array of inventory item ids";
                return false;
            }
            LLViewerInventoryItem* item = agentItem(LLUUID(spec));
            if (!item)
            {
                code  = IDMCP_ERR_NOT_FOUND;
                error = spec + " is not in your inventory";
                return false;
            }
            if (inLibrary(item->getUUID()) || inTrash(item->getUUID()))
            {
                code  = IDMCP_ERR_INVALID_PARAMS;
                error = item->getName() + " is in the Library or the Trash; copy it into your inventory first";
                return false;
            }
            if (!item->isFinished())
            {
                code  = IDMCP_ERR_NOT_FOUND;
                error = item->getName() + " hasn't finished loading; try again";
                return false;
            }
            switch (item->getType())
            {
            case LLAssetType::AT_CALLINGCARD:
            case LLAssetType::AT_TEXTURE:
            case LLAssetType::AT_SOUND:
            case LLAssetType::AT_LANDMARK:
            case LLAssetType::AT_LSL_TEXT:
            case LLAssetType::AT_CLOTHING:
            case LLAssetType::AT_OBJECT:
            case LLAssetType::AT_NOTECARD:
            case LLAssetType::AT_BODYPART:
            case LLAssetType::AT_ANIMATION:
            case LLAssetType::AT_GESTURE:
            case LLAssetType::AT_MESH:
            case LLAssetType::AT_MATERIAL:
                break;
            default:
                code  = IDMCP_ERR_INVALID_PARAMS;
                error = item->getName() + " is a type a notecard can't hold";
                return false;
            }
            if ((item->getPermissions().getMaskNextOwner() & PERM_ITEM_UNRESTRICTED) != PERM_ITEM_UNRESTRICTED)
            {
                code  = IDMCP_ERR_PERMISSION;
                error = item->getName() + " has next-owner permissions that don't allow copy, modify and transfer";
                return false;
            }
            items.push_back(item);
        }
    }
    else if (!current_raw.empty())
    {
        LLNotecard current;
        std::istringstream iss(current_raw);
        if (current.importStream(iss)) items = current.getItems();
    }

    // As LLEmbeddedItems::removeUnusedChars: items no marker points at are dropped and the rest renumbered.
    const std::string text = argStr(args, "text");
    std::set<size_t> used;
    std::string out;
    for (int pass = 0; pass < 2; ++pass)
    {
        std::map<size_t, size_t> renumber;
        size_t next = 0;
        for (size_t old : used) renumber[old] = next++;
        out.clear();
        size_t pos = 0;
        while (pos < text.size())
        {
            const size_t open = text.find("{{item:", pos);
            if (open == std::string::npos) break;
            size_t digits = open + 7, n = 0;
            while (digits < text.size() && digits < open + 14 && std::isdigit((unsigned char)text[digits]))
            {
                n = n * 10 + (size_t)(text[digits] - '0');
                ++digits;
            }
            if (digits == open + 7 || text.compare(digits, 2, "}}") != 0)
            {
                out.append(text, pos, open + 7 - pos);
                pos = open + 7;
                continue;
            }
            if (n >= items.size())
            {
                code  = IDMCP_ERR_INVALID_PARAMS;
                error = "{{item:" + std::to_string(n) + "}} has no embedded item; the notecard has " +
                        std::to_string(items.size());
                return false;
            }
            out.append(text, pos, open - pos);
            if (pass == 0) used.insert(n);
            else out += wstring_to_utf8str(LLWString(1, LLTextEditor::FIRST_EMBEDDED_CHAR + (llwchar)renumber[n]));
            pos = digits + 2;
        }
        out.append(text, pos, std::string::npos);
    }
    std::vector<LLPointer<LLInventoryItem>> kept;
    for (size_t old : used) kept.push_back(items[old]);
    items.swap(kept);

    LLNotecard nc;
    nc.setItems(items);
    nc.setText(out);
    std::ostringstream stream;
    nc.exportStream(stream);
    asset = stream.str();
    return true;
}

void idmcp::onScriptRunningReply(LLMessageSystem* msg)
{
    if (g_script_state_waiters.empty()) return;
    LLUUID object_id, item_id;
    msg->getUUIDFast(_PREHASH_Script, _PREHASH_ObjectID, object_id);
    msg->getUUIDFast(_PREHASH_Script, _PREHASH_ItemID, item_id);
    bool running = false, mono = false, luau = false, luau_language = false;
    msg->getBOOLFast(_PREHASH_Script, _PREHASH_Running, running);
    msg->getBOOLFast(_PREHASH_Script, "Mono", mono);
    msg->getBOOLFast(_PREHASH_Script, "Luau", luau);
    msg->getBOOLFast(_PREHASH_Script, "LuauLanguage", luau_language);
    ScriptState state;
    state.running = running;
    state.mono    = mono;
    // Same mapping as LLLiveLSLEditor::processScriptRunningReply.
    state.target = luau ? (luau_language ? "luau" : "lsl-luau") : (mono ? "mono" : "lsl2");

    // Swapped out first: a callback may finish its job or ask again.
    std::vector<ScriptStateWaiter> waiters;
    waiters.swap(g_script_state_waiters);
    for (ScriptStateWaiter& w : waiters)
    {
        std::shared_ptr<Job> job = w.owner.lock();
        if (!job || job->finished()) continue;
        if (w.object_id == object_id && w.item_id == item_id) w.on_reply(state);
        else g_script_state_waiters.push_back(std::move(w));
    }
}

// ---------------------------------------------------------------------------

void idmcp_register_contents_tools(IDMCPToolRegistry& reg)
{
    // object.contents --------------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "object.contents";
        t.description =
            "List the items inside an object (its Contents tab). {\"object_id\"}*; {\"link\"} "
            "lists one prim's contents instead of the root's (link numbers from object.get). "
            "Returns {object_id, items:[{item_id, name, type, permissions}]}. The region only "
            "shows contents of objects you can modify.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"object_id":{"type":"string"},"link":{"type":"integer"}},)"
            R"("required":["object_id"],"additionalProperties":false})");
        t.timeout = 25.0;
        t.invoke  = [](const boost::json::object& args, const IDMCPCallPtr& call) { run_contents(args, call); };
        reg.add(std::move(t));
    }

    // object.addContents -----------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "object.addContents";
        t.description =
            "Put inventory items into an object, as dragging them onto it would. "
            "{\"object_id\"}*, {\"item_ids\"}* (up to 32), {\"link\"} to fill one prim instead "
            "of the root, {\"running\"} for scripts (default true). The usual drop rules apply: "
            "a no-copy item moves out of your inventory, and worn items are refused. Returns "
            "{object_id, items:[{item_id, name, result}]} where result is added, not_found (sent "
            "but not seen in the contents within 20 s), or why it wasn't sent. Blocked by RLV "
            "@edit, @editobj, @editworld, @editattach, @interact, a locked attachment, or "
            "@unsit/@sittp while you sit on the object.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"object_id":{"type":"string"},"link":{"type":"integer"},)"
            R"("item_ids":{"type":"array","items":{"type":"string"},"minItems":1,"maxItems":32},)"
            R"("running":{"type":"boolean"}},"required":["object_id","item_ids"],"additionalProperties":false})");
        t.gate    = gate_add_contents;
        t.timeout = 60.0;
        t.invoke  = [](const boost::json::object& args, const IDMCPCallPtr& call) { run_add_contents(args, call); };
        reg.add(std::move(t));
    }

    // object.copyContents ----------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "object.copyContents";
        t.description =
            "Copy items out of an object into your inventory, as dragging them out of its Contents "
            "would. {\"object_id\"}*, {\"item_ids\"} (up to 32; omit for all), {\"link\"} for one "
            "prim instead of the root, {\"dest\"} (folder UUID or \"root\"; omit to file each item "
            "in its type's default folder). A no-copy item in an object you own moves out of the "
            "object. Returns {object_id, items:[{item_id, name, result, new_item_id}]} where result "
            "is copied, moved, not_found (sent but not seen in your inventory within 20 s), or why "
            "it wasn't sent. Blocked by RLV @edit, @editobj, @editworld, @editattach, @interact, a "
            "locked attachment, @unsit/@sittp while you sit on the object, or an RLV-locked dest.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"object_id":{"type":"string"},"link":{"type":"integer"},)"
            R"("item_ids":{"type":"array","items":{"type":"string"},"minItems":1,"maxItems":32},)"
            R"("dest":{"type":"string"}},"required":["object_id"],"additionalProperties":false})");
        t.gate    = gate_copy_contents;
        t.timeout = 60.0;
        t.invoke  = [](const boost::json::object& args, const IDMCPCallPtr& call) { run_copy_contents(args, call); };
        reg.add(std::move(t));
    }

    // object.removeContents --------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "object.removeContents";
        t.description =
            "Delete items from an object's contents. {\"object_id\"}*, {\"item_ids\"}* (up to 32, "
            "from object.contents), {\"confirm\": true}*, {\"link\"} for one prim instead of the "
            "root. Removed items are deleted outright, not moved to Trash. Needs modify permission. "
            "Returns {object_id, items:[{item_id, name, result}]} where result is removed, "
            "still_there (sent but still listed after 20 s), or not in the object's contents. "
            "Blocked by RLV @edit, @editobj, @editworld, @editattach, @interact, a locked "
            "attachment, or @unsit/@sittp while you sit on the object.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"object_id":{"type":"string"},"link":{"type":"integer"},)"
            R"("item_ids":{"type":"array","items":{"type":"string"},"minItems":1,"maxItems":32},)"
            R"("confirm":{"type":"boolean"}},"required":["object_id","item_ids","confirm"],"additionalProperties":false})");
        t.gate    = gate_add_contents;
        t.timeout = 60.0;
        t.invoke  = [](const boost::json::object& args, const IDMCPCallPtr& call) { run_remove_contents(args, call); };
        reg.add(std::move(t));
    }

    // object.renameContents --------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "object.renameContents";
        t.description =
            "Rename an item inside an object, as Rename in its Contents tab does. {\"object_id\"}*, "
            "{\"item\"}* (the item's name or item_id from object.contents), {\"new_name\"}*, {\"link\"} "
            "for one prim instead of the root. Needs modify permission on the object and the item. "
            "Returns {object_id, item_id, old_name, name, item_id_changed}; item_id_changed says whether "
            "the region gave the item a new id. Blocked by RLV @edit, @editobj, @editworld, @editattach, "
            "@interact or a locked attachment.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"object_id":{"type":"string"},"link":{"type":"integer"},)"
            R"("item":{"type":"string"},"new_name":{"type":"string"}},)"
            R"("required":["object_id","item","new_name"],"additionalProperties":false})");
        t.gate    = gate_edit_unlocked;
        t.timeout = 40.0;
        t.invoke  = [](const boost::json::object& args, const IDMCPCallPtr& call) { run_rename_contents(args, call); };
        reg.add(std::move(t));
    }

    // experience.list ----------------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "experience.list";
        t.description =
            "List the experiences you can compile scripts for, for object.setScriptExperience. "
            "Returns {experiences:[{experience_id, name}]}.";
        t.input_schema = boost::json::parse(R"({"type":"object","properties":{},"additionalProperties":false})");
        t.timeout = 30.0;
        t.invoke  = [](const boost::json::object&, const IDMCPCallPtr& call) { run_list_experiences(call); };
        reg.add(std::move(t));
    }

    // object.setScriptExperience ---------------------------------------------------
    {
        IDMCPTool t;
        t.name = "object.setScriptExperience";
        t.description =
            "Set or clear the experience of a script inside an object. Call experience.list first for "
            "the experience_id. {\"object_id\"}*, {\"item_id\"}* "
            "(a script from object.contents), {\"experience_id\"}* (UUID, or \"none\" to clear), "
            "{\"link\"} for a script in one prim instead of the root. The script keeps its compiler and "
            "running state unless you pass {\"target\"} (as script.write) or {\"running\"}. Recompiles "
            "the script, which resets it. Needs modify permission on the object and copy and modify on the script. Returns {object_id, "
            "item_id, name, experience_id, running, target, compiled, errors?}. Blocked by RLV @viewscript, "
            "@edit, @editobj, @editworld, @editattach, @interact or a locked attachment.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"object_id":{"type":"string"},"link":{"type":"integer"},)"
            R"("item_id":{"type":"string"},"experience_id":{"type":"string"},"running":{"type":"boolean"},)"
            R"("target":{"type":"string","enum":["mono","lsl2","luau","lsl-luau"]}},)"
            R"("required":["object_id","item_id","experience_id"],"additionalProperties":false})");
        t.gate    = gate_script_experience;
        t.timeout = 60.0;
        t.invoke  = [](const boost::json::object& args, const IDMCPCallPtr& call) { run_set_script_experience(args, call); };
        reg.add(std::move(t));
    }
    // object.resetScripts ----------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "object.resetScripts";
        t.description =
            "Reset the scripts in an object, as the script editor's Reset button does. {\"object_id\"}*; "
            "{\"link\"} for one prim instead of the whole linkset; {\"script\"} (a script's name or "
            "item_id) for one script instead of all. The region doesn't acknowledge a reset; `running` is "
            "read back afterwards. Returns {object_id, scripts:[{link, object_id, item_id, name, running, "
            "mono}], reset, skipped?}; scripts you can't modify are listed in skipped. Blocked by RLV "
            "@edit, @editobj, @editworld, @editattach, @interact or a locked attachment.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"object_id":{"type":"string"},"link":{"type":"integer"},)"
            R"("script":{"type":"string"}},"required":["object_id"],"additionalProperties":false})");
        t.gate    = gate_edit_unlocked;
        t.timeout = 75.0;
        t.invoke  = [](const boost::json::object& args, const IDMCPCallPtr& call)
        { run_scripts(args, call, ScriptAction::Reset); };
        reg.add(std::move(t));
    }

    // object.setScriptsRunning -----------------------------------------------------
    {
        IDMCPTool t;
        t.name = "object.setScriptsRunning";
        t.description =
            "Start or stop the scripts in an object, as the script editor's Running checkbox does. "
            "{\"object_id\"}*, {\"running\"}*; {\"link\"} for one prim instead of the whole linkset; "
            "{\"script\"} (a script's name or item_id) for one script instead of all. Returns {object_id, "
            "scripts:[{link, object_id, item_id, name, running, mono}], skipped?}; scripts you can't modify "
            "are listed in skipped. Blocked by RLV @edit, @editobj, @editworld, @editattach, @interact or a "
            "locked attachment.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"object_id":{"type":"string"},"link":{"type":"integer"},)"
            R"("script":{"type":"string"},"running":{"type":"boolean"}},)"
            R"("required":["object_id","running"],"additionalProperties":false})");
        t.gate    = gate_edit_unlocked;
        t.timeout = 75.0;
        t.invoke  = [](const boost::json::object& args, const IDMCPCallPtr& call)
        { run_scripts(args, call, ScriptAction::SetRunning); };
        reg.add(std::move(t));
    }

    // object.getScriptsRunning -----------------------------------------------------
    {
        IDMCPTool t;
        t.name = "object.getScriptsRunning";
        t.description =
            "Report whether the scripts in an object are running. {\"object_id\"}*; {\"link\"} for one "
            "prim instead of the whole linkset; {\"script\"} (a script's name or item_id) for one script "
            "instead of all. Returns {object_id, scripts:[{link, object_id, item_id, name, running, mono}]}; "
            "running is null when the region didn't answer. Blocked by RLV @edit, @editobj, @editworld, "
            "@editattach or @interact.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"object_id":{"type":"string"},"link":{"type":"integer"},)"
            R"("script":{"type":"string"}},"required":["object_id"],"additionalProperties":false})");
        t.gate    = gateEdit;
        t.timeout = 75.0;
        t.invoke  = [](const boost::json::object& args, const IDMCPCallPtr& call)
        { run_scripts(args, call, ScriptAction::Query); };
        reg.add(std::move(t));
    }
}
