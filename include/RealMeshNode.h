#ifndef REALMESH_NODE_H
#define REALMESH_NODE_H

#include "RealMeshTypes.h"
#include "RealMeshRadio.h"
#include "RealMeshRouter.h"
#include "RealMeshBbs.h"
#include "RealMeshArchive.h"
#include "RealMeshClock.h"
#include "RealMeshPacket.h"
#include "RealMeshSegments.h"
#include "RealMeshAdmin.h"
#include "RealMeshNoiseFloor.h"
#include "RealMeshQuickMessages.h"
#include "RealMeshWaypoints.h"
#include "RealMeshNeighbourInfo.h"
#include <Preferences.h>

// ============================================================================
// Node Identity and Management System
// ============================================================================

// A message handed to the application (display, BLE app, serial console)
struct ReceivedMessage {
    uint32_t id;
    String from;           // full address of the sender
    String text;
    bool isPublic;         // sent to "svet" (everyone)
    bool isEmergency;
    uint8_t priority = PRIORITY_DIRECT;  // as it arrived (a backbone may have lowered it)
    bool isEncrypted;      // only this node could read it
    String channel;        // private channel name, empty for svet and direct
    uint8_t hops;          // 1 = heard straight from the sender
    int16_t rssi;
    float snr;
    uint32_t receivedAtMs; // millis()
    bool fromHistory = false;  // missed earlier, replayed by a backbone node
    uint16_t ageMinutes = 0;   // ...this long ago it was sent (roughly)
};

class RealMeshNode {
public:
    // Node states
    enum NodeState {
        STATE_INITIALIZING,
        STATE_NAME_CONFLICT,
        STATE_DISCOVERING,
        STATE_OPERATIONAL,
        STATE_ERROR
    };
    
    // Constructor
    RealMeshNode();
    
    // Initialize node (loads or creates identity)
    bool begin(const String& desiredNodeId = "", const String& desiredSubdomain = "");
    
    // Main processing loop (call regularly)
    void loop();
    
    // Shutdown node
    void shutdown();
    
    // Identity management
    NodeAddress getOwnAddress() const { return ownAddress; }
    NodeUUID getOwnUUID() const { return ownAddress.uuid; }
    NodeState getCurrentState() const { return currentState; }
    void setDesiredName(const String& nodeId, const String& subdomain);
    bool isNameAvailable(const String& nodeId, const String& subdomain);
    
    // Node status
    void setStationary(bool stationary);   // kept across restarts
    bool setTxPower(int8_t dbm);           // applied now and kept
    bool isStationary() const { return router ? router->getOwnStatus() == NODE_STATIONARY : false; }
    // Backbone = stationary node: fixed, powered, carries traffic for others
    bool isBackbone() const { return isStationary(); }
    const char* roleName() const { return isBackbone() ? "backbone" : "client"; }
    bool backboneNearby() const { return router ? router->backboneNearby() : false; }
    // Power saving applies to client nodes only
    bool powerSaveActive() const;
    size_t waitingForRouteCount() const { return router ? router->getWaitingForRouteCount() : 0; }
    
    // Messaging interface. Each returns the message ID (0 = refused).
    // "svet" or "@" as target sends to everyone, "#name" to a private channel.
    // priority applies to direct messages (PRIORITY_DIRECT, or e.g.
    // PRIORITY_IMPORTANT); public and channel messages go at PRIORITY_PUBLIC
    // priority 0: the node's own choice for direct messages (priorities())
    uint32_t sendMessage(const String& targetAddress, const String& message, uint8_t priority = 0);
    uint32_t sendPublicMessage(const String& message);
    uint32_t sendEmergencyMessage(const String& message, uint8_t repeats = 0);
    // Traceroute to name@subdomain. Returns the trace ID, or 0 (see getLastSendError)
    uint32_t sendTrace(const String& targetAddress);
    // Full address of a node known by its short ID, or "?xx" with its hex ID
    String nameForShortId(uint8_t id) const;
    // SOS to everyone with the last position the phone sent, repeated a
    // few times (RM_SOS_REPEATS) so nodes that missed it hear it later
    uint32_t sendSOS();
    String buildSosText();
    size_t maxMessageLength(const String& targetAddress);

