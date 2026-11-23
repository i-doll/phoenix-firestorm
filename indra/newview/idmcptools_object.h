/**
 * @file idmcptools_object.h
 * @brief <ID> MCP server: helpers shared by the object build tools.
 *
 * Part of Five's custom Firestorm fork. Custom code carries an `ID` prefix.
 *
 * Used by idmcptools_object.cpp, idmcptools_faces.cpp, idmcptools_contents.cpp,
 * idmcptools_rez.cpp and idmcptools_inventory.cpp. Everything is in namespace
 * idmcp_obj, so nothing here clashes with the anonymous-namespace
 * arg_str/looks_like_uuid copies in the other idmcptools_*.cpp files. Main
 * thread only.
 *
 * Selection-free: nothing here calls LLSelectMgr's select, deselect or send
 * APIs. Properties come from a raw ObjectSelect that a Job pairs with an
 * ObjectDeselect when it ends.
 */

#ifndef ID_IDMCPTOOLS_OBJECT_H
#define ID_IDMCPTOOLS_OBJECT_H

#include "idmcpserver.h"            // IDMCPCallPtr, idmcp_tool_ok/err, IDMCP_ERR_*
#include "idmcptoolregistry.h"      // IDMCPGateResult, IDMCPGatePhase
#include "llinventory.h"            // LLInventoryObject::object_list_t
#include "llpermissions.h"
#include "llpointer.h"
#include "llquaternion.h"
#include "llselectmgr.h"           // EDeRezDestination // <ID> headless
#include "lluuid.h"
#include "llviewerinventory.h"
#include "llvoinventorylistener.h"
#include "v3math.h"

#include <boost/json.hpp>
#include <map>
#include <memory>
#include <string>
#include <vector>

class LLVector3d;
class LLMessageSystem;
class LLViewerObject;
class LLViewerRegion;

namespace idmcp_obj
{
    // ---- arguments -----------------------------------------------------------
    bool        isUuid(const std::string& s);
    std::string lower(std::string s);
    std::string argStr(const boost::json::object& args, const char* key);
    bool        argBool(const boost::json::object& args, const char* key, bool dflt);
    // True when args[key] is a number (integer or double).
    bool        argNum(const boost::json::object& args, const char* key, F64& out);
    // True when args[key] is an array of exactly n numbers.
    bool        argNums(const boost::json::object& args, const char* key, size_t n, F32* out);
    // Reads args "next_owner" {copy, modify, transfer} into a PERM_* mask. On
    // failure answers `call` with INVALID_PARAMS and returns false.
    bool        argNextOwner(const boost::json::object& args, const IDMCPCallPtr& call, U32& out);

    // The rights the Build floater's "Share with group" checkbox turns on or off.
    constexpr U32 GROUP_SHARE_MASK = PERM_MODIFY | PERM_MOVE | PERM_COPY;
    struct PermChange
    {
        bool has_next_owner = false;
        U32  next_owner     = 0;
        bool has_share      = false;
        bool share          = false;
        U32  everyone_mask  = 0;   // the PERM_COPY / PERM_MOVE bits being changed
        U32  everyone_set   = 0;   // which of those are turned on
    };
    // Reads the optional args "next_owner", "group" {share} and "everyone"
    // {copy, move}; at least one must be present. On failure answers `call`
    // with INVALID_PARAMS and returns false.
    bool        argPermChange(const boost::json::object& args, const IDMCPCallPtr& call, PermChange& out);

    // ---- JSON output -----------------------------------------------------------
    double              round5(F64 v);
    boost::json::array  vecJson(const LLVector3& v);
    // [x, y, z] degrees, the way the Edit floater shows a rotation.
    boost::json::array  eulerDegJson(const LLQuaternion& q);
    // The Edit floater's conversion (llpanelobject.cpp:2150), so numbers round-trip.
    LLQuaternion        quatFromEulerDeg(const LLVector3& deg);
    boost::json::object maskJson(U32 mask);                    // {copy, modify, transfer}
    boost::json::object permsJson(const LLPermissions& perm);  // {owner_id, base, owner, group, everyone, next_owner}
    boost::json::object itemJson(const LLViewerInventoryItem* item);  // {item_id, name, type, permissions}
    // Sets o["group"] = {share} and o["everyone"] = {copy, move}.
    void                putSharing(boost::json::object& o, U32 group, U32 everyone);

