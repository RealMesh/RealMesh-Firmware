#ifndef REALMESH_ROUTER_H
#define REALMESH_ROUTER_H

#include "RealMeshTypes.h"
#include "RealMeshKeys.h"
#include "RealMeshChannels.h"
#include "RealMeshPacket.h"
#include "RealMeshSeenCache.h"
#include "RealMeshTxQueue.h"
#include "RealMeshAirtime.h"
#include "RealMeshNameRegistry.h"
#include "RealMeshStaticRoutes.h"
#include "RealMeshPriorities.h"
#include "RealMeshBackboneFilter.h"
#include "RealMeshPacketLog.h"
#include <map>
#include <vector>
#include <functional>

// ============================================================================
// Routing Engine
// ============================================================================
//
// How packets move (see ROADMAP.md, phase 1):
//
// - Every packet carries the short ID of whoever transmitted it last
//   (pathHistory[0]). From that, each node learns "X is reachable through
//   neighbour Y in N hops" just by listening. No periodic heartbeats.
// - A direct message to a node with a known route goes out as ROUTE_DIRECT
//   with nextHop set: only that neighbour relays it, and it picks the next
//   hop the same way. Unknown destinations and broadcasts are flooded,
//   limited by maxHops.
// - Flood relays wait a short random time (longer when the sender was heard
//   strongly) and are dropped if a neighbour relays the same packet first.
// - Everything we send goes through one priority queue and an hourly airtime
//   budget that keeps the node inside the EU duty-cycle limit.
// - Direct messages are confirmed by ACK and retried; the application is told
//   whether each one was delivered.

enum DeliveryState : uint8_t {
    DELIVERY_DELIVERED = 1,
    DELIVERY_FAILED = 2,
    DELIVERY_RELAYED = 3     // a neighbour was heard passing it on (not final)
};

// One step of a traceroute: the node that heard the previous transmitter,
// and how well it heard it.
struct TraceHop {
    uint8_t id;        // short ID (first UUID byte)
    int16_t rssi;
    float snr;
};

// One neighbour's answer to "who hears me?"
struct ProbeResult {
    NodeAddress address;
    int16_t theirRssi;     // how well it heard our question
    float theirSnr;
    int16_t ourRssi;       // how well we heard its answer
    float ourSnr;
    bool backbone;
};

struct KnownNode {
    NodeAddress address;
    uint8_t hops;              // 1 = heard directly
    int16_t rssi;
    float snr;
    uint32_t lastHeardMs;      // millis() when last heard
    NodeStatus status;
};

class RealMeshRouter {
public:
    // Callback types
    typedef std::function<bool(const MessagePacket&)> OnSendPacket;
    typedef std::function<void(const MessagePacket&, int16_t rssi, float snr)> OnMessageForUs;
    typedef std::function<void(const String&)> OnRouteUpdate;
    typedef std::function<void(uint32_t messageId, const NodeAddress& destination, DeliveryState state)> OnDeliveryUpdate;
    typedef std::function<uint32_t(uint32_t upperBound)> RandomSource;  // returns 0..upperBound-1
    // success = false means no answer came in time; the paths are then empty
    typedef std::function<void(uint32_t traceId, const NodeAddress& target, bool success,
                               const std::vector<TraceHop>& forward, const std::vector<TraceHop>& back)> OnTraceResult;

    RealMeshRouter(const NodeAddress& ownAddress);

    bool begin();

    // Call often from the main loop: sends queued packets, handles ACK
    // timeouts and retries, cleans up old routes
    void loop();

    // Process a packet from the radio. Returns true if we queued a relay.
    bool processIncomingPacket(const MessagePacket& packet, int16_t rssi, float snr);