    // Encrypted direct messages
    String keyFingerprint() const { return RealMeshKeys::fingerprint(keys.ownPublic()); }
    // Code both owners can compare to be sure nobody is in between ("" = no key yet)
    String securityCode(const String& address);
    bool hasKeyFor(const String& address);
    bool forgetKey(const String& address);
    bool requestKey(const String& address);
    size_t knownKeyCount() const { return keys.peerCount(); }

    // Private channels (RealMeshChannels.h), kept across restarts
    const RealMeshChannels& channelList() const { return channels; }
    // key = nullptr makes a new random key. False: bad name, or no room.
    bool addChannel(const String& name, const uint8_t* key = nullptr);
    bool removeChannel(const String& name);
    // Remote administration (RealMeshAdmin.h). The admin list says who may
    // send commands to this node; sendAdminCommand asks another node and
    // its answer comes back through setOnAdminReply. Returns the tag, or 0
    // (see getLastSendError).
    const RealMeshAdminList& adminList() const { return admins; }

    // Blocked nodes: their messages are not shown (an SOS still is)
    const RealMeshBlockList& blockList() const { return blocked; }
    bool block(const String& address);
    bool unblock(const String& address);
    uint32_t hiddenCount() const { return hiddenMessages; }

    // "Who hears me?": ask the neighbours to answer with how well they hear
    // us. Results come through setOnProbeDone after about probeWindowMs().
    // False if one is running or the last one was under a minute ago.
    bool probeNeighbours();
    bool probeRunning() const { return router && router->probeRunning(); }
    uint32_t probeWindowMs() const { return router ? router->probeWindowMs() : 0; }
    const std::vector<ProbeResult>& lastProbeResults() const;
    typedef RealMeshRouter::OnProbeDone OnProbeDone;
    void setOnProbeDone(OnProbeDone callback) { probeDoneCallback = callback; }

    // Another node holds our name: messages from us would reach it. Until
    // the owner picks another name only an SOS can be sent.
    bool isNameTaken() const { return nameTakenInfo.taken; }
    struct NameTakenInfo {
        bool taken = false;
        String holderUuid;     // the other node's UUID
        uint32_t holderAgeMin = 0;   // when it was last heard
        String toldBy;         // who told us
    };
    const NameTakenInfo& nameTakenDetails() const { return nameTakenInfo; }
    typedef std::function<void(const NameTakenInfo& info)> OnNameTaken;
    void setOnNameTaken(OnNameTaken callback) { nameTakenCallback = callback; }
    // A node whose route broke can be reached again (ROUTE_ANNOUNCE "back")
    typedef std::function<void(const String& address, uint8_t hops)> OnRouteBack;
    void setOnRouteBack(OnRouteBack callback) { routeBackCallback = callback; }

    // Static routes: "everything I don't know goes through X". Kept across
    // restarts; used only when no route was learned.
    const RealMeshStaticRoutes& staticRouteList() const { return staticRoutes; }
    bool addStaticRoute(const String& pattern, const String& via);
    bool removeStaticRoute(const String& pattern);
    void clearStaticRoutes();
    // Per-type priorities (RealMeshPriorities.h), kept across restarts
    const RealMeshPriorities& priorities() const;
    void setPriorities(const RealMeshPriorities& p);
    // Backbone filtering (RealMeshBackboneFilter.h), kept across restarts;
    // it only acts while this node is a backbone node
    const RealMeshBackboneFilter& backboneFilter() const;
    void setBackboneFilter(const RealMeshBackboneFilter& f);
    // Quick messages for the button (RealMeshQuickMessages.h), kept across restarts
    const RealMeshQuickMessages& quickMessages() const { return quick; }
    void setQuickMessages(const RealMeshQuickMessages& q);
    // Sends a quick message: to = "" for the public channel, else a direct message
    uint32_t sendQuick(const String& text, const String& to);
    // Waypoints (RealMeshWaypoints.h): points on the map shared over the mesh,
    // kept in flash. w.to = "" for svet, "#channel" or an address; w.id = 0
    // picks a free id. Returns the message id, 0 with lastSendError on failure.
    const RealMeshWaypointStore& waypoints() const { return wps; }
    uint32_t sendWaypoint(RealMeshWaypoint& w);
    // Deletes one of this node's own waypoints for everyone it was sent to
    uint32_t deleteWaypoint(uint16_t id);
    typedef std::function<void(const RealMeshWaypoint& w, bool deleted)> OnWaypoint;
    void setOnWaypoint(OnWaypoint callback) { waypointCallback = callback; }
    // Neighbour info (RealMeshNeighbourInfo.h): asks a node which nodes it
    // hears directly; the answer comes through setOnNeighbourInfo
    uint32_t askNeighbours(const String& address);
    typedef std::function<void(const String& from, const RealMeshNeighbourInfo::Answer& answer)> OnNeighbourInfo;
    void setOnNeighbourInfo(OnNeighbourInfo callback) { neighbourInfoCallback = callback; }
    // Whether this node answers such questions (on by default, kept in NVS)
    bool neighbourInfoEnabled() const { return nbGuard.enabled; }
    void setNeighbourInfoEnabled(bool on);
    const RealMeshNeighbourInfo::Guard& neighbourInfoStats() const { return nbGuard; }

