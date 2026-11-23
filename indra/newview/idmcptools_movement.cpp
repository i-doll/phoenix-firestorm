/**
 * @file idmcptools_movement.cpp
 * @brief <ID> MCP server: embodiment - teleport, sit/stand, self-location, object touch.
 *
 * Part of Five's custom Firestorm fork. Custom code carries an `ID` prefix.
 *
 * These turn the avatar from "a hand reaching into inventory" into someone
 * standing in a place: it can go somewhere (teleport), sit/stand, know where it
 * is (agent.getLocation), and operate in-world objects (object.touch).
 *
 * Teleport and sit/stand are ASYNC - the viewer sends a request and the result
 * lands later. We use the shared deferred pattern (a wait struct + a "mainloop"
 * LLTempBoundListener sweep, as in idmcptools_avatars.cpp): teleport resolves off
 * LLViewerParcelMgr's finished/failed callbacks (state polling is ambiguous -
 * both success and failure return to TELEPORT_NONE); stand polls isSitting(), and
 * sit is an idmcp_obj::Job that watches which prim the avatar ends up on.
 * object.touch is a grab immediately followed by a degrab, or a deferred hold
 * (idmcp_obj::Job) that degrabs when it ends. agent.getLocation is a pure read.
 * All main-thread only. RLV-gated per the tokens noted on each tool.
 */

#include "llviewerprecompiledheaders.h"

#include "idmcp.h"
#include "idmcptools.h"
#include "idmcpserver.h"
#include "idmcprlvgate.h"
#include "idmcptools_object.h"

#include "llagent.h"                 // gAgent: teleport*, standUp, getPosition*
#include "llvoavatarself.h"          // gAgentAvatarp, isAgentAvatarValid
#include "llvoavatar.h"              // isSitting
#include "llviewerobjectlist.h"      // gObjectList
#include "llviewerobject.h"          // LLViewerObject
#include "llviewerregion.h"          // getName, getHost
#include "llviewerparcelmgr.h"       // LLViewerParcelMgr + teleport callbacks
#include "llparcel.h"                // LLParcel
#include "llviewerinventory.h"       // LLViewerInventoryItem
#include "llinventorymodel.h"        // gInventory
#include "llviewerwindow.h"          // LLPickInfo
#include "lltoolgrab.h"              // send_ObjectGrab_message / send_ObjectDeGrab_message
#include "llagentcamera.h"           // mHUDCurZoom
#include "llviewercamera.h"
#include "lldrawable.h"
#include "llface.h"                  // surfaceToTexture
#include "llvovolume.h"              // volumePositionToAgent
#include "llvolume.h"                // LLVolumeFace
#include "llviewerjointattachment.h"

#include "rlvactions.h"
#include "rlvhandler.h"              // gRlvHandler, RLV_BHVR_*

#include "aoengine.h"                // AOEngine (Firestorm animation overlay)
#include "aoset.h"                   // AOSet::getName
#include "llviewercontrol.h"         // gSavedPerAccountSettings (UseAO)

#include "message.h"                 // gMessageSystem, _PREHASH_*
#include "llevents.h"                // LLEventPumps, LLTempBoundListener
#include "lltimer.h"                 // LLTimer::getTotalSeconds
#include "lluuid.h"
#include "llassettype.h"
#include "llslurl.h"                 // parse a SLURL -> region + position
#include "llworldmapmessage.h"       // sendNamedRegionRequest (resolve region name)
#include "llregionhandle.h"          // from_region_handle

#include "pipeline.h"                // gPipeline.lineSegmentIntersectInWorld (pathfinding rays)
#include "llvector4a.h"
#include "llworld.h"                 // resolveLandHeightGlobal (terrain floor fallback)

#include <algorithm>
#include <cmath>
#include <memory>
#include <queue>
#include <vector>

namespace
{
    // ---- arg helpers -------------------------------------------------------

    bool looks_like_uuid(const std::string& s)
    {
        return s.size() == 36 && s[8] == '-' && s[13] == '-' && s[18] == '-' && s[23] == '-';
    }

    std::string arg_str(const boost::json::object& args, const char* key)
    {
        auto it = args.find(key);
        return (it != args.end() && it->value().is_string())
                   ? std::string(it->value().as_string().c_str()) : std::string();
    }

    bool arg_has(const boost::json::object& args, const char* key)
    {
        return args.find(key) != args.end();
    }

    // Read a [x,y,z] JSON array of numbers into an LLVector3d. Returns false if
    // the key is absent or not a 3-number array.
    bool arg_vec3d(const boost::json::object& args, const char* key, LLVector3d& out)
    {
        auto it = args.find(key);
        if (it == args.end() || !it->value().is_array()) return false;
        const boost::json::array& a = it->value().as_array();
        if (a.size() != 3) return false;
        double v[3];
        for (int i = 0; i < 3; ++i)
        {
            if      (a[i].is_double()) v[i] = a[i].as_double();
            else if (a[i].is_int64())  v[i] = (double)a[i].as_int64();
            else if (a[i].is_uint64()) v[i] = (double)a[i].as_uint64();
            else return false;
        }
        out = LLVector3d(v[0], v[1], v[2]);
        return true;
    }

    IDMCPGateResult deny(const char* label)
    {
        IDMCPGateResult r;
        r.allowed   = false;
        r.behaviour = label;
        return r;
    }

    // ---- teleport destination resolution (shared by gate + invoke) ---------
    //
    // Exactly one of landmark_item_id / global_position / avatar_id / slurl selects
    // the destination. For the location forms we can compute a global position (used
    // for the local-vs-remote RLV split); for landmark we resolve the inventory item
    // to its asset id; for a SLURL we resolve the region name asynchronously.
    enum TpForm { TP_NONE, TP_LANDMARK, TP_LOCATION, TP_SLURL };

    TpForm tp_form(const boost::json::object& args)
    {
        const int n = (int)arg_has(args, "landmark_item_id")
                    + (int)arg_has(args, "global_position")
                    + (int)arg_has(args, "avatar_id")
                    + (int)arg_has(args, "slurl");
        if (n != 1) return TP_NONE;
        if (arg_has(args, "landmark_item_id")) return TP_LANDMARK;
        if (arg_has(args, "slurl"))            return TP_SLURL;
        return TP_LOCATION;
    }

    // Best-effort destination global position for the location forms. Returns
    // false if it can't be determined (e.g. avatar not in range).
    bool tp_location(const boost::json::object& args, LLVector3d& pos)
    {
        if (arg_vec3d(args, "global_position", pos)) return true;
        const std::string spec = arg_str(args, "avatar_id");
        if (looks_like_uuid(spec))
        {
            LLViewerObject* vo = gObjectList.findObject(LLUUID(spec));
            if (vo)
            {
                pos = vo->getPositionGlobal();
                return true;
            }
        }
        return false;
    }

    // ---- deferred waits ----------------------------------------------------

    // Teleport: resolved by the parcel-manager finished/failed callbacks, or a
    // deadline. The callbacks are global (fire for any teleport), so a wait holds
    // its own one-shot connections and resolves itself.
    struct TpWait
    {
        IDMCPCallPtr                  call;
        F64                           deadline = 0.0;
        bool                          done = false;
        bool                          has_target = false;
        LLVector3d                    target;
        boost::signals2::connection   finished;
        boost::signals2::connection   failed;
    };

    // Sit/stand: poll the avatar's sitting state until it matches, or a deadline.
    struct PollWait
    {
        IDMCPCallPtr call;
        F64          deadline = 0.0;
        bool         done = false;
        bool         want_sitting = false;   // target state
        LLUUID       object_id;              // for the sit result
    };

    // Walk-to (autopilot): resolved when gAgent.getAutoPilot() clears (arrived or
    // gave up) or a deadline passes; status is judged by final distance to target.
    struct WalkWait
    {
        IDMCPCallPtr call;
        LLVector3d   target;
        F64          deadline = 0.0;
        bool         done = false;
    };

    // Pathfinding: a raycast occupancy grid + incremental A* + smoothed waypoint
    // walk. Rays are budgeted per mainloop tick so a large grid never stalls a
    // frame. Single-floor (grid sits at the start's floor Z).
    struct PathWait
    {
        IDMCPCallPtr call;
        LLVector3d   goal;
        F64          minX = 0.0, minY = 0.0;   // grid origin corner (global)
        F32          cell = 1.0f;
        int          cols = 0, rows = 0;
        int          startIdx = 0, goalIdx = 0;
        std::vector<F64>    cellZ;   // per-cell floor Z (PATH_Z_UNKNOWN = unresolved)
        std::vector<float>  gscore;
        std::vector<int>    parent;
        std::vector<char>   closed;
        std::priority_queue<std::pair<float, int>,
                            std::vector<std::pair<float, int>>,
                            std::greater<std::pair<float, int>>> open;
        int          expanded = 0;
        std::vector<LLVector3d> waypoints;
        size_t       wp = 0;
        bool         leg_started = false;
        enum Phase { PLAN, WALK } phase = PLAN;
        F64          deadline = 0.0;   // plan deadline, then walk deadline
        bool         done = false;
    };

    std::vector<std::shared_ptr<TpWait>>   g_tp_waits;
    std::vector<std::shared_ptr<PollWait>> g_poll_waits;
    std::vector<std::shared_ptr<WalkWait>> g_walk_waits;
    std::vector<std::shared_ptr<PathWait>> g_path_waits;
    bool                                   g_tick_on = false;
    LLTempBoundListener                    g_tick;
    bool                                   g_slurl_resolving = false;  // SLURL teleport awaiting region resolution
    int                                    g_controls_held = 0;        // agent.control holds in flight
    int                                    g_sits_in_flight = 0;       // movement.sit jobs in flight

    void path_tick();   // defined further down; driven from movement_tick

    // A deferred move (teleport / sit / stand / walk) is in flight. Used to reject
    // a second move issued before the first completes: overlapping calls otherwise
    // stomp each other (a new startAutoPilotGlobal / teleport overrides the prior
    // one), which reads to the caller as "arrived, but ended up somewhere else".
    bool movement_busy()
    {
        if (g_slurl_resolving) return true;
        if (g_controls_held > 0) return true;
        if (g_sits_in_flight > 0) return true;
        for (const auto& w : g_tp_waits)   if (w && !w->done) return true;
        for (const auto& w : g_poll_waits) if (w && !w->done) return true;
        for (const auto& w : g_walk_waits) if (w && !w->done) return true;
        for (const auto& w : g_path_waits) if (w && !w->done) return true;
        return false;
    }

    // pos: where the region says the avatar landed. A teleport within the region reports it
    // before the avatar's own position catches up, so the agent's position would be stale.
    void tp_finish(const std::shared_ptr<TpWait>& w, const char* status, const LLVector3d* pos = nullptr)
    {
        if (w->done) return;
        w->done = true;
        w->finished.disconnect();
        w->failed.disconnect();
        boost::json::object o;
        o["status"] = status;
        if (LLViewerRegion* r = gAgent.getRegion())
        {
            o["region"] = r->getName();
        }
        const LLVector3d p = pos ? *pos : gAgent.getPositionGlobal();
        boost::json::array pa;
        pa.push_back(p.mdV[0]); pa.push_back(p.mdV[1]); pa.push_back(p.mdV[2]);
        o["global_position"] = std::move(pa);
        if (w->has_target) o["distance"] = (p - w->target).length();
        idmcp_tool_ok(w->call, o);
    }

    void poll_finish(const std::shared_ptr<PollWait>& w)
    {
        if (w->done) return;
        w->done = true;
        const bool sitting = isAgentAvatarValid() && gAgentAvatarp->isSitting();
        boost::json::object o;
        o["sitting"] = sitting;
        if (!w->object_id.isNull()) o["object_id"] = w->object_id.asString();
        idmcp_tool_ok(w->call, o);
    }

    void walk_finish(const std::shared_ptr<WalkWait>& w)
    {
        if (w->done) return;
        w->done = true;
        const F64 dist = (gAgent.getPositionGlobal() - w->target).length();
        boost::json::object o;
        o["status"]   = (dist <= 3.0) ? "arrived" : "stopped";
        o["distance"] = dist;
        idmcp_tool_ok(w->call, o);
    }

    void movement_tick()
    {
        const F64 now = LLTimer::getTotalSeconds();

        for (auto it = g_tp_waits.begin(); it != g_tp_waits.end(); )
        {
            if (!(*it)->done && now >= (*it)->deadline) tp_finish(*it, "timeout");
            if ((*it)->done) it = g_tp_waits.erase(it);
            else             ++it;
        }

        for (auto it = g_poll_waits.begin(); it != g_poll_waits.end(); )
        {
            auto& w = *it;
            const bool sitting = isAgentAvatarValid() && gAgentAvatarp->isSitting();
            if (!w->done && (sitting == w->want_sitting || now >= w->deadline)) poll_finish(w);
            if (w->done) it = g_poll_waits.erase(it);
            else         ++it;
        }

        for (auto it = g_walk_waits.begin(); it != g_walk_waits.end(); )
        {
            auto& w = *it;
            if (!w->done && (!gAgent.getAutoPilot() || now >= w->deadline))
            {
                if (gAgent.getAutoPilot()) gAgent.stopAutoPilot(true);   // deadline hit mid-walk
                walk_finish(w);
            }
            if (w->done) it = g_walk_waits.erase(it);
            else         ++it;
        }

        path_tick();
    }

    void ensure_tick()
    {
        if (g_tick_on) return;
        g_tick = LLEventPumps::instance().obtain("mainloop").listen(
            "idmcp_movement", [](const LLSD&) -> bool { movement_tick(); return false; });
        g_tick_on = true;
    }

    void start_tp_wait(const IDMCPCallPtr& call, const LLVector3d* target = nullptr)
    {
        auto w = std::make_shared<TpWait>();
        w->call     = call;
        if (target)
        {
            w->has_target = true;
            w->target     = *target;
        }
        w->deadline = LLTimer::getTotalSeconds() + 60.0;   // teleports are slow
        std::weak_ptr<TpWait> weak = w;
        LLViewerParcelMgr* pm = LLViewerParcelMgr::getInstance();
        w->finished = pm->setTeleportFinishedCallback(
            [weak](const LLVector3d& pos, const bool&) { if (auto s = weak.lock()) tp_finish(s, "arrived", &pos); });
        w->failed = pm->setTeleportFailedCallback(
            [weak]() { if (auto s = weak.lock()) tp_finish(s, "failed"); });
        g_tp_waits.push_back(w);
        ensure_tick();
    }