    // Queue a message. Returns its message ID, or 0 if it was refused
    // (too long, invalid address).
    // encrypted: only the destination can read it (see RealMeshKeys.h). If
    // we don't have its key yet the message waits while we ask for it.
    // priority: 0-255, higher first (MessagePriority); kept between
    // PRIORITY_PUBLIC and PRIORITY_USER_MAX (255 is SOS only). 0 means the
    // node's own choice for direct messages (setPriorities).
    uint32_t sendDirectMessage(const NodeAddress& destination, const String& message, bool encrypted = false,
                               uint8_t priority = 0);
    // Per-type priorities (RealMeshPriorities.h); values are clamped
    void setPriorities(const RealMeshPriorities& p) { priorities = p; priorities.clamp(); }
    const RealMeshPriorities& getPriorities() const { return priorities; }
    // What a backbone node carries for other subdomains (RealMeshBackboneFilter.h)
    void setBackboneFilter(const RealMeshBackboneFilter& f) { backboneFilter = f; }
    const RealMeshBackboneFilter& getBackboneFilter() const { return backboneFilter; }

    // Packet log (0.16.0): what this node heard, sent and dropped
    RealMeshPacketLog& getPacketLog() { return packetLog; }
    const RealMeshPacketLog& getPacketLog() const { return packetLog; }
    typedef std::function<void(const PacketLogEntry&)> OnPacketLogged;
    void setOnPacketLogged(OnPacketLogged cb) { packetLoggedCallback = cb; }
    uint32_t sendPublicMessage(const String& message);
    // Private channel (RealMeshChannels.h): goes to the whole network, only
    // nodes with the channel's key can read it. 0 if the channel is unknown.
    uint32_t sendChannelMessage(const String& channel, const String& message);
    void setChannels(RealMeshChannels* store) { channels = store; }
    // An emergency broadcast can be sent again `repeats` times, every
    // RM_SOS_REPEAT_INTERVAL_MS, as new copies of the same message: nodes
    // that missed it get another chance, receivers still show it once.
    uint32_t sendEmergencyMessage(const String& message, uint8_t repeats = 0);

    // Traceroute: asks `destination` to answer with the path the request
    // took. Every relay on the way there and back adds its short ID and the
    // RSSI/SNR it heard the previous hop with. Returns the trace ID, or 0.
    uint32_t sendTrace(const NodeAddress& destination);
    void setTraceCallback(OnTraceResult callback) { traceCallback = callback; }
    size_t getPendingTraceCount() const { return pendingTraces.size(); }

    // "Who hears me?" (DESIGN.md, HEALTH_CHECK): a question to the
    // neighbours, never relayed; each answers in a random slot with how well
    // it heard us. Answers can collide, so up to RM_PROBE_ROUNDS rounds: each
    // later one lists who was heard and only the others answer. The callback
    // gets the answers at the end. False if a probe is running or the last
    // one was too recent. probeWindowMs() is the longest it can take.
    typedef std::function<void(const std::vector<ProbeResult>&)> OnProbeDone;
    bool probeNeighbours();
    bool probeRunning() const { return probeActive; }
    uint32_t probeWindowMs() const;
    const std::vector<ProbeResult>& getProbeResults() const { return probeResults; }
    void setProbeCallback(OnProbeDone callback) { probeCallback = callback; }

    // Names (RealMeshNameRegistry.h): a node using our name, or (backbone)
    // a name another node holds, is told so. The node told gets this
    // callback with the holder's UUID and how long ago the holder was heard.
    typedef std::function<void(const NodeUUID& holder, uint32_t holderAgeMin, const NodeAddress& toldBy)> OnNameConflict;
    void setNameConflictCallback(OnNameConflict callback) { nameConflictCallback = callback; }
    // A relay told us that a node whose route broke can be reached again
    typedef std::function<void(const NodeAddress& destination, uint8_t hops)> OnRouteBack;
    void setRouteBackCallback(OnRouteBack callback) { routeBackCallback = callback; }
    size_t getLostReportCount() const { return lostReports.size(); }
    size_t getNameRegistrySize() const { return names.size(); }
    bool isNameTaken() const { return nameTaken; }
    // Backbone nodes keep the registry across restarts. Due a minute after
    // a name was added or freed, or an hour after holders were only heard
    // again (to spare the flash).
    String saveNameRegistry() const { return names.serialize(nowMs()); }
    size_t loadNameRegistry(const String& text) { return names.deserialize(text, nowMs()); }
    bool nameRegistryDue(uint32_t now) const {
        if (names.changed()) return now - lastNamesSave >= RM_NAME_SAVE_GAP_MS;
        return names.touched() && now - lastNamesSave >= RM_NAME_REFRESH_SAVE_MS;
    }
    void nameRegistrySaved(uint32_t now) { names.markSaved(); lastNamesSave = now; }