    // Packet log (0.16.0): the last packets heard, sent and dropped (RAM only)
    RealMeshPacketLog* packetLog() { return router ? &router->getPacketLog() : nullptr; }
    void setOnPacketLogged(RealMeshRouter::OnPacketLogged cb) {
        if (router) router->setOnPacketLogged(cb);
    }
    // This node's own answer, as it would send it
    RealMeshNeighbourInfo::Answer ownNeighbours() const;
    // Bulletin board this node hosts (RealMeshBbs.h); kept in flash.
    // Change it through these so it is saved and announced.
    const RealMeshBbs& board() const { return bbs; }
    void setBoardEnabled(bool on);
    void setBoardLanguage(RealMeshBbs::Language language);
    void setBoardMaxAgeDays(uint8_t days);
    bool removeBoardPost(uint16_t id);
    void clearBoard();
    static bool boardAnnounced();   // for the announce flag
    // "on", "off", "sr", "en", "days N", "del N", "clear" (CLI and admin); false: not understood
    bool boardCommand(const String& args);
    // Archive of the public channel (RealMeshArchive.h): messages in flash,
    // settings in NVS. Change it through these so it is saved and announced.
    RealMeshArchive& archive() { return arc; }
    void setArchiveEnabled(bool on);
    void setArchiveScope(RealMeshArchive::Scope scope);
    void setArchiveLanguage(RealMeshBbs::Language language);
    void clearArchive();
    static bool archiveAnnounced();   // for the announce flag
    // "on", "off", "sub", "all", "sr", "en", "clear" (CLI and admin); false: not understood
    bool archiveCommand(const String& args);
    // Real time (RealMeshClock.h): from the phone, the CLI or the mesh.
    // The time zone is kept in NVS ("rmtime"); the time itself is not, as
    // the node can't count while it is off.
    const RealMeshClock& clock() const { return clk; }
    bool setTime(uint32_t utc, RealMeshClock::Source source = RealMeshClock::PHONE);
    bool setTimeZone(int minutes);
    uint32_t timeAnswersSent() const { return router ? router->getTimeAnswers() : 0; }
    // Minutes added to the archive and board ages for the time the node was off
    uint32_t caughtUpMinutes() const { return caughtUpMin; }
    // Saves what must survive a restart (a backbone node's name registry,
    // held messages, the board and the archive clock)
    void prepareRestart();
    bool addAdmin(const String& address);
    bool removeAdmin(const String& address);
    uint16_t sendAdminCommand(const String& targetAddress, const String& command);
    typedef std::function<void(const String& from, uint16_t tag, const String& json)> OnAdminReply;
    void setOnAdminReply(OnAdminReply callback) { adminReplyCallback = callback; }
    typedef std::function<void(const String& peer, const String& event)> OnKeyEvent;
    void setOnKeyEvent(OnKeyEvent callback) { keyEventCallback = callback; }
    // Why the last send was refused (empty if it wasn't)
    String getLastSendError() const { return lastSendError; }
    
    // Event callbacks
    typedef std::function<void(const ReceivedMessage& message)> OnMessageReceived;
    // status: "relayed" (a neighbour passed it on), "delivered" or "failed"
    typedef std::function<void(uint32_t messageId, const String& to, const char* status)> OnDeliveryUpdate;
    typedef std::function<void(const String& event, const String& details)> OnNetworkEvent;
    typedef std::function<void(NodeState oldState, NodeState newState)> OnStateChanged;
    
