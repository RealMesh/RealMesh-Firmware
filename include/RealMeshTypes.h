#ifndef REALMESH_TYPES_H
#define REALMESH_TYPES_H

#include <Arduino.h>
#include <vector>
#include <map>
#include "RealMeshConfig.h"
#include "RealMeshTelemetry.h"

// ============================================================================
// Core Data Types
// ============================================================================

// Message Types
enum MessageType : uint8_t {
    MSG_DATA = 0x01,
    MSG_CONTROL = 0x02,
    MSG_HEARTBEAT = 0x03,
    MSG_ACK = 0x04,
    MSG_NACK = 0x05,
    MSG_ROUTE_REQUEST = 0x06,  // "who knows the way to X?", sent to X; backbone nodes may answer for it
    MSG_ROUTE_REPLY = 0x07,    // the answer: X's address and how many hops it is from the one answering
    MSG_NAME_CONFLICT = 0x08,
    MSG_TRACE = 0x09,          // traceroute request: each relay adds itself and its link quality
    MSG_TRACE_REPLY = 0x0A,    // traceroute answer: the path there, then the path back
    MSG_KEY_REQUEST = 0x0B,    // "here is my public key, send me yours" (RealMeshKeys.h)
    MSG_KEY_REPLY = 0x0C,      // the answer: the other node's public key
    MSG_HISTORY_REQUEST = 0x0D, // "what did svet say while I was away?", to a backbone neighbour
    MSG_PROBE = 0x0E,          // "who hears me?": neighbours only, never relayed
    MSG_PROBE_REPLY = 0x0F,    // "I do, this well": to the asker, one hop
    MSG_ROUTE_ANNOUNCE = 0x10  // ROUTE_ANNOUNCE (DESIGN.md): a route changed; kind 1 = "my way to X broke here",
                               // sent back to the sender of the packet that couldn't go on; kind 2 = "X can be
                               // reached through me again", to the same sender once the way is back
};

// MSG_ROUTE_ANNOUNCE payload: kind, then for LOST the silent next hop's
// short ID and for BACK the hops from the announcing node to X, then X's
// UUID (zeros if not known), then its address "name@subdomain"
enum RouteAnnounceKind : uint8_t {
    ROUTE_ANNOUNCE_LOST = 1,
    ROUTE_ANNOUNCE_BACK = 2
};

// Message priority (DESIGN.md "Конфигурабилни приоритети"): a number
// 0-255, higher goes first. Protocol 4 carries the number itself; 255 is
// reserved for SOS. Any value in between is allowed (an "important" direct
// message, a local telemetry type); backbone nodes cap what they carry out
// of the sender's own subdomain (RM_PRIORITY_GLOBAL_CAP).
enum MessagePriority : uint8_t {
    PRIORITY_CONTROL = 32,
    PRIORITY_PUBLIC = 64,
    PRIORITY_DIRECT = 128,
    PRIORITY_IMPORTANT = 200,
    PRIORITY_USER_MAX = 254,
    PRIORITY_EMERGENCY = 255
};

// Routing Flags
enum RoutingFlags : uint8_t {
    ROUTE_DIRECT = 0x01,
    ROUTE_RETRY = 0x02,           // a retry: client nodes relay it even when a backbone node is near
    ROUTE_FLOOD = 0x04,
    ROUTE_INTERMEDIARY_ASSIST = 0x08,
    ROUTE_ENCRYPTED = 0x10,
    ROUTE_SEGMENT = 0x20,         // payload starts with a segment header (RealMeshSegments.h)
    ROUTE_CHANNEL = 0x40,         // broadcast sealed with a private channel's key (RealMeshChannels.h)
    ROUTE_HISTORY = 0x80          // an old public message replayed by a backbone node to one node
                                  // (nextHop); its path history carries the age in minutes
};

// Node Status
enum NodeStatus : uint8_t {
    NODE_OFFLINE = 0x00,
    NODE_MOBILE = 0x01,
    NODE_STATIONARY = 0x02,
    NODE_CONFLICT = 0x03
};

// UUID Structure (8 bytes)
struct NodeUUID {
    uint8_t bytes[RM_UUID_LENGTH];
    
    bool operator==(const NodeUUID& other) const {
        return memcmp(bytes, other.bytes, RM_UUID_LENGTH) == 0;
    }
    
    String toString() const {
        String result = "";
        for (int i = 0; i < RM_UUID_LENGTH; i++) {
            if (bytes[i] < 16) result += "0";
            result += String(bytes[i], HEX);
        }
        return result;
    }
};

// Node Address Structure
struct NodeAddress {
    String nodeId;           // e.g., "nicole1"
    String subdomain;        // e.g., "beograd"
    NodeUUID uuid;           // Hidden persistent identifier
    
    String getFullAddress() const {
        return nodeId + "@" + subdomain;
    }
    
    String getInternalAddress() const {
        return nodeId + "@" + subdomain + "_" + uuid.toString().substring(0, 4);
    }
    
    bool isValid() const {
        return !nodeId.isEmpty() && !subdomain.isEmpty();
    }
};