    void start_poll_wait(const IDMCPCallPtr& call, bool want_sitting, const LLUUID& object_id)
    {
        auto w = std::make_shared<PollWait>();
        w->call         = call;
        w->deadline     = LLTimer::getTotalSeconds() + 5.0;
        w->want_sitting = want_sitting;
        w->object_id    = object_id;
        g_poll_waits.push_back(w);
        ensure_tick();
    }

    // Resolve a walk-to destination: exactly one of global_position / object_id /
    // avatar_id (both object and avatar resolve to their in-world position).
    bool walk_target(const boost::json::object& args, LLVector3d& pos)
    {
        if (arg_vec3d(args, "global_position", pos)) return true;
        const std::string oid = arg_str(args, "object_id");
        if (looks_like_uuid(oid))
        {
            if (LLViewerObject* vo = gObjectList.findObject(LLUUID(oid))) { pos = vo->getPositionGlobal(); return true; }
        }
        const std::string aid = arg_str(args, "avatar_id");
        if (looks_like_uuid(aid))
        {
            if (LLViewerObject* vo = gObjectList.findObject(LLUUID(aid))) { pos = vo->getPositionGlobal(); return true; }
        }
        return false;
    }

    void start_walk_wait(const IDMCPCallPtr& call, const LLVector3d& target)
    {
        auto w = std::make_shared<WalkWait>();
        w->call     = call;
        w->target   = target;
        w->deadline = LLTimer::getTotalSeconds() + 60.0;   // walking is slow
        g_walk_waits.push_back(w);
        ensure_tick();
    }

    // ==================== pathfinding ========================================

    static const F32 PATH_CELL       = 1.0f;    // grid cell size (m)
    static const F64 PATH_PAD        = 6.0;     // area padding around start+goal (m)
    static const F64 PATH_MAX_DIM    = 56.0;    // max grid span per axis (m)
    static const int PATH_MAX_CELLS  = 6000;    // A* expansion cap
    static const int PATH_RAY_BUDGET = 700;     // rays per mainloop tick
    static const F32 PATH_KNEE       = 0.35f;   // edge-ray heights above the floor
    static const F32 PATH_CHEST      = 0.95f;
    static const F64 PATH_STEP       = 0.8;     // max floor-Z change between adjacent cells (stairs/ramps)
    static const F32 PATH_LEG_STOP   = 0.4f;    // per-leg autopilot stop distance
    static const F64 PATH_PLAN_SECS  = 20.0;
    static const F64 PATH_WALK_SECS  = 120.0;
    static const F64 PATH_Z_UNKNOWN  = -1.0e30; // sentinel: cell floor not yet resolved

    // Raycast between two GLOBAL points; reports whether a SOLID obstacle blocks the
    // segment and the hit point. Rays run in the agent frame. PHANTOM objects (walk-
    // through) and ATTACHMENTS (the avatar's own / others' worn prims) are NOT
    // obstacles - the ray passes THROUGH them and continues to the real surface
    // behind, rather than stopping on your own hip prim and reporting a bogus floor.
    struct RayHit { bool blocked = false; LLVector3d point; };
    RayHit path_ray(const LLVector3d& a_global, const LLVector3d& b_global)
    {
        RayHit r;
        const LLVector3  bAgent = gAgent.getPosAgentFromGlobal(b_global);
        LLVector4a end; end.load3(bAgent.mV);
        const F64 total = (b_global - a_global).length();
        if (total < 1e-4) return r;
        const LLVector3d dir = (b_global - a_global) * (1.0 / total);

        LLVector3d cur = a_global;
        for (int iter = 0; iter < 8; ++iter)   // skip up to 8 pass-through hits
        {
            const LLVector3 aAgent = gAgent.getPosAgentFromGlobal(cur);
            LLVector4a start; start.load3(aAgent.mV);
            S32 face = -1;
            LLVector4a isect;
            LLViewerObject* hit = gPipeline.lineSegmentIntersectInWorld(
                start, end, /*transparent*/ true, /*rigged*/ false, /*unselectable*/ true,
                /*reflection*/ false, &face, nullptr, nullptr, &isect);
            if (!hit) return r;   // nothing solid the rest of the way
            const F32* p = isect.getF32ptr();
            const LLVector3d hp = gAgent.getPosGlobalFromAgent(LLVector3(p[0], p[1], p[2]));
            // A real obstacle/floor = something the avatar actually collides with:
            // not phantom, not a worn attachment, and with a physics shape (objects
            // set to PHYSICS_SHAPE_NONE are walk-through decoration). This is the
            // physics-shape test for walkable-vs-blocking.
            if (!hit->flagPhantom() && !hit->isAttachment()
                && hit->getPhysicsShapeType() != LLViewerObject::PHYSICS_SHAPE_NONE)
            {
                r.blocked = true;
                r.point   = hp;
                return r;
            }
            // Pass through this non-colliding hit: resume just past it toward the end.
            const LLVector3d next = hp + dir * 0.05;
            if ((next - a_global).length() >= total) return r;   // reached the far end
            cur = next;
        }
        return r;   // too many pass-throughs; treat as clear
    }

    void p_xy(const PathWait& w, int idx, F64& x, F64& y)
    {
        const int i = idx % w.cols, j = idx / w.cols;
        x = w.minX + (i + 0.5) * w.cell;
        y = w.minY + (j + 0.5) * w.cell;
    }
    LLVector3d p_pt(const PathWait& w, int idx, F64 z)
    {
        F64 x, y; p_xy(w, idx, x, y);
        return LLVector3d(x, y, z);
    }

    // Floor Z under cell `idx`, searched in a narrow band around `refZ` (the floor
    // of the cell we're stepping from). The narrow band follows stairs/ramps up and
    // down and won't grab a ceiling far above. False if no floor is near. 1 ray.
    bool p_floor(const PathWait& w, int idx, F64 refZ, F64& outZ, int& budget)
    {
        F64 x, y; p_xy(w, idx, x, y);
        LLVector3d top(x, y, refZ + PATH_STEP + 0.4);
        LLVector3d bot(x, y, refZ - PATH_STEP - 0.4);
        RayHit h = path_ray(top, bot); --budget;
        if (h.blocked) { outZ = h.point.mdV[2]; return true; }   // prim / mesh floor
        // No object floor near this level - fall back to the terrain height, so
        // ground-level parcels (and gaps between floor prims) still register.
        const F32 land = (F32)LLWorld::getInstance()->resolveLandHeightGlobal(LLVector3d(x, y, refZ));
        if (std::fabs((F64)land - refZ) <= (PATH_STEP + 0.4)) { outZ = (F64)land; return true; }
        return false;
    }

    // Knee- and chest-height rays between two floor points (sloped along the
    // surface); clear = no wall between them. Up to 2 rays.
    bool p_edge(const PathWait& w, int a, F64 az, int b, F64 bz, int& budget)
    {
        const LLVector3d pa = p_pt(w, a, az), pb = p_pt(w, b, bz);
        for (F32 h : { PATH_KNEE, PATH_CHEST })
        {
            LLVector3d qa = pa; qa.mdV[2] = az + h;
            LLVector3d qb = pb; qb.mdV[2] = bz + h;
            --budget;
            if (path_ray(qa, qb).blocked) return false;
        }
        return true;
    }

    // Can we step from cell `cur` (floor at fromZ) into cell `nb`? Resolves nb's
    // floor near fromZ (cached once known), checks the step height, and that the
    // edge is clear. Sets nbZ.
    bool p_step(PathWait& w, int cur, F64 fromZ, int nb, F64& nbZ, int& budget)
    {
        if (w.cellZ[nb] > PATH_Z_UNKNOWN) nbZ = w.cellZ[nb];
        else if (!p_floor(w, nb, fromZ, nbZ, budget)) return false;
        if (std::fabs(nbZ - fromZ) > PATH_STEP) return false;   // too steep -> wall/cliff
        return p_edge(w, cur, fromZ, nb, nbZ, budget);
    }

    // Clear straight line between two GLOBAL floor points (for smoothing): rays at
    // knee+chest above each end, so a flat run merges but a staircase keeps its steps.
    bool p_los(const LLVector3d& a, const LLVector3d& b)
    {
        for (F32 h : { PATH_KNEE, PATH_CHEST })
        {
            LLVector3d pa = a; pa.mdV[2] = a.mdV[2] + h;
            LLVector3d pb = b; pb.mdV[2] = b.mdV[2] + h;
            if (path_ray(pa, pb).blocked) return false;
        }
        return true;
    }

    F32 p_heur(const PathWait& w, int idx)
    {
        const int i = idx % w.cols, j = idx / w.cols;
        const int gi = w.goalIdx % w.cols, gj = w.goalIdx / w.cols;
        const F32 dx = (F32)(i - gi), dy = (F32)(j - gj);
        return std::sqrt(dx * dx + dy * dy) * w.cell;
    }

    void path_report(const std::shared_ptr<PathWait>& w, const char* status)
    {
        if (w->done) return;
        w->done = true;
        const F64 dist = (gAgent.getPositionGlobal() - w->goal).length();
        boost::json::object o;
        o["status"]    = status;
        o["distance"]  = dist;
        o["waypoints"] = (int)w->waypoints.size();
        idmcp_tool_ok(w->call, o);
    }
    void path_err(const std::shared_ptr<PathWait>& w, int code, const std::string& msg)
    {
        if (w->done) return;
        w->done = true;
        idmcp_tool_err(w->call, code, msg);
    }

    // Reconstruct the cell path, string-pull-smooth it, then switch to walking.
    void path_finish_plan(const std::shared_ptr<PathWait>& w)
    {
        std::vector<int> cells;
        for (int c = w->goalIdx; c != -1; c = w->parent[c]) cells.push_back(c);
        std::reverse(cells.begin(), cells.end());

        std::vector<LLVector3d> pts;
        pts.reserve(cells.size());
        for (int c : cells) pts.push_back(p_pt(*w, c, w->cellZ[c]));
        if (!pts.empty()) pts.back() = w->goal;   // end exactly at the goal

        std::vector<LLVector3d> smooth;
        if (!pts.empty())
        {
            smooth.push_back(pts.front());
            size_t i = 0;
            while (i + 1 < pts.size())
            {
                size_t j = pts.size() - 1;
                for (; j > i + 1; --j)
                    if (p_los(pts[i], pts[j])) break;
                smooth.push_back(pts[j]);
                i = j;
            }
        }
        w->waypoints   = std::move(smooth);
        w->wp          = 0;
        w->leg_started = false;
        w->phase       = PathWait::WALK;
        w->deadline    = LLTimer::getTotalSeconds() + PATH_WALK_SECS;
        LL_INFOS("IDMCP") << "pathfind: " << w->waypoints.size() << " waypoints, "
                          << w->expanded << " cells expanded" << LL_ENDL;
    }

    // Incremental A*; consumes up to `budget` rays this tick.
    void path_plan_step(const std::shared_ptr<PathWait>& w, int budget)
    {
        while (budget > 0 && !w->open.empty())
        {
            const int cur = w->open.top().second;
            w->open.pop();
            if (w->closed[cur]) continue;
            w->closed[cur] = 1;

            if (cur == w->goalIdx) { path_finish_plan(w); return; }
            if (++w->expanded > PATH_MAX_CELLS)
            {
                path_err(w, IDMCP_ERR_NOT_FOUND, "no route found (search space exhausted)");
                return;
            }

            const F64 fromZ = w->cellZ[cur];
            const int ci = cur % w->cols, cj = cur / w->cols;
            for (int dj = -1; dj <= 1; ++dj)
            for (int di = -1; di <= 1; ++di)
            {
                if (di == 0 && dj == 0) continue;
                const int ni = ci + di, nj = cj + dj;
                if (ni < 0 || ni >= w->cols || nj < 0 || nj >= w->rows) continue;
                const int nb = nj * w->cols + ni;
                if (w->closed[nb]) continue;

                F64 nbZ;
                if (!p_step(*w, cur, fromZ, nb, nbZ, budget)) continue;
                const bool diag = (di != 0 && dj != 0);
                if (diag)   // no corner-cut: both orthogonal steps must be walkable too
                {
                    F64 tz;
                    if (!p_step(*w, cur, fromZ, cj * w->cols + (ci + di), tz, budget)) continue;
                    if (!p_step(*w, cur, fromZ, (cj + dj) * w->cols + ci, tz, budget)) continue;
                }
                const float step = (diag ? 1.41421356f : 1.0f) * w->cell;
                const float ng   = w->gscore[cur] + step;
                if (ng < w->gscore[nb])
                {
                    w->gscore[nb] = ng;
                    w->parent[nb] = cur;
                    w->cellZ[nb]  = nbZ;
                    w->open.push({ ng + p_heur(*w, nb), nb });
                }
            }
        }
        if (w->open.empty() && !w->done)
            path_err(w, IDMCP_ERR_NOT_FOUND, "no walkable route to that spot");
    }

    // Walk the smoothed waypoints, one autopilot leg at a time (on foot).
    void path_walk_step(const std::shared_ptr<PathWait>& w)
    {
        if (w->waypoints.empty()) { path_report(w, "arrived"); return; }
        if (!w->leg_started)
        {
            gAgent.startAutoPilotGlobal(w->waypoints[w->wp], "idmcp pathTo",
                                        nullptr, nullptr, nullptr, PATH_LEG_STOP,
                                        0.03f, /*allow_flying*/ false);
            w->leg_started = true;
            return;
        }
        if (gAgent.getAutoPilot()) return;   // still walking this leg

        const F64 leg_dist = (gAgent.getPositionGlobal() - w->waypoints[w->wp]).length();
        if (leg_dist > 3.0) { path_report(w, "stopped"); return; }   // gave up short -> blocked
        if (++w->wp >= w->waypoints.size()) { path_report(w, "arrived"); return; }
        w->leg_started = false;   // next leg next tick
    }

    void path_tick()
    {
        if (g_path_waits.empty()) return;
        const F64 now = LLTimer::getTotalSeconds();
        for (auto it = g_path_waits.begin(); it != g_path_waits.end(); )
        {
            auto& w = *it;
            if (!w->done)
            {
                if (now >= w->deadline)
                {
                    if (w->phase == PathWait::WALK && gAgent.getAutoPilot()) gAgent.stopAutoPilot(true);
                    path_report(w, "timeout");
                }
                else if (w->phase == PathWait::PLAN) path_plan_step(w, PATH_RAY_BUDGET);
                else                                 path_walk_step(w);
            }
            if (w->done) it = g_path_waits.erase(it);
            else         ++it;
        }
    }