    void setOnMessageReceived(OnMessageReceived callback) { messageReceivedCallback = callback; }
    void setOnDeliveryUpdate(OnDeliveryUpdate callback) { deliveryUpdateCallback = callback; }
    typedef RealMeshRouter::OnTraceResult OnTraceResult;
    void setOnTraceResult(OnTraceResult callback) { traceResultCallback = callback; }
    void setOnNetworkEvent(OnNetworkEvent callback) { networkEventCallback = callback; }
    void setOnStateChanged(OnStateChanged callback) { stateChangedCallback = callback; }
    
    // Network information
    size_t getKnownNodesCount();
    std::vector<KnownNode> getKnownNodes();
    // Map and sensors: what this node puts in its announces, and what it
    // heard from others (only nodes within RM_ANNOUNCE_MAX_HOPS)
    static NodeTelemetry ownTelemetry();
    bool getNodeTelemetry(const NodeAddress& node, NodeTelemetry& out, uint32_t& heardMs) const;
    std::vector<RealMeshRouter::HeardTelemetry> getHeardTelemetry() const;
    // Announce now (after the owner shares a position). False if one went
    // out in the last RM_ANNOUNCE_MIN_GAP_MS.
    bool announceNow();
    // Ask a backbone node nearby for public messages we missed
    bool requestHistory();
    NetworkStats getNetworkStats();

    // What the radio hears: background level and receive counters, for the
    // "air" admin command and the app's statistics
    struct AirStats {
        bool noiseKnown;
        float noiseFloor;        // dBm
        uint32_t received;       // packets decoded
        uint32_t receiveErrors;  // CRC and other receive errors
        uint32_t channelBusy;    // sends postponed because someone else was on air
        uint32_t transmitted;
        uint32_t transmitErrors;
    };
    AirStats getAirStats() const;
    size_t getTxQueueSize() const { return router ? router->getTxQueueSize() : 0; }
    
    // Configuration
    void setAutoAnnounce(bool enabled) { autoAnnounce = enabled; }
    void setVerboseLogging(bool enabled) { verboseLogging = enabled; }
    
    // Debug and maintenance
    void printNodeInfo();
    void printNetworkInfo();
    void runDiagnostics();
    void factoryReset();
    
private:
    // Core components
    RealMeshRadio* radio;
    RealMeshRouter* router;
    RealMeshReassembler reassembler;   // parts of long messages being received
    RealMeshKeys keys;
    RealMeshChannels channels;
    void loadChannels();
    void saveChannels();
    RealMeshAdminList admins;
    RealMeshBlockList blocked;
    RealMeshNoiseFloor noise;
    uint32_t lastNoiseSampleMs = 0;
    uint32_t hiddenMessages = 0;
    void loadBlocked();
    void saveBlocked();
    RealMeshStaticRoutes staticRoutes;
    void loadStaticRoutes();
    void loadNameRegistry();
    void saveNameRegistry();
    void saveStaticRoutes();
    void loadPriorities();
    void loadBackboneFilter();
    void loadQuickMessages();
    RealMeshQuickMessages quick;
    RealMeshWaypointStore wps;
    uint32_t waypointsSavedAtMs = 0;
    uint32_t waypointsExpiredAtMs = 0;
    OnWaypoint waypointCallback;
    RealMeshNeighbourInfo::Guard nbGuard;
    OnNeighbourInfo neighbourInfoCallback;
    void loadWaypoints();
    void saveWaypoints();
    bool handleWaypointText(const ReceivedMessage& message);    // true: a waypoint text, not chat
    bool handleNeighbourText(const ReceivedMessage& message);   // true: a neighbour info text, not chat
    // Sends a text that starts with ESC (waypoints, neighbour info) to svet,
    // a channel or one node, without the checks meant for typed text
    uint32_t sendSystemText(const String& to, const String& text);
    RealMeshBbs bbs;
    uint32_t boardSavedAtMs = 0;
    uint32_t heldSavedChanges = 0;
    uint32_t heldSavedAtMs = 0;
    bool filesReady = false;
    void loadBoard();
    void saveBoard();
    void loadHeld();
    void saveHeld();
    bool serveBoard(const ReceivedMessage& message);   // true: a board command, not chat
    RealMeshArchive arc;
    ArchiveStorage* arcStorage = nullptr;
    uint32_t archiveClockSavedAtMs = 0;
    void loadArchive();
    void saveArchiveSettings();
    void saveArchiveClock();
    bool serveArchive(const ReceivedMessage& message);   // true: an archive command, not chat
    RealMeshClock clk;
    bool timeCaughtUp = false;
    uint32_t caughtUpMin = 0;
    uint32_t arcSavedUnix = 0, arcLoadedAtMs = 0;
    uint32_t boardSavedUnix = 0, boardLoadedAtMs = 0;
    uint32_t timeTickAtMs = 0;
    void loadTime();
    void onTimeHeard(const NodeAddress& from, uint32_t utc, uint8_t stratum, uint8_t hops);
    void timeLearnt();
    OnProbeDone probeDoneCallback;
    NameTakenInfo nameTakenInfo;
    OnNameTaken nameTakenCallback;
    OnRouteBack routeBackCallback;
    RealMeshAdminRequests adminRequests;
    OnAdminReply adminReplyCallback;
    uint16_t nextAdminTag = 0;
    uint32_t rebootAtMs = 0;
    void loadAdmins();
    void saveAdmins();
    bool handleAdminText(const ReceivedMessage& message);
    String runAdminCommand(const String& from, const String& command);
    OnKeyEvent keyEventCallback;
    void loadKeys();
    void savePeerKeys();
    NodeAddress resolveAddress(const String& address);
    Preferences preferences;
    