    // Static routes (RealMeshStaticRoutes.h), used when nothing was learned
    void setStaticRoutes(RealMeshStaticRoutes* routes) { staticRoutes = routes; }

    // Full address of a node we know by its short ID (empty if unknown)
    NodeAddress addressForShortId(uint8_t id) const;

    // "I'm here" announce: once after joining, then rarely (RM_ANNOUNCE_INTERVAL)
    bool sendAnnounce();
    uint32_t getLastAnnounce() const { return lastAnnounce; }
    // Battery, temperature and position put in our announces, and what we
    // heard in other nodes' announces (RealMeshTelemetry.h)
    typedef std::function<NodeTelemetry()> TelemetrySource;
    void setTelemetrySource(TelemetrySource source) { telemetrySource = source; }
    struct HeardTelemetry {
        NodeAddress address;
        NodeTelemetry telemetry;
        uint32_t heardMs;
    };
    // false when this node has not told us anything
    bool getTelemetry(const NodeAddress& node, NodeTelemetry& out, uint32_t& heardMs) const;
    const std::vector<HeardTelemetry>& getHeardTelemetry() const { return heardTelemetry; }

    // 0.13.0: the time in our announces (RealMeshClock.h). TimeSource gives
    // our time and its stratum, false when we don't know it (the announce
    // then asks for it). TimeHeard gets every time heard in an announce.
    // A backbone node (or one set from a phone) that knows the time answers
    // a nearby node that asks with its own announce, after a random wait,
    // unless another node's announce with the time is heard first.
    typedef std::function<bool(uint32_t& utc, uint8_t& stratum)> TimeSource;
    typedef std::function<void(const NodeAddress& from, uint32_t utc, uint8_t stratum, uint8_t hops)> TimeHeard;
    void setTimeHooks(TimeSource source, TimeHeard heard) { timeSource = source; timeHeard = heard; }
    uint32_t getTimeAnswers() const { return timeAnswers; }
    bool timeAnswerWaiting() const { return timeAnswerPending; }

    // Longest text that can be sent to this destination (longer than one
    // packet: long texts go out in parts)
    size_t maxMessageLength(const NodeAddress& destination, bool encrypted = false) const;
    // Longest text that fits in one packet
    size_t singlePacketLength(const NodeAddress& destination, bool encrypted = false) const;

    // Encryption keys (optional; without them messages can't be encrypted)
    enum KeyEvent { KEY_LEARNED, KEY_CHANGED, KEY_NO_ANSWER };
    typedef std::function<void(const NodeAddress& peer, KeyEvent event)> OnKeyEvent;
    void setKeys(RealMeshKeys* store) { keys = store; }
    void setKeyCallback(OnKeyEvent callback) { keyCallback = callback; }
    // Ask a node for its key now (also done automatically before the first
    // encrypted message)
    bool requestKey(const NodeAddress& peer);
    size_t getWaitingForKeyCount() const;
    size_t getWaitingForRouteCount() const;
    // Store and forward: messages a backbone node keeps for client nodes
    // that were out of reach
    size_t getHeldCount() const { return held.size(); }
    // The held messages as bytes, so a backbone node keeps them across a
    // restart; importHeld takes them back (ages included) and returns how
    // many it read. heldChanges() moves on every change, for saving.
    std::vector<uint8_t> exportHeld(uint32_t now) const;
    size_t importHeld(const std::vector<uint8_t>& blob, uint32_t now);
    uint32_t heldChanges() const { return heldChangeCount; }

    // Backbone nodes (fixed, powered) carry traffic for client nodes.
    // Ask a backbone neighbour for public messages we missed (done by
    // itself when one is heard again after a while). False: none near.
    bool requestHistory(bool byHand = false);
    size_t getHistoryCount() const { return history.size(); }
    bool isBackbone() const { return ownStatus == NODE_STATIONARY; }
    bool backboneNearby() const;              // heard a backbone neighbour recently
    std::vector<NodeAddress> getBackboneNeighbours() const;
    bool requestRoute(const NodeAddress& target);   // ask the network now