    // Diagnostic: run the pathfinder's rays at the start position and report what
    // they hit, WITHOUT planning/moving. Reveals whether floor detection works here.
    void path_probe(const IDMCPCallPtr& call)
    {
        const LLVector3d start = gAgent.getPositionGlobal();
        boost::json::object d;
        boost::json::array sg;
        sg.push_back(start.mdV[0]); sg.push_back(start.mdV[1]); sg.push_back(start.mdV[2]);
        d["start_global"] = std::move(sg);

        // Floor down-ray under the avatar (start.Z+1 -> start.Z-3).
        LLVector3d top = start; top.mdV[2] = start.mdV[2] + 1.0;
        LLVector3d bot = start; bot.mdV[2] = start.mdV[2] - 3.0;
        RayHit dh = path_ray(top, bot);
        d["floor_ray_hit"] = dh.blocked;
        if (dh.blocked) d["floor_ray_z"] = dh.point.mdV[2];
        d["land_height"]   = (double)LLWorld::getInstance()->resolveLandHeightGlobal(start);

        const F64 fz = dh.blocked ? dh.point.mdV[2] : start.mdV[2];
        // A neighbour cell's floor 3m north.
        LLVector3d nt(start.mdV[0], start.mdV[1] + 3.0, fz + 1.0);
        LLVector3d nbo(start.mdV[0], start.mdV[1] + 3.0, fz - 1.0);
        RayHit nh = path_ray(nt, nbo);
        d["cell_3m_floor_hit"] = nh.blocked;
        if (nh.blocked) d["cell_3m_floor_z"] = nh.point.mdV[2];

        // Horizontal chest-height ray 4m north (edge-clearance style).
        LLVector3d ha(start.mdV[0], start.mdV[1], fz + 0.95);
        LLVector3d hb(start.mdV[0], start.mdV[1] + 4.0, fz + 0.95);
        d["horiz_4m_north_blocked"] = path_ray(ha, hb).blocked;

        boost::json::object o;
        o["pathfind_probe"] = true;
        o["diag"] = std::move(d);
        idmcp_tool_ok(call, o);
    }

    // Begin a pathfind to `goal`. Reports the error itself if out of range.
    void start_path(const IDMCPCallPtr& call, const LLVector3d& goal)
    {
        const LLVector3d start = gAgent.getPositionGlobal();
        const F64 minx = std::min(start.mdV[0], goal.mdV[0]) - PATH_PAD;
        const F64 maxx = std::max(start.mdV[0], goal.mdV[0]) + PATH_PAD;
        const F64 miny = std::min(start.mdV[1], goal.mdV[1]) - PATH_PAD;
        const F64 maxy = std::max(start.mdV[1], goal.mdV[1]) + PATH_PAD;
        if ((maxx - minx) > PATH_MAX_DIM || (maxy - miny) > PATH_MAX_DIM)
        {
            idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS,
                           "target too far for pathfinding; use movement.teleport or move closer");
            return;
        }

        auto w = std::make_shared<PathWait>();
        w->call   = call;
        w->goal   = goal;
        w->minX   = minx;
        w->minY   = miny;
        w->cell   = PATH_CELL;
        w->cols   = (int)std::ceil((maxx - minx) / w->cell);
        w->rows   = (int)std::ceil((maxy - miny) / w->cell);
        const int n = w->cols * w->rows;
        w->cellZ.assign(n, PATH_Z_UNKNOWN);
        w->gscore.assign(n, 1e30f);
        w->parent.assign(n, -1);
        w->closed.assign(n, 0);