    // ---- targeting -------------------------------------------------------------
    // A linkset's prims in link order: the root, then its children in
    // getChildren() order. Seated avatars and non-volume children are skipped.
    // Link N is element N-1. These numbers can differ from LSL's.
    std::vector<LLViewerObject*> linksOf(LLViewerObject* root);
    S32 linkNumberOf(LLViewerObject* prim);   // 1-based; 0 when not found
    // DeRezObject for a single root (llviewermenu.cpp derez_objects).
    void sendDerez(LLViewerObject* root, EDeRezDestination dest, const LLUUID& folder);   // <ID> headless
    // The RLV checks object.take applies to a root: the Take menu item's, or
    // Take Copy's with copy.
    IDMCPGateResult rlvTakeGate(LLViewerObject* root, bool copy = false, bool reach = true);   // <ID> headless

    struct Target
    {
        LLViewerObject* root = nullptr;
        LLViewerObject* prim = nullptr;   // the root when link == 0
        S32             link = 0;         // 0 = the whole object
    };
    // Resolves args "object_id" (any prim of the linkset) and the optional
    // "link". On failure answers `call` (INVALID_PARAMS / NOT_FOUND), returns false.
    bool resolve(const boost::json::object& args, const IDMCPCallPtr& call, Target& out);
    // Gate-time lookup of args[key]: the linkset root, or null.
    LLViewerObject* findRoot(const boost::json::object& args, const char* key = "object_id");
    // Answers PERMISSION and returns false unless the agent may modify t.prim.
    bool requireModify(const Target& t, const IDMCPCallPtr& call);
    bool agentSittingOn(const LLViewerObject* root);
    // An item in the agent's inventory or the Library, links resolved; null if unknown.
    LLViewerInventoryItem* agentItem(const LLUUID& id);
    bool inLibrary(const LLUUID& id);
    bool inTrash(const LLUUID& id);
    // The worn root's attachment point name ("Chest", "Center 2"); "" if not worn.
    std::string attachPointName(LLViewerObject* root);
    // Why the agent can't wear the rezzed object root, like the Build menu's
    // Attach To; empty when it can. RLV is not checked here.
    std::string worldAttachRefusal(LLViewerObject* root);
    // The RLV checks for wearing the rezzed object root on its default point.
    IDMCPGateResult rlvWorldAttach(LLViewerObject* root, bool reach = true);
    // rlvCanDeleteOrReturn, naming the restriction that applies.
    IDMCPGateResult rlvDeleteOrReturn(const LLViewerObject* root);
    // object.duplicate's checks for root: empty when allowed. rlvDuplicate is its RLV gate.
    std::string     duplicateRefusal(LLViewerObject* root);
    IDMCPGateResult rlvDuplicate(const LLViewerObject* root);

