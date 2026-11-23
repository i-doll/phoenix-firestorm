/**
 * @file idmcp.h
 * @brief <ID> Minimal, stable facade for the embedded MCP server.
 *
 * Part of Five's custom Firestorm fork. Custom code carries an `ID` prefix.
 *
 * The heavy MCP headers (boost/json, sockets, the tool registry) pull in a lot
 * and change often as tools are added. Large viewer translation units that only
 * need to *drive* the server (llstartup, llappviewer, llpaneldirbrowser) include
 * THIS header only — it forward-declares everything and never changes — so
 * editing MCP internals never forces those expensive TUs to recompile.
 */

#ifndef ID_IDMCP_H
#define ID_IDMCP_H

#include <string>

class LLChat;
class LLMessageSystem;
class LLUUID;
class LLVector3d;

namespace idmcp
{
    // Instantiate the server (installs the enable-setting watcher) and start it
    // if IDMCPServerEnabled is set. Call once at login (STATE_STARTED).
    void startupInit();

    // Stop the server: close sockets, fail in-flight calls, drop the poll.
    // Call from LLAppViewer::disconnectViewer().
    void shutdown();

    // Directory-search reply hooks, called from LLPanelDirBrowser reply handlers.
    void onDirPeopleReply(LLMessageSystem* msg);
    void onDirPlacesReply(LLMessageSystem* msg);
    void onDirGroupsReply(LLMessageSystem* msg);
    void onDirEventsReply(LLMessageSystem* msg);
    void onDirLandReply(LLMessageSystem* msg);
    void onDirClassifiedReply(LLMessageSystem* msg);
    void onGroupNoticesListReply(LLMessageSystem* msg);

    // Full ObjectProperties reply hook (name resolution for avatars.getWorn),
    // called from the ObjectProperties message handler. Used instead of the
    // Family variant, which the sim does not answer for others' attachments.
    void onObjectProperties(LLMessageSystem* msg);

    // ScriptRunningReply hook (a script's compiler and running state for
    // object.setScriptExperience), called from LLLiveLSLEditor::processScriptRunningReply.
    void onScriptRunningReply(LLMessageSystem* msg);

    // Agent chat bridge hooks, called from FSLSLBridge::lslToViewer. A message
    // heard on an agent-opened bridge listen, and open/close/error status for a
    // requested listen. (channel is S32/int.)
    void onBridgeChat(int channel, const LLUUID& from, const std::string& name, const std::string& text);
    void onBridgeChatStatus(bool opened, int channel, const std::string& error);

    // Nearby chat hook (chat.history), called from process_chat_from_simulator with
    // the final line (RLV filters applied) and the speaking object's owner.
    void onNearbyChat(const LLChat& chat, const LLUUID& owner_id, const std::string& text);

    // PayPriceReply hook (object.payPrices), called from the one PayPriceReply
    // handler in llstartup.cpp before the pay floater reads the reply.
    void onPayPriceReply(LLMessageSystem* msg);

    // Sound recorder hooks (sounds.recent, object.get details), called before the
    // audio engine, blacklist and mute filters so they work without audio. via is
    // "update" (ObjectUpdate sound fields, sent on every full update), "message"
    // (AttachedSound) or "gain" (AttachedSoundGainChange; sound_id and owner_id
    // unused). A negative radius means the message carried none.
    void onObjectSound(const LLUUID& object_id, const LLUUID& sound_id, const LLUUID& owner_id,
                       float gain, float radius, unsigned char flags, const char* via);
    // A full ObjectUpdate for an avatar; keeps the texture animation the region sent for it.
    void onAvatarUpdate(LLMessageSystem* msg, unsigned int block_num, const LLUUID& avatar_id);
    void onSoundTrigger(const LLUUID& sound_id, const LLUUID& owner_id, const LLUUID& object_id,
                        const LLUUID& parent_id, const LLVector3d& pos, float gain);

    // Close all agent chat-bridge listens (called from IDMCPServer::stop so a
    // scarce bridge listen slot is never leaked past the server's lifetime).
    void stopAllBridgeListens();
}

#endif // ID_IDMCP_H