        auto cell_of = [&](const LLVector3d& p) -> int {
            int i = (int)((p.mdV[0] - minx) / w->cell);
            int j = (int)((p.mdV[1] - miny) / w->cell);
            i = std::max(0, std::min(w->cols - 1, i));
            j = std::max(0, std::min(w->rows - 1, j));
            return j * w->cols + i;
        };
        w->startIdx = cell_of(start);
        w->goalIdx  = cell_of(goal);
        // The avatar ROOT (getPositionGlobal) sits ~1m above its feet; seeding the
        // start cell with it makes the first step a ~1m drop past the step cap and
        // kills A* immediately (every target -> "no route"). Resolve the actual
        // floor the avatar stands on.
        F64 startFloorZ = start.mdV[2];
        {
            LLVector3d top = start; top.mdV[2] = start.mdV[2] + 1.0;
            LLVector3d bot = start; bot.mdV[2] = start.mdV[2] - 3.0;
            RayHit h = path_ray(top, bot);
            if (h.blocked) startFloorZ = h.point.mdV[2];
            else
            {
                const F32 land = (F32)LLWorld::getInstance()->resolveLandHeightGlobal(start);
                if ((F64)land < start.mdV[2] + 1.0) startFloorZ = (F64)land;
            }
        }
        w->cellZ[w->startIdx]  = startFloorZ;
        w->gscore[w->startIdx] = 0.f;
        w->open.push({ p_heur(*w, w->startIdx), w->startIdx });
        w->deadline = LLTimer::getTotalSeconds() + PATH_PLAN_SECS;
        g_path_waits.push_back(w);
        ensure_tick();
    }

    // ---- RLV gates ---------------------------------------------------------

    IDMCPGateResult gate_teleport(const boost::json::object& args, IDMCPGatePhase)
    {
        if (!IDMCPRlvGate::isEnabled()) return IDMCPGateResult();
        switch (tp_form(args))
        {
        case TP_LANDMARK:
            if (gRlvHandler.hasBehaviour(RLV_BHVR_TPLM))
                return IDMCPRlvGate::deny(RLV_BHVR_TPLM, "tplm");
            return IDMCPGateResult();
        case TP_LOCATION:
        {
            LLVector3d pos;
            const bool have = tp_location(args, pos);
            const bool blocked = have
                ? (RlvActions::isLocalTp(pos) ? !RlvActions::canTeleportToLocal(pos)
                                              : !RlvActions::canTeleportToLocation())
                : !RlvActions::canTeleportToLocation();
            if (blocked) return IDMCPRlvGate::deny(RLV_BHVR_TPLOC, "tploc");
            return IDMCPGateResult();
        }
        case TP_SLURL:
            // A SLURL resolves to a (usually remote) region location; gate on @tploc.
            if (!RlvActions::canTeleportToLocation())
                return IDMCPRlvGate::deny(RLV_BHVR_TPLOC, "tploc");
            return IDMCPGateResult();
        default:
            return IDMCPGateResult();   // invalid form; invoke will report it
        }
    }

    IDMCPGateResult gate_stand(const boost::json::object&, IDMCPGatePhase)
    {
        if (IDMCPRlvGate::isEnabled() && !RlvActions::canStand()) return deny("unsit");
        return IDMCPGateResult();
    }

    // ---- touching a point on a prim ------------------------------------------

    constexpr S32 TOUCH_MAX_HOLD_MS = 60000;
    constexpr F32 HUD_RAY_DEPTH     = 1024.f;

    // HUD drawables only intersect while the HUD render type is on, which the
    // pipeline enables only for its HUD pass (as lineSegmentIntersectInHUD does).
    struct HudRenderScope
    {
        explicit HudRenderScope(bool hud)
        {
            if (hud && !gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_HUD))
            {
                LLPipeline::toggleRenderType(LLPipeline::RENDER_TYPE_HUD);
                mToggled = true;
            }
        }
        ~HudRenderScope()
        {
            if (mToggled) LLPipeline::toggleRenderType(LLPipeline::RENDER_TYPE_HUD);
        }
        HudRenderScope(const HudRenderScope&) = delete;
        HudRenderScope& operator=(const HudRenderScope&) = delete;

    private:
        bool mToggled = false;
    };

    struct SurfaceHit
    {
        LLViewerObject* prim = nullptr;
        S32             face = -1;
        LLVector2       st;
        LLVector4a      pos;       // agent frame; HUD frame for a HUD prim
        LLVector4a      normal;
        LLVector4a      tangent;   // w = handedness
    };

    bool ray_hit(LLViewerObject* prim, const LLVector4a& start, const LLVector4a& end, S32 face, SurfaceHit& out)
    {
        if (!prim || prim->isDead()) return false;
        HudRenderScope hud(prim->isHUDAttachment());
        SurfaceHit h;
        h.pos.clear();
        h.normal.clear();
        h.tangent.clear();
        if (!prim->lineSegmentIntersect(start, end, face, true, true, true,
                                        &h.face, &h.pos, &h.st, &h.normal, &h.tangent))
        {
            return false;
        }
        h.prim = prim;
        out = h;
        return true;
    }

    // False while the prim's shape is unknown (no drawable yet, or a mesh whose
    // asset hasn't arrived).
    bool geometry_ready(LLViewerObject* prim)
    {
        LLVolume* volume = prim ? prim->getVolume() : nullptr;
        if (!volume || prim->mDrawable.isNull() || volume->getNumVolumeFaces() <= 0) return false;
        return !prim->isMesh() || volume->isMeshAssetLoaded();
    }

    LLVector4a barycentric(const LLVector4a& p0, const LLVector4a& p1, const LLVector4a& p2, F32 a, F32 b)
    {
        LLVector4a r = p0;
        r.mul(1.f - a - b);
        LLVector4a t = p1;
        t.mul(a);
        r.add(t);
        t = p2;
        t.mul(b);
        r.add(t);
        return r;
    }

    // The point of face `face` whose texture coordinate is st, found in the
    // face's triangles in texture space. Needs geometry_ready(prim).
    bool surface_from_st(LLViewerObject* prim, S32 face, const LLVector2& st, SurfaceHit& out)
    {
        LLVOVolume* vobj = dynamic_cast<LLVOVolume*>(prim);
        LLVolume* volume = prim->getVolume();
        if (!vobj || !volume || face < 0 || face >= volume->getNumVolumeFaces()) return false;
        volume->genTangents(face);
        const LLVolumeFace& vf = volume->getVolumeFace(face);
        if (!vf.mPositions || !vf.mNormals || !vf.mTangents || !vf.mTexCoords || !vf.mIndices) return false;

        constexpr F32 EPS = 1e-5f;
        for (S32 i = 0; i + 2 < vf.mNumIndices; i += 3)
        {
            const U16 i0 = vf.mIndices[i], i1 = vf.mIndices[i + 1], i2 = vf.mIndices[i + 2];
            const LLVector2 e1 = vf.mTexCoords[i1] - vf.mTexCoords[i0];
            const LLVector2 e2 = vf.mTexCoords[i2] - vf.mTexCoords[i0];
            const LLVector2 d  = st - vf.mTexCoords[i0];
            const F32 det = e1.mV[VX] * e2.mV[VY] - e2.mV[VX] * e1.mV[VY];
            if (std::fabs(det) < 1e-12f) continue;
            const F32 a = (d.mV[VX] * e2.mV[VY] - e2.mV[VX] * d.mV[VY]) / det;
            const F32 b = (e1.mV[VX] * d.mV[VY] - d.mV[VX] * e1.mV[VY]) / det;
            if (a < -EPS || b < -EPS || a + b > 1.f + EPS) continue;

            const LLVector4a p = barycentric(vf.mPositions[i0], vf.mPositions[i1], vf.mPositions[i2], a, b);
            const LLVector4a n = barycentric(vf.mNormals[i0], vf.mNormals[i1], vf.mNormals[i2], a, b);
            const LLVector4a t = barycentric(vf.mTangents[i0], vf.mTangents[i1], vf.mTangents[i2], a, b);

            out.prim = prim;
            out.face = face;
            out.st   = st;
            out.pos.load3(vobj->volumePositionToAgent(LLVector3(p.getF32ptr())).mV);
            out.normal.load3(vobj->volumeDirectionToAgent(LLVector3(n.getF32ptr())).mV);
            out.normal.normalize3fast();
            LLVector3 tdir = vobj->volumeDirectionToAgent(LLVector3(t.getF32ptr()));
            tdir.normVec();
            out.tangent.set(tdir.mV[VX], tdir.mV[VY], tdir.mV[VZ], t.getF32ptr()[3] < 0.f ? -1.f : 1.f);
            return true;
        }
        return false;
    }

    // LLPickInfo::getSurfaceInfo, from a hit we already have.
    void fill_surface(LLPickInfo& pick, const SurfaceHit& h)
    {
        pick.mObjectFace = h.face;
        pick.mSTCoords   = h.st;
        pick.mUVCoords   = h.st;
        LLDrawable* drawable = h.prim->mDrawable.get();
        if (drawable && h.face >= 0 && h.face < drawable->getNumFaces())
        {
            if (LLFace* facep = drawable->getFace(h.face))
            {
                pick.mUVCoords = facep->surfaceToTexture(h.st, h.pos, h.normal);
            }
        }
        pick.mIntersection.set(h.pos.getF32ptr());
        pick.mNormal.set(h.normal.getF32ptr());
        pick.mTangent.set(h.tangent.getF32ptr());

        LLVector4a binormal;
        binormal.setCross3(h.normal, h.tangent);
        binormal.mul(h.tangent.getF32ptr()[3]);
        pick.mBinormal.set(binormal.getF32ptr());

        pick.mBinormal.normalize();
        pick.mNormal.normalize();
        pick.mTangent.normalize();
        if (!h.prim->isHUDAttachment())
        {
            pick.mPosGlobal = gAgent.getPosGlobalFromAgent(pick.mIntersection);
        }
    }

    struct Touch
    {
        LLPickInfo pick;
        LLVector3  rlv_offset;   // touched point minus the prim's position (@fartouch)
        bool       surface = false;
        std::string reason;      // why a requested st/position fell back to a face-only touch
    };

    // The prim object.touch and movement.sit target: args[key] itself, or link N
    // of its linkset. On failure returns null and sets code and err.
    LLViewerObject* touch_prim(const boost::json::object& args, int& code, std::string& err, S32& link,
                               const char* key = "id")
    {
        link = 0;
        const std::string sid = arg_str(args, key);
        if (!looks_like_uuid(sid))
        {
            code = IDMCP_ERR_INVALID_PARAMS;
            err  = llformat("%s must be an object UUID", key);
            return nullptr;
        }
        LLViewerObject* prim = gObjectList.findObject(LLUUID(sid));
        if (!prim || prim->isDead() || prim->getPCode() != LL_PCODE_VOLUME)
        {
            code = IDMCP_ERR_NOT_FOUND;
            err  = "object not found or out of range";
            return nullptr;
        }
        if (!arg_has(args, "link")) return prim;
        F64 n = 0.0;
        if (!idmcp_obj::argNum(args, "link", n) || n != std::floor(n))
        {
            code = IDMCP_ERR_INVALID_PARAMS;
            err  = "link must be an integer (1 = the root)";
            return nullptr;
        }
        const std::vector<LLViewerObject*> links = idmcp_obj::linksOf(prim->getRootEdit());
        if (n < 1.0 || n > (F64)links.size())
        {
            code = IDMCP_ERR_INVALID_PARAMS;
            err  = llformat("link %d is out of range: this object has %d links (see object.get)",
                            (S32)n, (S32)links.size());
            return nullptr;
        }
        link = (S32)n;
        return links[(size_t)link - 1];
    }

    // Builds the touch on prim from args face / st / position. Returns why the
    // arguments don't work, or empty.
    std::string build_touch(const boost::json::object& args, LLViewerObject* prim, Touch& out)
    {
        out = Touch();
        out.pick.mPickType = LLPickInfo::PICK_OBJECT;
        out.pick.mObjectID = prim->getID();
        out.pick.mPickHUD  = prim->isHUDAttachment();
        out.pick.mPosGlobal = prim->getPositionGlobal();

        const bool has_st  = arg_has(args, "st");
        const bool has_pos = arg_has(args, "position");
        if (has_st && has_pos) return "give st or position, not both";

        S32 face = -1;
        if (arg_has(args, "face"))
        {
            F64 f = 0.0;
            const S32 num_tes = prim->getNumTEs();
            if (!idmcp_obj::argNum(args, "face", f) || f != std::floor(f) || f < 0.0 || f >= (F64)num_tes)
            {
                return llformat("face must be an integer from 0 to %d", num_tes - 1);
            }
            face = (S32)f;
        }
        out.pick.mObjectFace = (face >= 0) ? face : 0;

        const bool hud = prim->isHUDAttachment();
        SurfaceHit hit;
        if (has_st)
        {
            F32 st[2];
            if (!idmcp_obj::argNums(args, "st", 2, st)) return "st must be [s, t]";
            if (!geometry_ready(prim))
            {
                out.reason = "the object's shape hasn't loaded yet";
                return std::string();
            }
            if (!surface_from_st(prim, out.pick.mObjectFace, LLVector2(st[0], st[1]), hit))
            {
                return llformat("st [%g, %g] isn't on face %d", st[0], st[1], out.pick.mObjectFace);
            }
        }
        else if (has_pos)
        {
            F32 v[3];
            if (!idmcp_obj::argNums(args, "position", 3, v)) return "position must be [x, y, z]";
            if (!geometry_ready(prim))
            {
                out.reason = "the object's shape hasn't loaded yet";
                return std::string();
            }
            if (hud)
            {
                LLVector4a start, end;
                start.set(-HUD_RAY_DEPTH, v[1], v[2]);
                end.set(HUD_RAY_DEPTH, v[1], v[2]);
                if (!ray_hit(prim, start, end, face, hit)) return "position isn't on the object";
            }
            else
            {
                LLViewerRegion* region = prim->getRegion();
                if (!region)
                {
                    out.reason = "the object's region isn't known";
                    return std::string();
                }
                const LLVector3 target = region->getPosAgentFromRegion(LLVector3(v));

                // From the camera, as a click would be, and inward from outside the
                // prim, for a point the camera can't see; the hit nearer the target wins.
                SurfaceHit candidates[2];
                bool found[2] = { false, false };
                const LLVector3 cam = LLViewerCamera::getInstance()->getOrigin();
                LLVector3 dir = target - cam;
                const F32 dist = dir.normVec();
                if (dist > 0.001f)
                {
                    LLVector4a start, end;
                    start.load3(cam.mV);
                    end.load3((target + dir * 2.f).mV);
                    found[0] = ray_hit(prim, start, end, face, candidates[0]);
                }
                const LLVector3 center = prim->getRenderPosition();
                LLVector3 out_dir = target - center;
                if (out_dir.normVec() > 0.001f)
                {
                    LLVector4a start, end;
                    start.load3((target + out_dir * (prim->getScale().length() + 1.f)).mV);
                    end.load3(center.mV);
                    found[1] = ray_hit(prim, start, end, face, candidates[1]);
                }
                F32 best = F32_MAX;
                for (int i = 0; i < 2; ++i)
                {
                    if (!found[i]) continue;
                    const F32 d = dist_vec_squared(LLVector3(candidates[i].pos.getF32ptr()), target);
                    if (d < best)
                    {
                        best = d;
                        hit  = candidates[i];
                    }
                }
                if (!hit.prim) return "position isn't on the object";
            }
        }
        else
        {
            return std::string();
        }

        fill_surface(out.pick, hit);
        out.surface = true;
        if (!hud)
        {
            out.rlv_offset = LLVector3(gAgent.getPosGlobalFromAgent(out.pick.mIntersection) - prim->getPositionGlobal());
        }
        return std::string();
    }

    // The viewer's touch gates (LLToolPie / LLToolGrab): RlvActions::canTouch
    // and canInteract, both measuring @fartouch from the touched point.
    IDMCPGateResult rlv_touch(const LLViewerObject* prim, const LLVector3& offset)
    {
        if (!IDMCPRlvGate::isEnabled() || !prim) return IDMCPGateResult();
        if (!RlvActions::canInteract(prim, offset))
        {
            if (!prim->isHUDAttachment() && RlvActions::hasBehaviour(RLV_BHVR_INTERACT))
                return IDMCPRlvGate::deny(RLV_BHVR_INTERACT, "interact");
            return IDMCPRlvGate::deny(RLV_BHVR_FARTOUCH, "fartouch");
        }
        if (!RlvActions::canTouch(prim, offset))
        {
            const bool hud = prim->isHUDAttachment();
            if (hud && RlvActions::hasBehaviour(RLV_BHVR_TOUCHHUD))
                return IDMCPRlvGate::deny(RLV_BHVR_TOUCHHUD, "touchhud");
            if (!hud && RlvActions::hasBehaviour(RLV_BHVR_TOUCHALL))
                return IDMCPRlvGate::deny(RLV_BHVR_TOUCHALL, "touchall");
            if (!prim->isAttachment() && RlvActions::hasBehaviour(RLV_BHVR_TOUCHWORLD))
                return IDMCPRlvGate::deny(RLV_BHVR_TOUCHWORLD, "touchworld");
            if (prim->isAttachment() && !hud)
            {
                if (RlvActions::hasBehaviour(RLV_BHVR_TOUCHATTACH))
                    return IDMCPRlvGate::deny(RLV_BHVR_TOUCHATTACH, "touchattach");
                if (prim->permYouOwner() && RlvActions::hasBehaviour(RLV_BHVR_TOUCHATTACHSELF))
                    return IDMCPRlvGate::deny(RLV_BHVR_TOUCHATTACHSELF, "touchattachself");
                if (!prim->permYouOwner() && RlvActions::hasBehaviour(RLV_BHVR_TOUCHATTACHOTHER))
                    return IDMCPRlvGate::deny(RLV_BHVR_TOUCHATTACHOTHER, "touchattachother");
            }
            if (RlvActions::hasBehaviour(RLV_BHVR_FARTOUCH) && !hud)
                return IDMCPRlvGate::deny(RLV_BHVR_FARTOUCH, "fartouch");
            return IDMCPRlvGate::deny(RLV_BHVR_TOUCHTHIS, "touchthis");
        }
        return IDMCPGateResult();
    }

    IDMCPGateResult gate_touch(const boost::json::object& args, IDMCPGatePhase)
    {
        if (!IDMCPRlvGate::isEnabled()) return IDMCPGateResult();
        int code = 0;
        std::string err;
        S32 link = 0;
        LLViewerObject* prim = touch_prim(args, code, err, link);
        if (!prim) return IDMCPGateResult();
        Touch touch;
        build_touch(args, prim, touch);
        return rlv_touch(prim, touch.rlv_offset);
    }

    // LLToolGrab::startGrab: the root's offset from the touched prim, in the root's frame.
    LLVector3 grab_offset(LLViewerObject* prim)
    {
        LLViewerObject* root = (LLViewerObject*)prim->getRoot();
        const LLVector3 offset(root->getPositionGlobal() - prim->getPositionGlobal());
        LLQuaternion rotation = root->getRotation();
        rotation.conjQuat();
        return offset * rotation;
    }

    boost::json::object touch_result(LLViewerObject* prim, const Touch& touch)
    {
        boost::json::object o;
        o["touched"]   = true;
        o["object_id"] = prim->getID().asString();
        o["id"]        = prim->getID().asString();
        o["face"]      = touch.pick.mObjectFace;
        o["surface"]   = touch.surface;
        if (!touch.surface && !touch.reason.empty()) o["reason"] = touch.reason;
        if (touch.surface)
        {
            boost::json::array st, uv;
            st.push_back(idmcp_obj::round5(touch.pick.mSTCoords.mV[VX]));
            st.push_back(idmcp_obj::round5(touch.pick.mSTCoords.mV[VY]));
            uv.push_back(idmcp_obj::round5(touch.pick.mUVCoords.mV[VX]));
            uv.push_back(idmcp_obj::round5(touch.pick.mUVCoords.mV[VY]));
            o["st"] = std::move(st);
            o["uv"] = std::move(uv);
            LLVector3 pos = touch.pick.mIntersection;
            if (!prim->isHUDAttachment() && prim->getRegion())
            {
                pos = prim->getRegion()->getPosRegionFromAgent(pos);
            }
            o["position"] = idmcp_obj::vecJson(pos);
            o["normal"]   = idmcp_obj::vecJson(touch.pick.mNormal);
            o["binormal"] = idmcp_obj::vecJson(touch.pick.mBinormal);
        }
        return o;
    }

    // A touch held for a while: ObjectGrab now, ObjectDeGrab when the hold ends,
    // the call ends early, or it times out.
    class TouchHoldJob : public idmcp_obj::Job
    {
    public:
        TouchHoldJob(const IDMCPCallPtr& call, LLViewerObject* prim, const LLPickInfo& pick,
                     S32 hold_ms, boost::json::object result)
            : Job(call, hold_ms / 1000.0 + 5.0),
              mPrimId(prim->getID()),
              mPick(pick),
              mReleaseAt(LLTimer::getTotalSeconds() + hold_ms / 1000.0),
              mResult(std::move(result))
        {
            mResult["held_ms"] = hold_ms;
        }

    protected:
        void tick(F64 now) override
        {
            LLViewerObject* prim = gObjectList.findObject(mPrimId);
            if (!prim || prim->isDead())
            {
                fail(IDMCP_ERR_NOT_FOUND, "the object went away during the hold");
                return;
            }
            if (now >= mReleaseAt)
            {
                succeed(mResult);
            }
        }

        void teardown() override
        {
            LLViewerObject* prim = gObjectList.findObject(mPrimId);
            if (prim && !prim->isDead())
            {
                send_ObjectDeGrab_message(prim, mPick);
            }
        }

    private:
        LLUUID              mPrimId;
        LLPickInfo          mPick;
        F64                 mReleaseAt;
        boost::json::object mResult;
    };

    // ---- held controls and controller input ---------------------------------

    constexpr S32 CONTROL_MAX_HOLD_MS      = 60000;
    constexpr F64 GAME_CONTROL_RESEND_SECS = 1.0 / 30.0;

    struct ControlName
    {
        const char* name;
        U32         hold;   // asserted every tick while held
        U32         down;   // press edge, first tick only
        U32         up;     // release edge, last tick only
    };

    const ControlName CONTROL_NAMES[] = {
        { "fwd",        AGENT_CONTROL_AT_POS   | AGENT_CONTROL_FAST_AT,   0, 0 },
        { "back",       AGENT_CONTROL_AT_NEG   | AGENT_CONTROL_FAST_AT,   0, 0 },
        { "left",       AGENT_CONTROL_LEFT_POS | AGENT_CONTROL_FAST_LEFT, 0, 0 },
        { "right",      AGENT_CONTROL_LEFT_NEG | AGENT_CONTROL_FAST_LEFT, 0, 0 },
        { "up",         AGENT_CONTROL_UP_POS   | AGENT_CONTROL_FAST_UP,   0, 0 },
        { "down",       AGENT_CONTROL_UP_NEG   | AGENT_CONTROL_FAST_UP,   0, 0 },
        { "rot_left",   AGENT_CONTROL_YAW_POS,                            0, 0 },
        { "rot_right",  AGENT_CONTROL_YAW_NEG,                            0, 0 },
        { "lbutton",    0, AGENT_CONTROL_LBUTTON_DOWN,    AGENT_CONTROL_LBUTTON_UP },
        { "ml_lbutton", 0, AGENT_CONTROL_ML_LBUTTON_DOWN, AGENT_CONTROL_ML_LBUTTON_UP },
    };

    struct ControlSet
    {
        U32                hold = 0;
        U32                down = 0;
        U32                up   = 0;
        boost::json::array names;
    };

    // Empty on success, else why the list is invalid.
    std::string parse_controls(const boost::json::object& args, ControlSet& out)
    {
        auto it = args.find("controls");
        if (it == args.end() || !it->value().is_array() || it->value().as_array().empty())
            return "controls must be a non-empty array";
        for (const boost::json::value& v : it->value().as_array())
        {
            if (!v.is_string()) return "each control must be a string";
            const std::string n(v.as_string().c_str());
            const ControlName* hit = nullptr;
            for (const ControlName& c : CONTROL_NAMES)
            {
                if (n == c.name)
                {
                    hit = &c;
                    break;
                }
            }
            if (!hit) return "unknown control: " + n;
            out.hold |= hit->hold;
            out.down |= hit->down;
            out.up   |= hit->up;
            out.names.push_back(v);
        }
        return std::string();
    }

    IDMCPGateResult rlv_jump(U32 hold)
    {
        if (IDMCPRlvGate::isEnabled() && (hold & AGENT_CONTROL_UP_POS) && !gAgent.getFlying() && !RlvActions::canJump())
            return IDMCPRlvGate::deny(RLV_BHVR_JUMP, "jump");
        return IDMCPGateResult();
    }

    IDMCPGateResult rlv_control(const ControlSet& set, bool mouselook)
    {
        if (!IDMCPRlvGate::isEnabled()) return IDMCPGateResult();
        if (mouselook && !gAgentCamera.cameraMouselook() && !RlvActions::canChangeToMouselook())
            return IDMCPRlvGate::deny(RLV_BHVR_SETCAM_MOUSELOOK, "setcam_mouselook");
        return rlv_jump(set.hold);
    }

    IDMCPGateResult gate_control(const boost::json::object& args, IDMCPGatePhase)
    {
        ControlSet set;
        if (!parse_controls(args, set).empty()) return IDMCPGateResult();   // invoke reports it
        return rlv_control(set, idmcp_obj::argBool(args, "mouselook", false));
    }

    // The agent's control flags are cleared after every frame's AgentUpdate, so
    // a held key is set again on each tick until the hold ends.
    class ControlJob : public idmcp_obj::Job
    {
    public:
        ControlJob(const IDMCPCallPtr& call, const ControlSet& set, S32 hold_ms, bool entered_mouselook,
                   boost::json::object result)
            : Job(call, hold_ms / 1000.0 + 5.0),
              mHold(set.hold),
              mUp(set.up),
              mReleaseAt(LLTimer::getTotalSeconds() + hold_ms / 1000.0),
              mStartFrame(LLFrameTimer::getFrameCount()),
              mEnteredMouselook(entered_mouselook),
              mResult(std::move(result))
        {
            ++g_controls_held;
        }

    protected:
        void tick(F64 now) override
        {
            if (now >= mReleaseAt && (!mUp || LLFrameTimer::getFrameCount() >= mStartFrame + 2))
            {
                succeed(mResult);
                return;
            }
            if (failIfDenied(rlv_jump(mHold))) return;
            if (!gAgent.isMovementLocked())
            {
                gAgent.setControlFlags(mHold);
            }
        }

        void teardown() override
        {
            --g_controls_held;
            gAgent.clearControlFlags(mHold);
            if (mUp) gAgent.setControlFlags(mUp);
            if (mEnteredMouselook && gAgentCamera.cameraMouselook())
            {
                gAgentCamera.changeCameraToDefault();
            }
        }

    private:
        U32                 mHold;
        U32                 mUp;
        F64                 mReleaseAt;
        U32                 mStartFrame;
        bool                mEnteredMouselook;
        boost::json::object mResult;
    };

    // ---- sitting ---------------------------------------------------------------

    constexpr F64 SIT_WAIT_SECS      = 5.0;
    constexpr F64 SIT_WALK_WAIT_SECS = 30.0;
    constexpr F32 SIT_MOVED_M        = 0.05f;

    // The offset AgentRequestSit carries, in prim's own frame: args offset as
    // given, or args position (region metres) turned into that frame the way the
    // pie menu's Sit Here does. Returns why the arguments don't work, or empty.
    std::string sit_offset(const boost::json::object& args, LLViewerObject* prim, LLVector3& offset)
    {
        offset = LLVector3::zero;
        const bool has_offset = arg_has(args, "offset");
        const bool has_pos    = arg_has(args, "position");
        if (has_offset && has_pos) return "give offset or position, not both";
        if (has_offset && !idmcp_obj::argNums(args, "offset", 3, offset.mV))
            return "offset must be [x, y, z] in metres";
        if (has_pos)
        {
            LLVector3 pos_region;
            if (!idmcp_obj::argNums(args, "position", 3, pos_region.mV))
                return "position must be [x, y, z] in region metres";
            if (!prim->getRegion()) return "the object has no region";
            const LLVector3 pos_agent = prim->getRegion()->getPosAgentFromRegion(pos_region);
            offset = (pos_agent - prim->getRenderPosition()) * ~prim->getRenderRotation();
        }
        return std::string();
    }

    // RlvActions::canSit or canGroundSit said no: name the restriction.
    IDMCPGateResult sit_denial()
    {
        const bool sitting = isAgentAvatarValid() && gAgentAvatarp->isSitting();
        if (gRlvHandler.hasBehaviour(RLV_BHVR_SIT))                return IDMCPRlvGate::deny(RLV_BHVR_SIT, "sit");
        if (sitting && gRlvHandler.hasBehaviour(RLV_BHVR_UNSIT))   return IDMCPRlvGate::deny(RLV_BHVR_UNSIT, "unsit");
        if (sitting && gRlvHandler.hasBehaviour(RLV_BHVR_STANDTP)) return IDMCPRlvGate::deny(RLV_BHVR_STANDTP, "standtp");
        if (gRlvHandler.hasBehaviour(RLV_BHVR_SITTP))              return IDMCPRlvGate::deny(RLV_BHVR_SITTP, "sittp");
        return IDMCPRlvGate::deny(RLV_BHVR_FARTOUCH, "fartouch");
    }

    IDMCPGateResult rlv_ground_sit()
    {
        if (!IDMCPRlvGate::isEnabled() || RlvActions::canGroundSit()) return IDMCPGateResult();
        return sit_denial();
    }

    IDMCPGateResult rlv_sit(const boost::json::object& args)
    {
        if (!IDMCPRlvGate::isEnabled()) return IDMCPGateResult();
        if (idmcp_obj::argBool(args, "ground", false)) return rlv_ground_sit();
        int code = 0;
        std::string err;
        S32 link = 0;
        LLViewerObject* prim = touch_prim(args, code, err, link, "object_id");
        if (!prim) return IDMCPGateResult();   // invoke reports it
        LLVector3 offset;
        if (!sit_offset(args, prim, offset).empty()) return IDMCPGateResult();
        return RlvActions::canSit(prim, offset) ? IDMCPGateResult() : sit_denial();
    }

    IDMCPGateResult gate_sit(const boost::json::object& args, IDMCPGatePhase)
    {
        return rlv_sit(args);
    }

    LLViewerObject* agent_seat()
    {
        if (!isAgentAvatarValid() || !gAgentAvatarp->isSitting()) return nullptr;
        return dynamic_cast<LLViewerObject*>(gAgentAvatarp->getParent());
    }

    bool sit_autopilot_on()
    {
        return gAgent.getAutoPilot() && gAgent.getAutoPilotBehaviorName() == "Sit";
    }

    // Done when the avatar sits on the target linkset (on the requested link, if
    // one was given). Starting on that linkset, the seat or the spot must change.
    class SitJob : public idmcp_obj::Job
    {
    public:
        SitJob(const IDMCPCallPtr& call, LLViewerObject* prim, bool want_link)
            : Job(call, SIT_WALK_WAIT_SECS + 5.0),
              mStart(LLTimer::getTotalSeconds()),
              mRootId(prim->getRootEdit()->getID()),
              mPrimId(prim->getID()),
              mWantLink(want_link)
        {
            ++g_sits_in_flight;
            if (LLViewerObject* seat = agent_seat())
            {
                mWasOnLinkset = seat->getRootEdit() == prim->getRootEdit();
                mStartSeatId  = seat->getID();
                mStartLocal   = gAgentAvatarp->getPosition();
            }
        }

    protected:
        void tick(F64 now) override
        {
            LLViewerObject* root = gObjectList.findObject(mRootId);
            if (!root || root->isDead())
            {
                if (sit_autopilot_on()) gAgent.stopAutoPilot(false);
                fail(IDMCP_ERR_NOT_FOUND, "the object is gone");
                return;
            }
            if (sit_autopilot_on())
            {
                mWalked    = true;
                mLastPilot = now;
            }
            LLViewerObject* seat = agent_seat();
            if (on_target(seat) && moved(seat))
            {
                answer(seat);
                return;
            }
            const F64 until = mWalked ? llmin(mStart + SIT_WALK_WAIT_SECS, mLastPilot + SIT_WAIT_SECS)
                                      : mStart + SIT_WAIT_SECS;
            if (now >= until)
            {
                if (sit_autopilot_on()) gAgent.stopAutoPilot(false);
                if (mWasOnLinkset && seat && seat->getID() == mStartSeatId)
                {
                    answer(seat);
                    return;
                }
                boost::json::object data = state(seat);
                std::string msg;
                if (!seat)
                    msg = (isAgentAvatarValid() && gAgentAvatarp->isSitting()) ? "the sit didn't land: you are sitting on the ground"
                                                                               : "the sit didn't land: you are not sitting";
                else if (seat->getRootEdit() && seat->getRootEdit()->getID() == mRootId)
                    msg = llformat("the sit didn't land on link %d: you are on link %d (seat_id %s)",
                                   idmcp_obj::linkNumberOf(gObjectList.findObject(mPrimId)),
                                   idmcp_obj::linkNumberOf(seat), seat->getID().asString().c_str());
                else
                    msg = "the sit didn't land: you are seated on another object (seat_id " + seat->getID().asString() + ")";
                fail(IDMCP_ERR_TIMEOUT, msg, std::move(data));
            }
        }

        void teardown() override
        {
            --g_sits_in_flight;
            if (sit_autopilot_on()) gAgent.stopAutoPilot(false);
        }

    private:
        bool on_target(LLViewerObject* seat) const
        {
            return seat && seat->getRootEdit() && seat->getRootEdit()->getID() == mRootId
                && (!mWantLink || seat->getID() == mPrimId);
        }

        bool moved(LLViewerObject* seat) const
        {
            return !mWasOnLinkset || seat->getID() != mStartSeatId
                || dist_vec(gAgentAvatarp->getPosition(), mStartLocal) > SIT_MOVED_M;
        }

        boost::json::object state(LLViewerObject* seat) const
        {
            boost::json::object o;
            o["sitting"]   = isAgentAvatarValid() && gAgentAvatarp->isSitting();
            o["on_target"] = on_target(seat);
            o["object_id"] = mPrimId.asString();
            if (seat)
            {
                o["seat_id"] = seat->getID().asString();
                if (seat->getRootEdit() && seat->getRootEdit()->getID() == mRootId)
                    o["link"] = idmcp_obj::linkNumberOf(seat);
            }
            if (mWasOnLinkset) o["moved"] = seat && moved(seat);
            o["walked"] = mWalked;
            return o;
        }

        void answer(LLViewerObject* seat)
        {
            succeed(state(seat));
        }

        F64       mStart;
        F64       mLastPilot = 0.0;
        LLUUID    mRootId;
        LLUUID    mPrimId;
        bool      mWantLink;
        bool      mWasOnLinkset = false;
        LLUUID    mStartSeatId;
        LLVector3 mStartLocal;
        bool      mWalked = false;
    };

    int g_ground_arrival = 0;   // 0 walking, 1 arrived, -1 gave up

    void ground_sit_arrived(bool success, void*)
    {
        g_ground_arrival = success ? 1 : -1;
    }

    // The Sit On Ground menu: stand up first if seated, walk to the spot when
    // one was given, then sit where the avatar stands.
    class GroundSitJob : public idmcp_obj::Job
    {
    public:
        GroundSitJob(const IDMCPCallPtr& call, bool stand_first, bool has_target, const LLVector3d& target)
            : Job(call, SIT_WALK_WAIT_SECS + SIT_WAIT_SECS * 2 + 5.0),
              mPhase(stand_first ? STAND : (has_target ? WALK : SIT)),
              mPhaseStart(LLTimer::getTotalSeconds()),
              mHasTarget(has_target),
              mTarget(target)
        {
            ++g_sits_in_flight;
        }

    protected:
        void tick(F64 now) override
        {
            const bool sitting = isAgentAvatarValid() && gAgentAvatarp->isSitting();
            switch (mPhase)
            {
            case STAND:
                if (sitting)
                {
                    if (now - mPhaseStart >= SIT_WAIT_SECS) answer();
                    return;
                }
                mPhase      = mHasTarget ? WALK : SIT;
                mPhaseStart = now;
                return;
            case WALK:
                if (!mWalkStarted)
                {
                    if (!isAgentAvatarValid())
                    {
                        fail(IDMCP_ERR_CAP_UNAVAIL, "your avatar isn't loaded");
                        return;
                    }
                    g_ground_arrival = 0;
                    mWalkStarted = true;
                    mWalked = (gAgent.getPositionGlobal() - mTarget).magVec() > 0.7;
                    const LLQuaternion rot = gAgentAvatarp->getRotation();
                    gAgent.startAutoPilotGlobal(mTarget, "Sit", &rot, ground_sit_arrived, nullptr, 0.7f);
                    if (!gAgent.getAutoPilot()) g_ground_arrival = -1;
                    return;
                }
                if (g_ground_arrival == 0)
                {
                    if (now - mPhaseStart < SIT_WALK_WAIT_SECS) return;
                    if (sit_autopilot_on()) gAgent.stopAutoPilot(false);
                }
                if (g_ground_arrival != 1)
                {
                    answer();
                    return;
                }
                mPhase = SIT;
                [[fallthrough]];
            case SIT:
                if (failIfDenied(rlv_ground_sit())) return;
                gAgent.setFlying(false);
                gAgent.clearControlFlags(AGENT_CONTROL_STAND_UP);
                gAgent.setControlFlags(AGENT_CONTROL_SIT_ON_GROUND);
                mPhase      = WAIT;
                mPhaseStart = now;
                return;
            case WAIT:
                if ((sitting && !agent_seat()) || now - mPhaseStart >= SIT_WAIT_SECS) answer();
                return;
            }
        }

        void teardown() override
        {
            --g_sits_in_flight;
            if (sit_autopilot_on()) gAgent.stopAutoPilot(false);
        }

    private:
        void answer()
        {
            const bool sitting = isAgentAvatarValid() && gAgentAvatarp->isSitting();
            boost::json::object o;
            o["sitting"] = sitting;
            o["ground"]  = sitting && !agent_seat();
            o["walked"]  = mWalked;
            succeed(o);
        }

        enum Phase { STAND, WALK, SIT, WAIT };
        Phase      mPhase;
        F64        mPhaseStart;
        bool       mHasTarget;
        LLVector3d mTarget;
        bool       mWalkStarted = false;
        bool       mWalked      = false;
    };

    // GameControlData, as the Second Life viewer sends it (message_template.msg documents the
    // axis, button and mode numbering).
    constexpr size_t GAME_AXES      = 6;
    constexpr size_t GAME_MODE_AXES = 7;

    struct GameState
    {
        U8               mode = 0;
        std::vector<S16> axes;        // canonical, up to GAME_AXES
        U32              buttons = 0;
        std::vector<S16> mode_axes;   // semantic, up to the mode's axis count
        U32              mode_buttons = 0;
    };

    const char* const GAME_MODES[] = { "avatar", "mouselook", "flycam", "captive", "cursor" };

    U8 game_mode_axis_count(U8 mode)
    {
        switch (mode)
        {
            case 0: case 1: case 3: return 5;   // avatar, mouselook, captive
            case 2:                 return 7;   // flycam
            case 4:                 return 6;   // cursor
            default:                return 0;
        }
    }

    std::string parse_game_axes(const boost::json::object& args, const char* key, size_t limit,
                                std::vector<S16>& out)
    {
        auto it = args.find(key);
        if (it == args.end()) return std::string();
        if (!it->value().is_array()) return llformat("%s must be an array", key);
        for (const boost::json::value& v : it->value().as_array())
        {
            if (!v.is_object()) return llformat("each of %s must be {index, value}", key);
            const boost::json::object& a = v.as_object();
            F64 index = 0.0;
            F64 value = 0.0;
            if (!idmcp_obj::argNum(a, "index", index) || index != std::floor(index) || index < 0.0
                || index >= (F64)limit)
                return llformat("%s index must be an integer from 0 to %d", key, (S32)limit - 1);
            if (!idmcp_obj::argNum(a, "value", value) || value < -1.0 || value > 1.0)
                return llformat("%s value must be a number from -1 to 1", key);
            if (out.size() <= (size_t)index) out.resize((size_t)index + 1, 0);
            out[(size_t)index] = (S16)std::lround(value * 32767.0);
        }
        return std::string();
    }

    std::string parse_game_buttons(const boost::json::object& args, const char* key, U32& out)
    {
        auto it = args.find(key);
        if (it == args.end()) return std::string();
        if (!it->value().is_array()) return llformat("%s must be an array", key);
        for (const boost::json::value& v : it->value().as_array())
        {
            F64 b = 0.0;
            if      (v.is_int64())  b = (F64)v.as_int64();
            else if (v.is_uint64()) b = (F64)v.as_uint64();
            else if (v.is_double()) b = v.as_double();
            else return llformat("each of %s must be an integer from 0 to 31", key);
            if (b != std::floor(b) || b < 0.0 || b > 31.0)
                return llformat("each of %s must be an integer from 0 to 31", key);
            out |= 1u << (U32)b;
        }
        return std::string();
    }

    // Empty on success, else why the input is invalid.
    std::string parse_game_control(const boost::json::object& args, GameState& s)
    {
        const std::string mode = arg_str(args, "mode");
        if (mode.empty())
        {
            s.mode = gAgentCamera.cameraMouselook() ? 1
                   : (isAgentAvatarValid() && gAgentAvatarp->isSitting()) ? 3 : 0;
        }
        else
        {
            auto m = std::find(std::begin(GAME_MODES), std::end(GAME_MODES), mode);
            if (m == std::end(GAME_MODES)) return "mode must be avatar, mouselook, flycam, captive or cursor";
            s.mode = (U8)(m - std::begin(GAME_MODES));
        }

        std::string bad = parse_game_axes(args, "axes", GAME_AXES, s.axes);
        if (bad.empty()) bad = parse_game_buttons(args, "buttons", s.buttons);
        if (bad.empty()) bad = parse_game_axes(args, "mode_axes", game_mode_axis_count(s.mode), s.mode_axes);
        if (!bad.empty()) return bad;
        if (args.contains("mode_buttons"))
            bad = parse_game_buttons(args, "mode_buttons", s.mode_buttons);
        else
            s.mode_buttons = s.buttons;
        return bad;
    }

    U8 g_game_packet = 0;

    // This build has no prehashed names for GameControlData, so it goes out by name.
    bool send_game_control(const GameState& s, bool release)
    {
        LLViewerRegion* region = gAgent.getRegion();
        if (!region) return false;
        LLMessageSystem* msg = gMessageSystem;
        msg->newMessage("GameControlData");
        msg->nextBlock("AgentData");
        msg->addUUID("AgentID", gAgent.getID());
        msg->addUUID("SessionID", gAgent.getSessionID());
        msg->addU8("Packet", g_game_packet++);
        msg->addU8("ActionMode", s.mode);
        if (!release)
        {
            for (S16 v : s.axes)
            {
                msg->nextBlock("Axes");
                msg->addS16("Value", v);
            }
            if (s.buttons)
            {
                msg->nextBlock("Buttons");
                msg->addU32("Flags", s.buttons);
            }
            for (S16 v : s.mode_axes)
            {
                msg->nextBlock("ModeAxes");
                msg->addS16("Value", v);
            }
            if (s.mode_buttons)
            {
                msg->nextBlock("ModeButtons");
                msg->addU32("Flags", s.mode_buttons);
            }
        }
        region->sendMessage();
        return true;
    }

    // true / false once the region's simulator features have arrived; null before.
    boost::json::value region_game_control_enabled()
    {
        LLViewerRegion* region = gAgent.getRegion();
        if (!region || !region->simulatorFeaturesReceived()) return nullptr;
        LLSD features;
        region->getSimulatorFeatures(features);
        return features.has("GameControlEnabled") && features["GameControlEnabled"].asBoolean();
    }

    bool g_game_control_active = false;

    class GameControlJob : public idmcp_obj::Job
    {
    public:
        GameControlJob(const IDMCPCallPtr& call, GameState state, S32 hold_ms, boost::json::object result)
            : Job(call, hold_ms / 1000.0 + 5.0),
              mState(std::move(state)),
              mReleaseAt(LLTimer::getTotalSeconds() + hold_ms / 1000.0),
              mLastSent(LLTimer::getTotalSeconds()),
              mResult(std::move(result))
        {
            g_game_control_active = true;
        }

    protected:
        void tick(F64 now) override
        {
            if (now >= mReleaseAt)
            {
                succeed(mResult);
                return;
            }
            if (now - mLastSent < GAME_CONTROL_RESEND_SECS) return;
            if (send_game_control(mState, false)) mLastSent = now;
        }

        void teardown() override
        {
            g_game_control_active = false;
            send_game_control(mState, true);
        }

    private:
        GameState             mState;
        F64                   mReleaseAt;
        F64                   mLastSent;
        boost::json::object   mResult;
    };

    // Worn HUD prims hit by the ray, nearest first wins.
    bool hud_hit(const LLVector4a& start, const LLVector4a& end, SurfaceHit& out)
    {
        if (!isAgentAvatarValid()) return false;
        bool found = false;
        F32 best = F32_MAX;
        for (const auto& kv : gAgentAvatarp->mAttachmentPoints)
        {
            LLViewerJointAttachment* pt = kv.second;
            if (!pt || !pt->getIsHUDAttachment()) continue;
            for (const LLPointer<LLViewerObject>& att : pt->mAttachedObjects)
            {
                for (LLViewerObject* prim : idmcp_obj::linksOf(att.get()))
                {
                    SurfaceHit h;
                    if (!ray_hit(prim, start, end, -1, h)) continue;
                    LLVector4a delta;
                    delta.setSub(h.pos, start);
                    const F32 d = delta.dot3(delta).getF32();
                    if (d < best)
                    {
                        best  = d;
                        out   = h;
                        found = true;
                    }
                }
            }
        }
        return found;
    }
}