    // Node identity
    NodeAddress ownAddress;
    NodeState currentState;
    String desiredNodeId;
    String desiredSubdomain;
    bool hasValidIdentity;
    
    
    // Network discovery
    uint32_t lastDiscoveryBroadcast;
    uint32_t discoveryStartTime;
    bool discoveryComplete;
    
    // Timing and maintenance
    uint32_t lastAnnounce;
    uint32_t lastMaintenanceRun;
    uint32_t nodeStartTime;
    
    // Node statistics
    NodeStats nodeStats;
    
    String lastSendError;
    
    // Configuration
    bool autoAnnounce;
    bool verboseLogging;
    
    // Callbacks
    OnMessageReceived messageReceivedCallback;
    OnNetworkEvent networkEventCallback;
    OnStateChanged stateChangedCallback;
    OnDeliveryUpdate deliveryUpdateCallback;
    OnTraceResult traceResultCallback;
    
    // Initialization helpers
    bool loadStoredIdentity();
    bool createNewIdentity();
    bool storeIdentity();
    NodeUUID generateUUID();
    bool validateStoredIdentity();
    
    // Name management
    String generateAlternateName();
    bool isNameInRejectedList(const String& nodeId);
    void addToRejectedList(const String& nodeId);
    
    // Network discovery
    void startNetworkDiscovery();
    void broadcastPresence();
    void handleDiscoveryTimeout();
    
    // State management
    void changeState(NodeState newState);
    void handleStateTransition(NodeState oldState, NodeState newState);
    
    // Radio and router callbacks
    void onRadioMessageReceived(const MessagePacket& packet, int16_t rssi, float snr);
    void onRadioTransmitComplete(bool success, const String& error);
    void onRouterMessageForUs(const MessagePacket& packet, int16_t rssi, float snr);
    void onRouteUpdate(const String& update);
    
    // Maintenance tasks
    void runPeriodicMaintenance();
    void updateNodeStatistics();
    
    // Utility functions
    String addressToString(const NodeAddress& address);
    NodeAddress parseAddress(const String& addressString);
    bool isValidNodeId(const String& nodeId);
    bool isValidSubdomain(const String& subdomain);
    void logEvent(const String& level, const String& message);
    
    // EEPROM/NVS storage keys
    static const char* STORAGE_NAMESPACE;
    static const char* KEY_NODE_ID;
    static const char* KEY_SUBDOMAIN;
    static const char* KEY_UUID;
    static const char* KEY_FIRST_BOOT;
    static const char* KEY_BOOT_COUNT;
    static const char* KEY_TOTAL_UPTIME;
};

#endif // REALMESH_NODE_H