    // Routing table
    void addRoute(const NodeAddress& destination, const NodeAddress& nextHop, uint8_t hopCount,
                  int16_t rssi = 0, float snr = 0);
    void removeRoute(const NodeAddress& destination);
    void updateRouteQuality(const NodeAddress& destination, bool success);
    RoutingEntry* findRoute(const NodeAddress& destination);
    std::vector<KnownNode> getKnownNodes() const;

    // Subdomain hubs (stationary nodes announce themselves)
    bool isStationaryHub(const NodeAddress& node) const;
    void addStationaryHub(const NodeAddress& hub);

    // Network analysis
    size_t getRoutingTableSize() const { return routingTable.size(); }
    size_t getSubdomainCount() const { return subdomains.size(); }
    size_t getTxQueueSize() const { return txQueue.size(); }
    size_t getPendingDeliveryCount() const { return pendingDeliveries.size(); }
    NetworkStats getNetworkStats() const;

    // Configuration
    void setOwnStatus(NodeStatus status);
    NodeStatus getOwnStatus() const { return ownStatus; }
    void setCallbacks(OnSendPacket sendCallback, OnMessageForUs messageCallback, OnRouteUpdate routeCallback);
    void setDeliveryCallback(OnDeliveryUpdate callback) { deliveryCallback = callback; }
    void setDutyCyclePercent(uint8_t percent) { dutyCycle.setPercent(percent); }
    uint8_t dutyCyclePercent() const { return dutyCycle.getPercent(); }
    void setRandomSource(RandomSource source) { randomSource = source; }
    // Spreading factor the radio really uses, for airtime and timeouts
    void setSpreadingFactor(uint8_t sf) { spreadingFactor = sf; }
    uint8_t getSpreadingFactor() const { return spreadingFactor; }

    // Short on-air ID of a node (first UUID byte; 0 means "none")
    static uint8_t shortId(const NodeAddress& address) { return address.uuid.bytes[0]; }

    // Debugging
    void printRoutingTable();
    void printSubdomainInfo();
    void printNetworkStats();

private:
    RealMeshPacketLog packetLog;
    OnPacketLogged packetLoggedCallback;
    void logPacket(char dir, const MessagePacket& packet, int16_t rssi, float snr, uint8_t reason = 0);
    // prefer: take this path even if it's not shorter (a retry came this
    // way, so the way we knew probably broke)
    void addRouteVia(const NodeAddress& destination, uint8_t nextHopId, const NodeAddress& nextHop,
                     uint8_t hopCount, int16_t rssi, float snr, bool prefer = false);
    struct PendingDelivery {
        MessagePacket packet;
        uint8_t retries;           // retries already queued
        bool awaitingTransmit;     // queued, not on air yet
        bool sentViaRoute;         // last attempt used a learned route
        uint32_t ackDeadline;      // valid once transmitted
        bool relayReported;        // "relayed" already told to the app
        bool retryNow = false;     // a relay said the route broke: retry with no wait
        bool quickRetryUsed = false; // that extra try was made (once per message)
    };

    struct HeldMessage {
        MessagePacket packet;      // as we relayed it
        uint32_t heldAtMs;
        uint32_t lastTryMs;
        uint8_t attempts;
    };
    std::vector<HeldMessage> held;
    uint32_t heldChangeCount = 0;
    void holdForLater(const MessagePacket& forward, uint32_t now);
    void dropHeld(uint32_t messageId, const NodeAddress& destination);
    void releaseHeldFor(const NodeAddress& node, uint32_t now);
    void processHeld(uint32_t now);
    // Our messages reported as failed: an ACK may still come if a backbone
    // node delivers them later
    struct LateAck { uint32_t messageId; NodeAddress destination; uint32_t failedAtMs; };
    std::vector<LateAck> lateAcks;

    struct PendingRepeat {
        MessagePacket packet;
        uint32_t dueMs;
        uint8_t left;
    };
    void processRepeats(uint32_t now);