    // ---- RLV ---------------------------------------------------------------------
    // RlvActions::canEdit (@edit, @editobj, @editattach, @editworld) plus
    // RlvActions::canInteract (@interact). Allowed when RLV is off or obj is null.
    // reach=false leaves out the @interact/@fartouch check, for callers that check the
    // clicked point's reach themselves (rlvMenuReach).
    IDMCPGateResult     rlvEdit(const LLViewerObject* obj, bool reach = true);
    // Whether a click on prim opens its menu or selects it: @interact empties the pick
    // (llviewerwindow.cpp); under @fartouch the prim's centre must be in range, or the clicked
    // point (global, optional) within 1.5 m (LLToolSelect::handleObjectSelection).
    IDMCPGateResult     rlvMenuReach(const LLViewerObject* prim, const LLVector3d* point);
    // The prim args "object_id" + optional "link" name, and args "position" ([x,y,z] region
    // metres) as a global point. clickedPoint returns false when position is absent or unusable.
    LLViewerObject*     clickedPrim(const boost::json::object& args);
    bool                clickedPoint(const boost::json::object& args, const LLViewerObject* prim, LLVector3d& out);
    // RlvActions::canInteract, naming @interact or @fartouch, whichever blocks. offset is the
    // touched point relative to the object's position (zero = its centre).
    IDMCPGateResult     rlvInteract(const LLViewerObject* obj, const LLVector3& offset = LLVector3::zero);
    // Request gate for tools that target args["object_id"].
    IDMCPGateResult     gateEdit(const boost::json::object& args, IDMCPGatePhase phase);
    std::string         rlvErrorMessage(const IDMCPGateResult& g);
    boost::json::object rlvErrorData(const IDMCPGateResult& g, const char* checked_at);

    // ---- messages ----------------------------------------------------------------
    // Sends msg_name (body: AgentData + ObjectData{ObjectLocalID}) to region,
    // at most 254 ids per packet. With lead_every_packet, ids[0] opens every
    // packet (ObjectLink: the first id becomes the root).
    void sendLocalIds(const char* msg_name, LLViewerRegion* region, const std::vector<U32>& ids,
                      bool lead_every_packet = false);
    // One MultipleObjectUpdate entry for prim. type is UPD_* bits; pos, rot and
    // scale are read only for the bits that are set.
    void sendTransform(LLViewerObject* prim, U8 type, const LLVector3& pos,
                       const LLQuaternion& rot, const LLVector3& scale);
    bool posMatches(const LLVector3& a, const LLVector3& b);        // within 1 cm
    bool rotMatches(const LLQuaternion& a, const LLQuaternion& b);  // within about 1.6 degrees
    bool scaleMatches(const LLVector3& a, const LLVector3& b);      // within 1 mm

    // ---- ObjectProperties ----------------------------------------------------------
    struct Props
    {
        LLUUID      object_id;
        LLUUID      owner_id;
        U32         base       = 0;
        U32         owner      = 0;
        U32         group      = 0;
        U32         everyone   = 0;
        U32         next_owner = 0;
        std::string name;
        std::string description;
        std::string touch_name;
        std::string sit_name;
        LLUUID      folder_id;      // the agent folder the object was rezzed from
        LLUUID      from_task_id;
        U8          sale_type      = 0;   // LLSaleInfo::EForSale
        S32         sale_price     = 0;
        LLUUID      creator_id;
        LLUUID      group_id;
        LLUUID      last_owner_id;
        S32         ownership_cost = 0;
        U64         seq = 0;   // arrival order across all replies
    };
    boost::json::object permsJson(const Props& p);
    LLPermissions       propsPermissions(const Props& p);
    // Why the Take menu item (or Take Copy, with copy) would be disabled for
    // root, RLV aside; empty when allowed. Sets unknown, and returns empty, when
    // the answer needs p and p is null.
    std::string takeRefusal(LLViewerObject* root, const Props* p, bool copy, bool& unknown);
    // Chained from idmcp::onObjectProperties (idmcptools_avatars.cpp). Stores
    // replies only while an object job is running.
    void onObjectProperties(LLMessageSystem* msg);

    // ---- task inventory ------------------------------------------------------------
    // Fetches one prim's contents. Keeps the prim's id, not a pointer, and looks
    // the prim up again to unregister, so a deleted prim is never touched.
    class ContentsFetch : public LLVOInventoryListener
    {
    public:
        ContentsFetch() = default;
        ~ContentsFetch() override;
        // Registered with the prim by address; a copy would claim a registration it never made.
        ContentsFetch(const ContentsFetch&) = delete;
        ContentsFetch& operator=(const ContentsFetch&) = delete;