// Message Header (in memory; the wire format is in RealMeshPacket.cpp)
struct __attribute__((packed)) MessageHeader {
    uint32_t messageId;          // Unique message identifier
    uint32_t timestamp;          // Unix timestamp
    uint16_t sequenceNumber;     // Message sequence
    uint8_t protocolVersion;     // Protocol version
    uint8_t messageType;         // MessageType enum
    uint8_t priority;            // 0-255, higher first (MessagePriority)
    uint8_t routingFlags;        // RoutingFlags enum
    uint8_t hopCount;            // Current hop count
    uint8_t maxHops;             // Maximum allowed hops
    uint8_t payloadLength;       // Payload size in bytes
    uint8_t nextHop;             // Short ID of the only node that may relay a ROUTE_DIRECT packet (0 = none)
    uint8_t pathHistory[RM_PATH_HISTORY_SIZE]; // Short IDs of the last 3 transmitters, newest first
    uint16_t checksum;           // Header checksum
};

// Complete Message Packet
struct MessagePacket {
    MessageHeader header;
    NodeAddress source;
    NodeAddress destination;
    uint8_t payload[RM_MAX_PAYLOAD_SIZE];
    // Not sent: the private channel (index + 1) this node sends to, or
    // read it with; 0 for none
    uint8_t channelSlot = 0;
    
    size_t getTotalSize() const {
        return sizeof(MessageHeader) + header.payloadLength;
    }
};

// Routing Table Entry: one per node we have heard from (directly or via relays)
struct RoutingEntry {
    NodeAddress destination;
    NodeAddress nextHop;         // neighbour to hand packets for destination to (may be empty until it announces itself)
    uint8_t nextHopId;           // that neighbour's short ID, all that ROUTE_DIRECT needs
    uint32_t lastHeard;          // last time we heard anything from destination
    uint32_t lastUsed;           // last time we sent through this route
    uint16_t hopCount;           // 1 = direct neighbour
    int16_t rssi;                // RSSI of the last packet heard from destination
    float snr;                   // SNR of the last packet heard from destination
    uint8_t reliability;         // 0-100, raised by ACKs, lowered by timeouts
    uint8_t status;              // NodeStatus from the node's last announce
    bool isValid;
};

// Subdomain Info
struct SubdomainInfo {
    String subdomainName;
    std::vector<NodeAddress> knownNodes;
    std::vector<NodeAddress> stationaryHubs;
    uint32_t lastUpdated;
    bool isLocal;                // True if this is our subdomain
};

// Message Queue Entry
struct QueueEntry {
    MessagePacket packet;
    uint32_t queuedTime;
    uint8_t retryCount;
    uint32_t nextRetryTime;
    MessagePriority priority;
};

// Node Statistics
struct NodeStats {
    uint32_t uptimeSeconds;
    uint32_t messagesReceived;
    uint32_t messagesSent;
    uint32_t lastHeartbeat;
};

// Network Statistics
struct NetworkStats {
    uint32_t messagesSent;
    uint32_t messagesReceived;
    uint32_t messagesForwarded;
    uint32_t messagesDropped;    // duplicates, expired and overflowing queue entries
    uint32_t relaysCancelled;    // relays skipped because a neighbour relayed first
    uint32_t relaysLeftToBackbone; // client: first attempts left to a nearby backbone node
    uint32_t unsentTries;        // own messages that left the queue without going on air
    uint32_t hopResends;         // packets sent again because the next hop stayed silent
    uint32_t historyRequests;    // we asked a backbone node for missed public messages
    uint32_t historyReplayed;    // backbone: old public messages sent to nodes that missed them
    uint32_t historyReceived;    // missed public messages we got that way
    uint32_t routeRequests;      // routes we asked for
    uint32_t routeAnswers;       // route requests we answered (for ourselves or for others)
    uint32_t staticRouted;       // first tries sent along a static route
    uint32_t nameConflicts;      // nodes told that the name they use is taken
    uint32_t routesLostSent;     // "the way to X broke here" sent back to a sender
    uint32_t routesLostHeard;    // such notices that made us drop a route (or retry at once)
    uint32_t routesBackSent;     // "X can be reached through me again" sent to a sender we told it broke
    uint32_t routesBackHeard;    // such notices that reached us
    uint32_t filteredSenders;    // backbone: packets of blocked senders not carried on
    uint32_t filteredTypes;      // backbone: other subdomains' traffic of a filtered type not carried on
    uint32_t prioritiesCapped;   // backbone: other subdomains' messages lowered to the global cap
    uint32_t messagesDelivered;  // our direct messages confirmed by ACK
    uint32_t messagesFailed;     // our direct messages that got no ACK after all retries
    uint32_t heldMessages;       // backbone: messages kept for nodes out of reach
    uint32_t heldReleased;       // backbone: held messages sent again when their node came back
    uint32_t routingTableSize;
    uint32_t lastHeartbeat;      // last announce we sent (millis)
    uint32_t airtimeUsedMs;      // our transmit time in the last hour
    float avgRSSI;
    uint8_t networkLoad;         // 0-100: share of our hourly airtime budget used
};

// Announce ("I'm here") data. Sent once after joining and then rarely.
struct HeartbeatData {
    NodeAddress sender;
    NodeStatus status;
    NodeTelemetry telemetry;   // optional (RealMeshTelemetry.h)
};

#endif // REALMESH_TYPES_H