    struct PendingTrace {
        uint32_t id;
        NodeAddress target;
        uint32_t deadline;
    };
    std::vector<PendingTrace> pendingTraces;
    OnTraceResult traceCallback;
    void processTraces(uint32_t now);
    void handleTrace(const MessagePacket& packet, int16_t rssi, float snr);
    void handleTraceReply(const MessagePacket& packet, int16_t rssi, float snr);
    // Adds one hop record to a trace packet if it still fits
    static bool appendTraceHop(MessagePacket& packet, uint8_t id, int16_t rssi, float snr);
    static TraceHop readTraceHop(const uint8_t* record);

    struct Neighbour {
        NodeAddress address;
        uint32_t lastHeard;
    };

    // Core data
    NodeAddress ownAddress;
    NodeStatus ownStatus;
    std::map<String, RoutingEntry> routingTable;  // Key: full address
    std::map<String, SubdomainInfo> subdomains;   // Key: subdomain name
    std::map<uint8_t, Neighbour> neighbours;      // Key: short ID
    std::vector<PendingDelivery> pendingDeliveries;

    // A long message sent in parts: reported once, delivered when every
    // part is, failed as soon as one part fails
    struct PartGroup {
        uint32_t messageId;          // the ID the caller got (first part's)
        NodeAddress destination;
        std::vector<uint32_t> waiting;
        bool failed;
        bool relayReported;
    };
    std::vector<PartGroup> partGroups;
    uint16_t nextPartGroup = 0;
    std::vector<MessagePacket> buildPackets(const NodeAddress& destination, const String& message,
                                            uint8_t priority, bool encrypted);
    uint32_t sendPackets(std::vector<MessagePacket>& packets, bool trackDelivery);
    bool sealPacket(MessagePacket& packet) const;

    RealMeshKeys* keys = nullptr;
    RealMeshChannels* channels = nullptr;
    OnKeyEvent keyCallback;
    struct KeyWait {
        NodeAddress peer;
        std::vector<MessagePacket> packets;   // built, not sealed yet
        uint32_t deadline;
        uint8_t requests;
        bool forRoute;                        // waiting for a route, not a key
    };
    std::map<uint8_t, uint32_t> backboneHeard;   // short ID -> millis() last heard
    void noteBackbone(uint8_t id, uint32_t now);
    void sendRouteRequest(const NodeAddress& target);
    void sendRouteReply(const NodeAddress& requester, const NodeAddress& target, uint8_t hops);
    bool answerRouteRequest(const MessagePacket& packet);
    void learnFromRouteReply(const MessagePacket& packet, int16_t rssi, float snr);
    bool clientSkipsRelay(const MessagePacket& packet) const;
    std::vector<KeyWait> keyWaits;
    uint32_t lastKeyRequestMs = 0;
    NodeAddress lastKeyRequestPeer;
    void sendKeyPacket(const NodeAddress& peer, MessageType type, bool retry = false);
    void handleKeyPacket(const MessagePacket& packet);
    void handleEncryptedData(const MessagePacket& packet, int16_t rssi, float snr);
    void learnKey(const NodeAddress& peer, const uint8_t* key);
    void processKeyWaits(uint32_t now);
    void releaseKeyWait(const NodeAddress& peer, bool send);
    void reportDelivery(uint32_t messageId, const NodeAddress& destination, DeliveryState state);
    void noteOwnEcho(const MessagePacket& packet);
    void handleChannelData(const MessagePacket& packet, int16_t rssi, float snr);
    std::vector<PendingRepeat> pendingRepeats;
    uint8_t spreadingFactor = RM_SPREADING_FACTOR;
    NetworkStats stats;

    RealMeshSeenCache<RM_SEEN_CACHE_SIZE> seenPackets;       // on-air copies (relay dedupe)
    RealMeshSeenCache<RM_SEEN_CACHE_SIZE> deliveredMessages; // messages handed to the app
    RealMeshTxQueue txQueue;
    RealMeshDutyCycle dutyCycle;