        // Registers on prim and asks the region for a fresh copy. The answer can
        // arrive before this returns: requestInventory() calls back at once when
        // it already holds the contents.
        void start(LLViewerObject* prim);
        void stop();
        // Also notices a request the viewer abandoned without calling back (see .cpp).
        bool done();
        bool failed() const { return mFailed; }
        const std::vector<LLPointer<LLViewerInventoryItem>>& items() const { return mItems; }

        void inventoryChanged(LLViewerObject* object, LLInventoryObject::object_list_t* inventory,
                              S32 serial_num, void* user_data) override;

    private:
        LLUUID mObjectId;
        bool   mRegistered = false;
        bool   mDone       = false;
        bool   mFailed     = false;
        std::vector<LLPointer<LLViewerInventoryItem>> mItems;
    };

    // ---- notecards and scripts inside a prim -----------------------------------------
    enum class PrimAsset { ReadNotecard, WriteNotecard, ReadScript, WriteScript };
    // Request gate for notecard.* and script.* calls that pass object_id.
    IDMCPGateResult gatePrimAsset(const boost::json::object& args, bool script);
    // Reads or writes args "item" (a name or item id) in the prim that args
    // "object_id" and "link" name. Answers `call` itself.
    void runPrimAsset(const boost::json::object& args, const IDMCPCallPtr& call, PrimAsset kind);

    // ---- notecard text ---------------------------------------------------------------
    // A downloaded notecard asset as {text, has_embedded_items, embedded_items}. Each
    // embedded item shows in the text as {{item:N}}.
    boost::json::object notecardFromAsset(const std::string& raw);
    // The notecard asset to upload for args "text", turning {{item:N}} back into the embedded
    // item N. Args "embedded_item_ids" (inventory item ids) sets the items; without it the items
    // of current_raw, the notecard's present asset (empty if it was never saved), stay.
    // On failure returns false and sets code and error.
    bool notecardToAsset(const boost::json::object& args, const std::string& current_raw,
                         std::string& asset, int& code, std::string& error);

    // ---- deferred jobs -------------------------------------------------------------
    // Base for every deferred object tool. The idle driver owns jobs by
    // shared_ptr. A job holds its call strongly (the server tracks calls weakly);
    // the call's cleanup holds the job weakly, so there is no cycle.
    class Job
    {
    public:
        virtual ~Job() = default;

        // Hands the job to the idle driver and ties it to its call.
        static void launch(const std::shared_ptr<Job>& job);

        bool finished() const { return mFinished; }
        void drive(F64 now);   // idle driver only
        void cancel();         // the call ended without our answer

    protected:
        Job(const IDMCPCallPtr& call, F64 limit);

        // Runs once per idle tick until the job finishes.
        virtual void tick(F64 now) = 0;
        virtual std::string timeoutMessage() const { return "the region didn't confirm in time"; }
        virtual boost::json::object timeoutData() const { return boost::json::object(); }
        // Unregister listeners. Runs once, before the answer goes out.
        virtual void teardown() {}

        void succeed(boost::json::value result);
        void fail(int code, const std::string& msg, boost::json::value data = boost::json::value());
        // Commit-phase RLV re-check: answers RLV_RESTRICTED and returns true when denied.
        bool failIfDenied(const IDMCPGateResult& g);

        // Raw ObjectSelect for prims (no LLSelectMgr). props(id) then returns
        // the first reply for id that arrives after this call. The job sends
        // ObjectDeselect for them when it ends.
        void requestProps(const std::vector<LLViewerObject*>& prims);
        const Props* props(const LLUUID& id) const;

        IDMCPCallPtr mCall;
        F64          mDeadline     = 0.0;
        F64          mPropsAskedAt = 0.0;

    private:
        void finish();

        bool                  mFinished = false;
        std::map<LLUUID, U64> mAsked;   // object id -> reply sequence when last asked
    };
}

#endif // ID_IDMCPTOOLS_OBJECT_H