// ---------------------------------------------------------------------------

void idmcp_register_movement_tools(IDMCPToolRegistry& reg)
{
    // movement.teleport ------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "movement.teleport";
        t.description =
            "Teleport your avatar. Provide EXACTLY ONE destination: "
            "{\"landmark_item_id\"} (a landmark inventory item UUID), "
            "{\"global_position\":[x,y,z]} (grid-global metres - get one from "
            "search.places or avatars.getNearby), {\"avatar_id\"} (a nearby avatar "
            "to teleport to), or {\"slurl\"} (a Second Life location URL - "
            "maps.secondlife.com/secondlife/Region/x/y/z, secondlife://Region/x/y/z, "
            "or an app/teleport SLURL; its region name is resolved automatically). "
            "Teleport is slow; this waits up to 60s and returns "
            "{status:\"arrived\"|\"failed\"|\"timeout\", region, global_position} where the region "
            "put you, plus distance from the requested spot for a position or SLURL (a landing point "
            "can move you; a large distance after \"arrived\" means the region kept you in place). "
            "Blocked by RLV @tplm (landmark) or @tploc/@tplocal (location/slurl).";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"landmark_item_id":{"type":"string"},"global_position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"avatar_id":{"type":"string"},"slurl":{"type":"string"}},"additionalProperties":false})");
        t.gate = gate_teleport;
        t.invoke = [](const boost::json::object& args, const IDMCPCallPtr& call)
        {
            if (movement_busy())
            {
                idmcp_tool_err(call, IDMCP_ERR_CAP_UNAVAIL,
                               "a movement is already in progress; wait for it to finish before the next move");
                return;
            }
            LLVector3d target;
            bool       has_target = false;
            switch (tp_form(args))
            {
            case TP_LANDMARK:
            {
                const std::string spec = arg_str(args, "landmark_item_id");
                if (!looks_like_uuid(spec))
                {
                    idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "landmark_item_id must be a UUID");
                    return;
                }
                LLViewerInventoryItem* item = gInventory.getItem(LLUUID(spec));
                if (!item)
                {
                    idmcp_tool_err(call, IDMCP_ERR_NOT_FOUND, "landmark item not found in inventory");
                    return;
                }
                if (item->getType() != LLAssetType::AT_LANDMARK)
                {
                    idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "that inventory item is not a landmark");
                    return;
                }
                gAgent.teleportViaLandmark(item->getAssetUUID());
                break;
            }
            case TP_LOCATION:
            {
                LLVector3d& pos = target;
                if (!tp_location(args, pos))
                {
                    idmcp_tool_err(call, IDMCP_ERR_NOT_FOUND,
                                   "could not resolve destination (avatar not in range?)");
                    return;
                }
                gAgent.teleportViaLocation(pos);
                has_target = true;
                break;
            }
            case TP_SLURL:
            {
                // A SLURL names a region + local x/y/z. Resolve the region name to a
                // handle asynchronously, then teleport there and arm the arrival wait
                // in the callback. (url_callback_t is a std::function - capturing OK.)
                LLSLURL slurl(arg_str(args, "slurl"));
                if (slurl.getType() != LLSLURL::LOCATION)
                {
                    idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS,
                                   "not a location SLURL (expected maps.secondlife.com/secondlife/Region/x/y/z "
                                   "or secondlife://Region/x/y/z)");
                    return;
                }
                const LLVector3 local_pos = slurl.getPosition();
                g_slurl_resolving = true;
                LLWorldMapMessage::getInstance()->sendNamedRegionRequest(
                    slurl.getRegion(),
                    [call, local_pos](U64 region_handle, const std::string&, const LLUUID&, bool)
                    {
                        g_slurl_resolving = false;
                        if (region_handle == 0)
                        {
                            idmcp_tool_err(call, IDMCP_ERR_NOT_FOUND,
                                           "could not resolve the SLURL's region (not found)");
                            return;
                        }
                        const LLVector3d global_pos = from_region_handle(region_handle) + LLVector3d(local_pos);
                        gAgent.teleportViaLocation(global_pos);
                        if (gAgent.getTeleportState() == LLAgent::TELEPORT_NONE)
                        {
                            idmcp_tool_err(call, IDMCP_ERR_PERMISSION,
                                           "teleport did not start (blocked by RLV, or not fully logged in)");
                            return;
                        }
                        start_tp_wait(call, &global_pos);
                    },
                    slurl.getSLURLString(),
                    /*teleport*/ true);
                return;   // deferred: the callback teleports and arms the arrival wait
            }
            default:
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS,
                               "provide exactly one of landmark_item_id, global_position, avatar_id, slurl");
                return;
            }

            // Blocked/no-op paths (RLV, pre-login) return without starting a
            // request, leaving the state at TELEPORT_NONE - detect that and error
            // now rather than hanging to the 60s deadline.
            if (gAgent.getTeleportState() == LLAgent::TELEPORT_NONE)
            {
                idmcp_tool_err(call, IDMCP_ERR_PERMISSION,
                               "teleport did not start (blocked by RLV, or not fully logged in)");
                return;
            }
            start_tp_wait(call, has_target ? &target : nullptr);
        };
        reg.add(std::move(t));
    }

    // movement.sit -----------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "movement.sit";
        t.description =
            "Sit your avatar on an in-world object ({\"object_id\"} UUID, loaded in range), "
            "optionally on {\"link\"} N of its linkset and at a spot: {\"offset\"}:[x,y,z] in "
            "the prim's own frame or {\"position\"}:[x,y,z] in region metres. Also switches "
            "seats while seated. {\"ground\":true} without an object sits on the ground, "
            "walking to {\"position\"} first when given. Waits up to 5s, or 30s when the "
            "avatar walks to the seat, and returns {sitting, on_target, object_id, seat_id, link, walked}, "
            "plus {moved} when you were already on that object or {ground} for ground sits. "
            "Errors with where you are when the sit doesn't land on the target. "
            "Blocked by RLV @sit, @unsit, @standtp, @sittp and @fartouch.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"object_id":{"type":"string"},"link":{"type":"integer","minimum":1},"offset":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"ground":{"type":"boolean"}},"additionalProperties":false})");
        t.gate    = gate_sit;
        t.timeout = SIT_WALK_WAIT_SECS + SIT_WAIT_SECS * 2 + 10.0;
        t.invoke = [](const boost::json::object& args, const IDMCPCallPtr& call)
        {
            if (movement_busy())
            {
                idmcp_tool_err(call, IDMCP_ERR_CAP_UNAVAIL,
                               "a movement is already in progress; wait for it to finish before the next move");
                return;
            }
            if (!isAgentAvatarValid())
            {
                idmcp_tool_err(call, IDMCP_ERR_CAP_UNAVAIL, "your avatar isn't loaded");
                return;
            }

            if (idmcp_obj::argBool(args, "ground", false))
            {
                if (arg_has(args, "object_id") || arg_has(args, "link") || arg_has(args, "offset"))
                {
                    idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS,
                                   "a ground sit takes no object_id, link or offset");
                    return;
                }
                const bool has_target = arg_has(args, "position");
                LLVector3d target;
                if (has_target)
                {
                    LLVector3 pos_region;
                    if (!idmcp_obj::argNums(args, "position", 3, pos_region.mV))
                    {
                        idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "position must be [x, y, z] in region metres");
                        return;
                    }
                    LLViewerRegion* region = gAgent.getRegion();
                    if (!region)
                    {
                        idmcp_tool_err(call, IDMCP_ERR_CAP_UNAVAIL, "not in a region");
                        return;
                    }
                    target = region->getPosGlobalFromRegion(pos_region);
                }
                const IDMCPGateResult g = rlv_ground_sit();
                if (!g.allowed)
                {
                    idmcp_tool_err(call, IDMCP_ERR_RLV_RESTRICTED, idmcp_obj::rlvErrorMessage(g),
                                   idmcp_obj::rlvErrorData(g, "commit"));
                    return;
                }
                const bool sitting = gAgentAvatarp->isSitting();
                if (sitting && !has_target && !agent_seat())
                {
                    boost::json::object o;
                    o["sitting"] = true;
                    o["ground"]  = true;
                    o["walked"]  = false;
                    idmcp_tool_ok(call, o);
                    return;
                }
                if (sitting) gAgent.standUp();
                idmcp_obj::Job::launch(std::make_shared<GroundSitJob>(call, sitting, has_target, target));
                return;
            }

            if (!arg_has(args, "object_id"))
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "give object_id, or ground:true");
                return;
            }
            int code = 0;
            std::string err;
            S32 link = 0;
            LLViewerObject* prim = touch_prim(args, code, err, link, "object_id");
            if (!prim)
            {
                idmcp_tool_err(call, code, err);
                return;
            }
            LLVector3 offset;
            const std::string bad = sit_offset(args, prim, offset);
            if (!bad.empty())
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, bad);
                return;
            }
            if (!prim->getRegion())
            {
                idmcp_tool_err(call, IDMCP_ERR_NOT_FOUND, "object not found or out of range");
                return;
            }
            const IDMCPGateResult g = rlv_sit(args);
            if (!g.allowed)
            {
                idmcp_tool_err(call, IDMCP_ERR_RLV_RESTRICTED, idmcp_obj::rlvErrorMessage(g),
                               idmcp_obj::rlvErrorData(g, "commit"));
                return;
            }
            if (gRlvHandler.hasBehaviour(RLV_BHVR_STANDTP) && !gAgentAvatarp->isSitting())
            {
                gRlvHandler.setSitSource(gAgent.getPositionGlobal());
            }

            auto job = std::make_shared<SitJob>(call, prim, link > 0);

            gMessageSystem->newMessageFast(_PREHASH_AgentRequestSit);
            gMessageSystem->nextBlockFast(_PREHASH_AgentData);
            gMessageSystem->addUUIDFast(_PREHASH_AgentID, gAgent.getID());
            gMessageSystem->addUUIDFast(_PREHASH_SessionID, gAgent.getSessionID());
            gMessageSystem->nextBlockFast(_PREHASH_TargetObject);
            gMessageSystem->addUUIDFast(_PREHASH_TargetID, prim->getID());
            gMessageSystem->addVector3Fast(_PREHASH_Offset, offset);
            prim->getRegion()->sendReliableMessage();

            idmcp_obj::Job::launch(job);
        };
        reg.add(std::move(t));
    }

    // movement.stand ---------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "movement.stand";
        t.description =
            "Stand your avatar up (if sitting). Waits up to 5s and returns "
            "{sitting}. Blocked by RLV @unsit.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{},"additionalProperties":false})");
        t.gate = gate_stand;
        t.invoke = [](const boost::json::object&, const IDMCPCallPtr& call)
        {
            if (movement_busy())
            {
                idmcp_tool_err(call, IDMCP_ERR_CAP_UNAVAIL,
                               "a movement is already in progress; wait for it to finish before the next move");
                return;
            }
            gAgent.standUp();
            start_poll_wait(call, /*want_sitting*/ false, LLUUID::null);
        };
        reg.add(std::move(t));
    }

    // movement.walkTo --------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "movement.walkTo";
        t.description =
            "Walk your avatar to a spot on foot (the viewer's autopilot / 'move to "
            "here'). Provide EXACTLY ONE target: {\"global_position\":[x,y,z]}, "
            "{\"object_id\"} (walk to an in-world object), or {\"avatar_id\"} (walk "
            "to a nearby avatar). Best for short in-region moves; waits up to 60s and "
            "returns {status:\"arrived\"|\"stopped\", distance}. Always on foot - it "
            "will NOT fly, even for far or elevated targets (pass {\"fly\":true} to "
            "allow flying). Set {\"pathfind\":true} to ROUTE AROUND obstacles and "
            "through doorways (a raycast-grid A* that finds a walkable path on the "
            "current floor, then walks it) instead of the straight line - use it for "
            "cluttered/multi-room spaces; it takes ~1s to plan and returns "
            "{status, distance, waypoints}. For longer hops use movement.teleport. "
            "Optional {\"stop_distance\"} metres (default 1.5).";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"global_position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"object_id":{"type":"string"},"avatar_id":{"type":"string"},"stop_distance":{"type":"number"},"fly":{"type":"boolean"},"pathfind":{"type":"boolean"},"probe":{"type":"boolean"}},"additionalProperties":false})");
        t.invoke = [](const boost::json::object& args, const IDMCPCallPtr& call)
        {
            if (movement_busy())
            {
                idmcp_tool_err(call, IDMCP_ERR_CAP_UNAVAIL,
                               "a movement is already in progress; wait for it to finish before the next move");
                return;
            }
            const int n = (int)arg_has(args, "global_position")
                        + (int)arg_has(args, "object_id")
                        + (int)arg_has(args, "avatar_id");
            if (n != 1)
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS,
                               "provide exactly one of global_position, object_id, avatar_id");
                return;
            }
            LLVector3d target;
            if (!walk_target(args, target))
            {
                idmcp_tool_err(call, IDMCP_ERR_NOT_FOUND,
                               "could not resolve destination (object/avatar not in range?)");
                return;
            }

            F32 stop_distance = 1.5f;
            auto sit = args.find("stop_distance");
            if (sit != args.end())
            {
                if      (sit->value().is_double()) stop_distance = (F32)sit->value().as_double();
                else if (sit->value().is_int64())  stop_distance = (F32)sit->value().as_int64();
            }

            // Pathfinding: route around obstacles / through doorways (raycast grid +
            // A*, on foot) instead of the straight-line autopilot. Deferred.
            if (auto it = args.find("pathfind");
                it != args.end() && it->value().is_bool() && it->value().as_bool())
            {
                auto pit = args.find("probe");
                if (pit != args.end() && pit->value().is_bool() && pit->value().as_bool())
                {
                    path_probe(call);   // diagnostic: report the start-position rays, no move
                    return;
                }
                start_path(call, target);
                return;
            }

            // Default to NO flying regardless of distance/height (autopilot would
            // otherwise force flight past ~30m or over a height delta). Opt in with {fly}.
            bool allow_fly = false;
            if (auto it = args.find("fly"); it != args.end() && it->value().is_bool())
            {
                allow_fly = it->value().as_bool();
            }

            gAgent.startAutoPilotGlobal(target, "idmcp walkTo", nullptr, nullptr, nullptr,
                                        stop_distance, /*rot_threshold*/ 0.03f, /*allow_flying*/ allow_fly);
            start_walk_wait(call, target);
        };
        reg.add(std::move(t));
    }

    // movement.turn ----------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "movement.turn";
        t.description =
            "Turn your avatar in place, without walking. Provide EXACTLY ONE: "
            "{\"degrees\"} a relative turn (positive = left / counter-clockwise, "
            "negative = right), or something to face - {\"global_position\":[x,y,z]}, "
            "{\"object_id\"}, or {\"avatar_id\"}. Returns {turned, facing:[x,y,z], "
            "heading_deg} (heading 0 = East, 90 = North).";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"degrees":{"type":"number"},"global_position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"object_id":{"type":"string"},"avatar_id":{"type":"string"}},"additionalProperties":false})");
        t.invoke = [](const boost::json::object& args, const IDMCPCallPtr& call)
        {
            const int n = (int)arg_has(args, "degrees")
                        + (int)arg_has(args, "global_position")
                        + (int)arg_has(args, "object_id")
                        + (int)arg_has(args, "avatar_id");
            if (n != 1)
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS,
                               "provide exactly one of degrees, global_position, object_id, avatar_id");
                return;
            }

            if (arg_has(args, "degrees"))
            {
                double deg = 0.0;
                auto it = args.find("degrees");
                if      (it->value().is_double()) deg = it->value().as_double();
                else if (it->value().is_int64())  deg = (double)it->value().as_int64();
                gAgent.yaw((F32)(deg * DEG_TO_RAD));
            }
            else
            {
                LLVector3d tgt;
                if (!walk_target(args, tgt))
                {
                    idmcp_tool_err(call, IDMCP_ERR_NOT_FOUND,
                                   "could not resolve what to face (object/avatar not in range?)");
                    return;
                }
                const LLVector3d d3 = tgt - gAgent.getPositionGlobal();
                LLVector3 dir((F32)d3.mdV[0], (F32)d3.mdV[1], 0.f);   // keep upright
                if (dir.lengthSquared() < 1e-4f)
                {
                    idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "target coincides with your position");
                    return;
                }
                dir.normalize();
                gAgent.resetAxes(dir);
            }

            const LLVector3 at = gAgent.getAtAxis();
            boost::json::object o;
            o["turned"] = true;
            boost::json::array fa;
            fa.push_back((double)at.mV[0]); fa.push_back((double)at.mV[1]); fa.push_back((double)at.mV[2]);
            o["facing"]      = std::move(fa);
            o["heading_deg"] = (double)(std::atan2((double)at.mV[1], (double)at.mV[0]) * RAD_TO_DEG);
            idmcp_tool_ok(call, o);
        };
        reg.add(std::move(t));
    }

    // agent.control ----------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "agent.control";
        t.description =
            "Press and hold movement keys or the left mouse button for {\"hold_ms\"} (up to 60000), "
            "the way scripted vehicles, weapons and games that take your controls see them. Use "
            "\"ml_lbutton\" with {\"mouselook\":true} for the mouselook button. Blocked by RLV @jump "
            "(for \"up\" on the ground) and @setcam_mouselook.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"controls":{"type":"array","items":{"type":"string","enum":["fwd","back","left","right","up","down","rot_left","rot_right","lbutton","ml_lbutton"]},"minItems":1},"hold_ms":{"type":"integer","minimum":0,"maximum":60000},"mouselook":{"type":"boolean"}},"required":["controls","hold_ms"],"additionalProperties":false})");
        t.gate    = gate_control;
        t.timeout = CONTROL_MAX_HOLD_MS / 1000.0 + 10.0;
        t.invoke = [](const boost::json::object& args, const IDMCPCallPtr& call)
        {
            ControlSet set;
            const std::string bad = parse_controls(args, set);
            if (!bad.empty())
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, bad);
                return;
            }
            F64 h = 0.0;
            if (!idmcp_obj::argNum(args, "hold_ms", h) || h != std::floor(h) || h < 0.0 || h > CONTROL_MAX_HOLD_MS)
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS,
                               llformat("hold_ms must be an integer from 0 to %d", CONTROL_MAX_HOLD_MS));
                return;
            }
            const S32  hold_ms   = (S32)h;
            const bool mouselook = idmcp_obj::argBool(args, "mouselook", false);

            if (movement_busy())
            {
                idmcp_tool_err(call, IDMCP_ERR_CAP_UNAVAIL,
                               "a movement is already in progress; wait for it to finish before the next move");
                return;
            }
            if (set.hold && gAgent.isMovementLocked())
            {
                idmcp_tool_err(call, IDMCP_ERR_CAP_UNAVAIL, "movement keys are locked");
                return;
            }
            const IDMCPGateResult g = rlv_control(set, mouselook);
            if (!g.allowed)
            {
                idmcp_tool_err(call, IDMCP_ERR_RLV_RESTRICTED, idmcp_obj::rlvErrorMessage(g),
                               idmcp_obj::rlvErrorData(g, "commit"));
                return;
            }

            bool entered_mouselook = false;
            if (mouselook && !gAgentCamera.cameraMouselook())
            {
                gAgentCamera.changeCameraToMouselook(false);
                if (!gAgentCamera.cameraMouselook())
                {
                    idmcp_tool_err(call, IDMCP_ERR_CAP_UNAVAIL, "could not enter mouselook");
                    return;
                }
                entered_mouselook = true;
            }

            gAgent.setControlFlags(set.hold | set.down);

            boost::json::object result;
            result["controls"]  = set.names;
            result["held_ms"]   = hold_ms;
            result["mouselook"] = gAgentCamera.cameraMouselook();
            idmcp_obj::Job::launch(std::make_shared<ControlJob>(call, set, hold_ms, entered_mouselook, std::move(result)));
        };
        reg.add(std::move(t));
    }

    // agent.gameControl ------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "agent.gameControl";
        t.description =
            "Send game controller input for {\"hold_ms\"} (up to 60000), then release it. "
            "{\"axes\":[{index, value}]} sets the controller's axes 0-5 (left X/Y, right X/Y, left and "
            "right trigger) from -1 to 1, and {\"buttons\"} lists pressed buttons 0-31. {\"mode\"} is "
            "avatar, mouselook, flycam, captive or cursor (default: from what the avatar is doing); "
            "{\"mode_axes\"} and {\"mode_buttons\"} set that mode's movement values (mode_buttons "
            "defaults to buttons); with none of them it sends an all-zero (rest) state. The result's "
            "region_game_control_enabled says whether the region accepts controller input (null while "
            "unknown).";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"axes":{"type":"array","items":{"type":"object","properties":{"index":{"type":"integer","minimum":0,"maximum":5},"value":{"type":"number","minimum":-1,"maximum":1}},"required":["index","value"],"additionalProperties":false}},"buttons":{"type":"array","items":{"type":"integer","minimum":0,"maximum":31}},"mode":{"type":"string","enum":["avatar","mouselook","flycam","captive","cursor"]},"mode_axes":{"type":"array","items":{"type":"object","properties":{"index":{"type":"integer","minimum":0,"maximum":6},"value":{"type":"number","minimum":-1,"maximum":1}},"required":["index","value"],"additionalProperties":false}},"mode_buttons":{"type":"array","items":{"type":"integer","minimum":0,"maximum":31}},"hold_ms":{"type":"integer","minimum":0,"maximum":60000}},"required":["hold_ms"],"additionalProperties":false})");
        t.timeout = CONTROL_MAX_HOLD_MS / 1000.0 + 10.0;
        t.invoke = [](const boost::json::object& args, const IDMCPCallPtr& call)
        {
            GameState state;
            const std::string bad = parse_game_control(args, state);
            if (!bad.empty())
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, bad);
                return;
            }
            F64 h = 0.0;
            if (!idmcp_obj::argNum(args, "hold_ms", h) || h != std::floor(h) || h < 0.0 || h > CONTROL_MAX_HOLD_MS)
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS,
                               llformat("hold_ms must be an integer from 0 to %d", CONTROL_MAX_HOLD_MS));
                return;
            }
            const S32 hold_ms = (S32)h;

            if (g_game_control_active)
            {
                idmcp_tool_err(call, IDMCP_ERR_BUSY, "controller input is already being held");
                return;
            }
            if (!send_game_control(state, false))
            {
                idmcp_tool_err(call, IDMCP_ERR_NOT_LOGGED_IN, "not connected to a region");
                return;
            }

            boost::json::object result;
            result["mode"]         = GAME_MODES[state.mode];
            result["buttons"]      = state.buttons;
            result["mode_buttons"] = state.mode_buttons;
            result["held_ms"]      = hold_ms;
            result["region_game_control_enabled"] = region_game_control_enabled();
            idmcp_obj::Job::launch(std::make_shared<GameControlJob>(call, std::move(state), hold_ms,
                                                                    std::move(result)));
        };
        reg.add(std::move(t));
    }

    // agent.getLocation ------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "agent.getLocation";
        t.description =
            "Where your avatar is right now: region name, global + region-local "
            "position, and current parcel (name, owner, area, and restriction "
            "flags). No arguments. Hidden by RLV @showloc.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{},"additionalProperties":false})");
        t.invoke = [](const boost::json::object&, const IDMCPCallPtr& call)
        {
            boost::json::object out;

            // RLV @showloc hides the agent's location everywhere in the human UI
            // (mini-map, About Land, position readouts). Mirror that: report only
            // that the location is hidden, none of the identifying fields.
            if (IDMCPRlvGate::isEnabled() && !RlvActions::canShowLocation())
            {
                out["location_hidden"] = true;
                idmcp_tool_ok(call, out);
                return;
            }

            boost::json::object region;
            if (LLViewerRegion* r = gAgent.getRegion())
            {
                region["name"] = r->getName();
            }
            out["region"] = std::move(region);

            const LLVector3d g = gAgent.getPositionGlobal();
            const LLVector3  l = gAgent.getPositionAgent();
            boost::json::object pos;
            boost::json::array ga; ga.push_back(g.mdV[0]); ga.push_back(g.mdV[1]); ga.push_back(g.mdV[2]);
            boost::json::array la; la.push_back((double)l.mV[0]); la.push_back((double)l.mV[1]); la.push_back((double)l.mV[2]);
            pos["global"] = std::move(ga);
            pos["region"] = std::move(la);
            out["position"] = std::move(pos);

            if (LLParcel* p = LLViewerParcelMgr::getInstance()->getAgentParcel())
            {
                boost::json::object parcel;
                parcel["name"]      = p->getName();
                parcel["owner_id"]  = p->getOwnerID().asString();
                parcel["area"]      = p->getArea();
                parcel["raw_flags"] = (int64_t)p->getParcelFlags();
                boost::json::object flags;
                flags["damage"]          = p->getAllowDamage();
                flags["fly"]             = p->getAllowFly();
                flags["scripts"]         = p->getAllowOtherScripts();
                flags["build"]           = p->getAllowModify();
                flags["terraform"]       = p->getAllowTerraform();
                flags["push_restricted"] = p->getRestrictPushObject();
                flags["for_sale"]        = p->getForSale();
                parcel["flags"] = std::move(flags);
                out["parcel"] = std::move(parcel);
            }

            idmcp_tool_ok(call, out);
        };
        reg.add(std::move(t));
    }

    // object.touch -----------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "object.touch";
        t.description =
            "Touch an in-world object or one of your HUDs, which operates vendors, doors, "
            "and RLV furniture. Aim at a spot with {\"face\", \"st\":[s,t]} or "
            "{\"position\":[x,y,z]} (region coordinates; HUD coordinates for a HUD), and "
            "hold the touch with {\"hold_ms\"} up to 60000. Any dialog the object opens "
            "arrives through notifications.list. Blocked by RLV @touch* restrictions, "
            "@fartouch and @interact.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"id":{"type":"string"},"link":{"type":"integer","minimum":1},"face":{"type":"integer","minimum":0},"st":{"type":"array","items":{"type":"number"},"minItems":2,"maxItems":2},"position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"hold_ms":{"type":"integer","minimum":0,"maximum":60000}},"required":["id"],"additionalProperties":false})");
        t.gate    = gate_touch;
        t.timeout = TOUCH_MAX_HOLD_MS / 1000.0 + 10.0;
        t.invoke = [](const boost::json::object& args, const IDMCPCallPtr& call)
        {
            int code = 0;
            std::string err;
            S32 link = 0;
            LLViewerObject* prim = touch_prim(args, code, err, link);
            if (!prim)
            {
                idmcp_tool_err(call, code, err);
                return;
            }

            S32 hold_ms = 0;
            if (arg_has(args, "hold_ms"))
            {
                F64 h = 0.0;
                if (!idmcp_obj::argNum(args, "hold_ms", h) || h != std::floor(h) || h < 0.0 || h > TOUCH_MAX_HOLD_MS)
                {
                    idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS,
                                   llformat("hold_ms must be an integer from 0 to %d", TOUCH_MAX_HOLD_MS));
                    return;
                }
                hold_ms = (S32)h;
            }

            Touch touch;
            const std::string bad = build_touch(args, prim, touch);
            if (!bad.empty())
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, bad);
                return;
            }

            const IDMCPGateResult g = rlv_touch(prim, touch.rlv_offset);
            if (!g.allowed)
            {
                idmcp_tool_err(call, IDMCP_ERR_RLV_RESTRICTED, idmcp_obj::rlvErrorMessage(g),
                               idmcp_obj::rlvErrorData(g, "commit"));
                return;
            }

            boost::json::object result = touch_result(prim, touch);
            if (link > 0) result["link"] = link;

            send_ObjectGrab_message(prim, touch.pick, grab_offset(prim));
            if (hold_ms <= 0)
            {
                send_ObjectDeGrab_message(prim, touch.pick);
                idmcp_tool_ok(call, result);
                return;
            }
            idmcp_obj::Job::launch(std::make_shared<TouchHoldJob>(call, prim, touch.pick, hold_ms, std::move(result)));
        };
        reg.add(std::move(t));
    }

    // hud.click --------------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "hud.click";
        t.description =
            "Click a button on one of YOUR worn HUDs by screen coordinate. "
            "{\"x\"},{\"y\"} are normalized 0..1 from the TOP-LEFT, exactly as you'd "
            "read a screenshot - take one with vision.snapshot {show_hud:true} to see "
            "where the HUD buttons are, then aim here. Only registers a hit on a HUD "
            "(not the world - use object.touch for in-world objects). Returns "
            "{clicked, object_id, face, st, uv}. Blocked by RLV @touchhud.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"probe":{"type":"boolean"}},"required":["x","y"],"additionalProperties":false})");
        t.invoke = [](const boost::json::object& args, const IDMCPCallPtr& call)
        {
            auto num = [&](const char* k, double dflt) -> double {
                auto it = args.find(k);
                if (it == args.end()) return dflt;
                if (it->value().is_double()) return it->value().as_double();
                if (it->value().is_int64())  return (double)it->value().as_int64();
                return dflt;
            };
            auto bl = [&](const char* k) -> bool {
                auto it = args.find(k);
                return it != args.end() && it->value().is_bool() && it->value().as_bool();
            };
            double nx = num("x", -1.0), ny = num("y", -1.0);
            if (nx < 0.0 || nx > 1.0 || ny < 0.0 || ny > 1.0)
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "x and y must be 0..1 (from top-left)");
                return;
            }

            // LLViewerWindow::mousePointHUD for the point at (x, y) of the world view.
            const LLRect wrs  = gViewerWindow->getWorldViewRectScaled();
            const F32    zoom = gAgentCamera.mHUDCurZoom;
            if (wrs.getHeight() <= 0 || zoom <= 0.f)
            {
                idmcp_tool_err(call, IDMCP_ERR_CAP_UNAVAIL, "the HUD has no size right now");
                return;
            }
            const F32 aspect = (F32)wrs.getWidth() / (F32)wrs.getHeight();
            const F32 hud_y  = -(F32)(nx - 0.5) * aspect / zoom;
            const F32 hud_z  = (F32)(0.5 - ny) / zoom;
            LLVector4a start, end;
            start.set(-HUD_RAY_DEPTH, hud_y, hud_z);
            end.set(HUD_RAY_DEPTH, hud_y, hud_z);

            SurfaceHit hit;
            const bool found = hud_hit(start, end, hit);
            LLViewerObject* obj = found ? hit.prim : nullptr;

            // probe:true reports the mapping and what the ray hit, WITHOUT clicking.
            if (bl("probe"))
            {
                boost::json::array view;
                view.push_back(wrs.mLeft); view.push_back(wrs.mBottom); view.push_back(wrs.getWidth()); view.push_back(wrs.getHeight());
                boost::json::array hud_pt;
                hud_pt.push_back(idmcp_obj::round5(hud_y)); hud_pt.push_back(idmcp_obj::round5(hud_z));
                boost::json::object dbg;
                dbg["world_view_scaled"] = std::move(view);
                dbg["hud_zoom"]          = idmcp_obj::round5(zoom);
                dbg["hud_point"]         = std::move(hud_pt);
                dbg["hit_object"]        = obj ? obj->getID().asString() : std::string();
                dbg["hit_face"]          = found ? hit.face : -1;
                boost::json::object o;
                o["probe"] = true;
                o["debug"] = std::move(dbg);
                idmcp_tool_ok(call, o);
                return;
            }

            if (!obj)
            {
                idmcp_tool_err(call, IDMCP_ERR_NOT_FOUND,
                               "no HUD at that coordinate (screenshot with vision.snapshot show_hud:true to aim)");
                return;
            }
            const IDMCPGateResult g = rlv_touch(obj, LLVector3::zero);
            if (!g.allowed)
            {
                idmcp_tool_err(call, IDMCP_ERR_RLV_RESTRICTED, idmcp_obj::rlvErrorMessage(g),
                               idmcp_obj::rlvErrorData(g, "commit"));
                return;
            }

            LLPickInfo pick;
            pick.mPickType = LLPickInfo::PICK_OBJECT;
            pick.mObjectID = obj->getID();
            pick.mPickHUD  = true;
            fill_surface(pick, hit);

            send_ObjectGrab_message(obj, pick, grab_offset(obj));
            send_ObjectDeGrab_message(obj, pick);

            boost::json::object o;
            o["clicked"]   = true;
            o["object_id"] = obj->getID().asString();
            o["face"]      = pick.mObjectFace;
            boost::json::array st, uv;
            st.push_back(idmcp_obj::round5(pick.mSTCoords.mV[VX]));
            st.push_back(idmcp_obj::round5(pick.mSTCoords.mV[VY]));
            uv.push_back(idmcp_obj::round5(pick.mUVCoords.mV[VX]));
            uv.push_back(idmcp_obj::round5(pick.mUVCoords.mV[VY]));
            o["st"] = std::move(st);
            o["uv"] = std::move(uv);
            idmcp_tool_ok(call, o);
        };
        reg.add(std::move(t));
    }

    // ao.getStatus -----------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "ao.getStatus";
        t.description =
            "Idyll Animation Overlay (AO) status: {enabled, stands_enabled, "
            "current_set, sets:[names]}. No arguments.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{},"additionalProperties":false})");
        t.invoke = [](const boost::json::object&, const IDMCPCallPtr& call)
        {
            boost::json::object o;
            o["enabled"]        = gSavedPerAccountSettings.getBOOL("UseAO");
            o["stands_enabled"] = gSavedPerAccountSettings.getBOOL("UseAOStands");
            o["current_set"]    = AOEngine::instance().getCurrentSetName();
            boost::json::array sets;
            for (const AOSet* s : AOEngine::instance().getSetList())
            {
                if (!s) continue;
                boost::json::value v;
                v = s->getName();
                sets.push_back(std::move(v));
            }
            o["sets"] = std::move(sets);
            idmcp_tool_ok(call, o);
        };
        reg.add(std::move(t));
    }

    // ao.setEnabled ----------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "ao.setEnabled";
        t.description =
            "Turn the Idyll AO on or off ({\"enabled\"} boolean). Returns "
            "{enabled}.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"enabled":{"type":"boolean"}},"required":["enabled"],"additionalProperties":false})");
        t.invoke = [](const boost::json::object& args, const IDMCPCallPtr& call)
        {
            auto it = args.find("enabled");
            if (it == args.end() || !it->value().is_bool())
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "enabled (boolean) is required");
                return;
            }
            const bool enabled = it->value().as_bool();
            // Drive the per-account setting; its commit signal runs AOEngine::enable.
            gSavedPerAccountSettings.setBOOL("UseAO", enabled);
            boost::json::object o;
            o["enabled"] = enabled;
            idmcp_tool_ok(call, o);
        };
        reg.add(std::move(t));
    }

    // ao.selectSet -----------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "ao.selectSet";
        t.description =
            "Switch the active AO set by name ({\"name\"}; see ao.getStatus for the "
            "list). Returns {current_set}.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"name":{"type":"string"}},"required":["name"],"additionalProperties":false})");
        t.invoke = [](const boost::json::object& args, const IDMCPCallPtr& call)
        {
            const std::string name = arg_str(args, "name");
            if (name.empty())
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "name is required");
                return;
            }
            if (!AOEngine::instance().selectSetByName(name))
            {
                idmcp_tool_err(call, IDMCP_ERR_NOT_FOUND,
                               "no AO set by that name (see ao.getStatus sets)");
                return;
            }
            boost::json::object o;
            o["current_set"] = name;
            idmcp_tool_ok(call, o);
        };
        reg.add(std::move(t));
    }

    // ao.cycle ---------------------------------------------------------------
    {
        IDMCPTool t;
        t.name = "ao.cycle";
        t.description =
            "Cycle the current AO stand to the next/previous animation "
            "({\"direction\"} \"next\"(default)|\"prev\"). Returns {cycled, direction}.";
        t.input_schema = boost::json::parse(
            R"({"type":"object","properties":{"direction":{"type":"string","enum":["next","prev"]}},"additionalProperties":false})");
        t.invoke = [](const boost::json::object& args, const IDMCPCallPtr& call)
        {
            std::string dir = arg_str(args, "direction");
            if (dir.empty()) dir = "next";
            if (dir != "next" && dir != "prev")
            {
                idmcp_tool_err(call, IDMCP_ERR_INVALID_PARAMS, "direction must be next or prev");
                return;
            }
            AOEngine::instance().cycle(dir == "prev" ? AOEngine::CyclePrevious : AOEngine::CycleNext);
            boost::json::object o;
            o["cycled"]    = true;
            o["direction"] = dir;
            idmcp_tool_ok(call, o);
        };
        reg.add(std::move(t));
    }
}