    // Callbacks
    OnSendPacket sendCallback;
    OnMessageForUs messageCallback;
    OnRouteUpdate routeCallback;
    OnDeliveryUpdate deliveryCallback;
    RandomSource randomSource;

    TelemetrySource telemetrySource;
    TimeSource timeSource;
    TimeHeard timeHeard;
    bool timeAnswerPending = false;
    uint32_t timeAnswerAt = 0;
    uint32_t timeAnswers = 0;
    void considerTimeAnswer(const MessagePacket& packet);
    void processTimeAnswer(uint32_t now);
    std::vector<HeardTelemetry> heardTelemetry;
    void rememberTelemetry(const NodeAddress& node, const NodeTelemetry& telemetry);

    // Timing
    uint32_t lastAnnounce;
    uint32_t lastRoutingTableCleanup;

    // Incoming
    void learnFromPacket(const MessagePacket& packet, int16_t rssi, float snr);
    void handleDataMessage(const MessagePacket& packet, int16_t rssi, float snr);
    void handleAnnounce(const MessagePacket& packet);
    void handleAckMessage(const MessagePacket& packet);
    bool queueRelay(const MessagePacket& packet, int16_t rssi, float snr);
    uint32_t relaySlotMs(const MessagePacket& packet) const;   // one flood relay slot: airtime + guard
    uint32_t floodRoundTripMs() const;   // a flooded question out and its answer back

    // Probes
    bool probeActive = false;
    uint32_t probeId = 0;          // this round's question
    std::vector<uint32_t> probeRoundIds;
    uint8_t probeRound = 0;
    uint8_t probeSlots = RM_PROBE_MIN_SLOTS;
    size_t probeHeardBefore = 0;   // answers before this round
    uint32_t probeDeadline = 0;
    uint32_t lastProbeMs = 0;
    bool probedOnce = false;
    std::vector<ProbeResult> probeResults;
    std::map<uint8_t, uint32_t> probeAnswered;   // asker short ID -> millis()
    OnProbeDone probeCallback;
    void handleProbe(const MessagePacket& packet, int16_t rssi, float snr);
    void handleProbeReply(const MessagePacket& packet, int16_t rssi, float snr);
    void processProbe(uint32_t now);
    uint32_t probeSlotMs() const;
    uint32_t probeRoundMs(uint8_t slots) const;
    void sendProbeRound();
    size_t probeUnansweredNeighbours(uint32_t now) const;

    // Names
    RealMeshNameRegistry names{RM_NAME_REGISTRY_SIZE, RM_NAME_CONFLICT_TIMEOUT};
    std::map<String, uint32_t> nameNoticeSent;  // newcomer UUID -> millis()
    OnNameConflict nameConflictCallback;
    bool checkName(const MessagePacket& packet, uint32_t now);   // false: the sender uses a taken name
    void sendNameConflict(const MessagePacket& offending, const NodeUUID& holder, uint32_t holderAgeMs, uint32_t now);
    bool handleNameConflict(const MessagePacket& packet);   // true: it was meant for us
    bool nameTaken = false;
    uint32_t lastNamesSave = 0;
    static uint32_t nowMs() { return millis(); }

    // Static routes
    RealMeshStaticRoutes* staticRoutes = nullptr;
    // Short ID of the neighbour a static route names for this destination,
    // 0 if none fits, it was never heard, or the packet already passed it
    uint8_t staticNextHop(const NodeAddress& destination, const MessagePacket* passing = nullptr) const;

    // Outgoing
    uint32_t originate(MessagePacket& packet, bool trackDelivery);
    // allowStatic: a static route may be used (first tries only)
    bool prepareRouting(MessagePacket& packet, bool allowStatic = true);
    void enqueue(const MessagePacket& packet, uint32_t notBefore, bool isRelay, bool cancelOnDuplicate,
                 uint8_t hopResends = 0);
    // Hop by hop (RM_HOP_RESENDS): what we sent along a route and are
    // listening for the next node to pass on
    struct HopWatch {
        MessagePacket packet;
        uint32_t key;
        uint32_t deadline;
        uint8_t resends;           // resends already made
        bool isRelay;
        bool last;                 // no resend left: silence means the hop is gone
    };
    void hopFailed(const HopWatch& watch, uint32_t now);
    void sendRouteLost(const MessagePacket& stuck, uint8_t deadHop, uint32_t now);
    // A route-lost notice heard (any copy): drop our route to its node if it
    // went through whoever sent us this copy. True if it named a destination.
    bool noteRouteLost(const MessagePacket& packet);
    void handleRouteLost(const MessagePacket& packet);
    std::map<String, uint32_t> routeLostSentAt;   // destination -> when we last told someone
    // Whom we told that the way to which destination broke (RM_ROUTE_BACK_WINDOW_MS)
    struct LostReport {
        NodeAddress destination;
        NodeAddress source;
        uint8_t deadHop;
        uint32_t at;
        bool asked;                // route request for the destination sent
    };
    std::vector<LostReport> lostReports;
    void rememberLostReport(const NodeAddress& destination, const NodeAddress& source, uint8_t deadHop, uint32_t now);
    void forgetLostReportsBetween(const MessagePacket& packet);
    void processLostReports(uint32_t now);
    void sendRouteBack(const LostReport& report, uint8_t hops);
    void learnFromRouteBack(const MessagePacket& packet, int16_t rssi, float snr, bool forUs);
    OnRouteBack routeBackCallback;
    RealMeshPriorities priorities;
    RealMeshBackboneFilter backboneFilter;
    // PASS unless we are a backbone node and the filter keeps this packet here
    RealMeshBackboneFilter::Verdict filterVerdict(const MessagePacket& packet) const;
    std::map<uint8_t, uint32_t> heardFrom;        // neighbour short ID -> last copy heard from it
    std::vector<HopWatch> hopWatches;
    // Public history (RM_HISTORY_SIZE)
    struct HistoryItem {
        MessagePacket packet;
        uint32_t heardAt;
    };
    std::vector<HistoryItem> history;            // backbone: oldest first
    std::vector<uint32_t> recentPublicIds;       // newest last
    std::map<uint8_t, uint32_t> historyAnswered; // backbone: asker short ID -> millis()
    bool heardAnyBackbone = false;
    uint32_t lastBackboneMs = 0;
    uint32_t historyAskAt = 0;                   // 0 = no question planned
    uint32_t lastHistoryAskMs = 0;
    bool askedHistory = false;
    uint32_t startedAt = 0;
    uint32_t bootAskDelay = RM_HISTORY_BOOT_ASK_MS;
    void replayHistory(const NodeAddress& to, const uint8_t* knownIds, size_t knownCount, size_t wanted,
                       uint32_t notBefore);
    void cancelHistoryReplays(uint8_t asker);
    void rememberPublic(const MessagePacket& packet, uint32_t now);
    void handleHistoryRequest(const MessagePacket& packet);
    void handleHistoryItem(const MessagePacket& packet, int16_t rssi, float snr);
    void watchHop(const TxEntry& entry, uint32_t now);
    void noteHopProgress(const MessagePacket& packet);
    void processHopWatches(uint32_t now);
    void sendAck(const MessagePacket& dataPacket);
    void pumpTxQueue(uint32_t now);
    void onTransmitted(const TxEntry& entry, uint32_t now);
    void processDeliveries(uint32_t now);
    void removeQueuedCopies(uint32_t messageId);
    uint32_t ackTimeoutFor(const MessagePacket& packet);

    // Table maintenance
    void cleanupRoutingTable(uint32_t now);
    bool isRouteExpired(const RoutingEntry& entry) const;

    // Utility functions
    static uint32_t packetKey(const MessagePacket& packet);
    uint32_t randomBelow(uint32_t upperBound);
    String addressToKey(const NodeAddress& address) const;
    bool isValidPacket(const MessagePacket& packet) const;
    bool isPacketForUs(const MessagePacket& packet) const;
    bool isBroadcast(const MessagePacket& packet) const;
    bool isOwnPacket(const MessagePacket& packet) const;
    void addToPathHistory(MessagePacket& packet) const;
    bool isInPathHistory(const MessagePacket& packet, const NodeAddress& address) const;
};

#endif // REALMESH_ROUTER_H
