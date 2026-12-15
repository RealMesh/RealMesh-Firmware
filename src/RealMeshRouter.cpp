#include "RealMeshRouter.h"
#include "RealMeshConfig.h"
#include "RealMeshSegments.h"
#include <vector>
#include <map>
#include <algorithm>

// ============================================================================
// Routing Engine Implementation (see the overview in RealMeshRouter.h)
// ============================================================================

// Wait before each retry of an unacknowledged direct message (DESIGN.md)
static const uint32_t RETRY_DELAYS_MS[] = { 5000, 15000, 45000 };
static const size_t RETRY_DELAY_COUNT = sizeof(RETRY_DELAYS_MS) / sizeof(RETRY_DELAYS_MS[0]);

RealMeshRouter::RealMeshRouter(const NodeAddress& ownAddress) :
    ownAddress(ownAddress),
    ownStatus(NODE_MOBILE),
    seenPackets(RM_SEEN_CACHE_MAX_AGE),
    deliveredMessages(RM_SEEN_CACHE_MAX_AGE),
    dutyCycle(RM_DUTY_CYCLE_PERCENT, RM_DUTY_CYCLE_WINDOW_MS),
    sendCallback(nullptr),
    messageCallback(nullptr),
    routeCallback(nullptr),
    deliveryCallback(nullptr),
    randomSource(nullptr),
    lastAnnounce(0),
    lastRoutingTableCleanup(0) {

    stats = {};
}

bool RealMeshRouter::begin() {
    Serial.printf("[ROUTER] Starting routing engine for %s\n", ownAddress.getFullAddress().c_str());

    SubdomainInfo& ourSubdomain = subdomains[ownAddress.subdomain];
    ourSubdomain.subdomainName = ownAddress.subdomain;
    ourSubdomain.lastUpdated = millis();
    ourSubdomain.isLocal = true;

    if (ownStatus == NODE_STATIONARY) {
        addStationaryHub(ownAddress);
    }

    lastRoutingTableCleanup = millis();
    startedAt = millis();
    bootAskDelay = RM_HISTORY_BOOT_ASK_MS + randomBelow(RM_HISTORY_BOOT_JITTER_MS);
    return true;
}

void RealMeshRouter::loop() {
    uint32_t now = millis();

    processDeliveries(now);
    processHopWatches(now);
    if (historyAskAt != 0 && (int32_t)(now - historyAskAt) >= 0) {
        historyAskAt = 0;
        requestHistory();
    } else if (!askedHistory && !isBackbone() && historyAskAt == 0 && now - startedAt >= bootAskDelay) {
        // Just started and no backbone node heard yet: ask whichever is near
        requestHistory();
    }
    processRepeats(now);
    processTraces(now);
    processProbe(now);
    processKeyWaits(now);
    processHeld(now);
    processLostReports(now);
    processTimeAnswer(now);
    txQueue.dropExpired(now, RM_MESSAGE_MAX_AGE);
    pumpTxQueue(now);

    if (now - lastRoutingTableCleanup > 60000) {
        cleanupRoutingTable(now);
        lastRoutingTableCleanup = now;
    }
}

// ----------------------------------------------------------------------------
// Incoming
// ----------------------------------------------------------------------------

void RealMeshRouter::logPacket(char dir, const MessagePacket& packet, int16_t rssi, float snr, uint8_t reason) {
    PacketLogEntry e;
    e.dir = dir;
    e.type = packet.header.messageType;
    e.reason = reason;
    e.messageId = packet.header.messageId;
    e.part = packet.header.sequenceNumber;
    e.hops = packet.header.hopCount;
    e.maxHops = packet.header.maxHops;
    e.length = packet.header.payloadLength;
    e.priority = packet.header.priority;
    e.flags = packet.header.routingFlags;
    e.rssi = rssi;
    e.snr = snr;
    if (packet.source.nodeId.length()) e.from = packet.source.getFullAddress();
    if (packet.destination.nodeId.length()) e.to = packet.destination.getFullAddress();
    uint32_t seq = packetLog.add(e, millis());
    if (seq && packetLoggedCallback) {
        e.seq = seq;
        e.ms = millis();
        packetLoggedCallback(e);
    }
}

bool RealMeshRouter::processIncomingPacket(const MessagePacket& packet, int16_t rssi, float snr) {
    if (!isValidPacket(packet)) {
        Serial.println("[ROUTER] Invalid packet received");
        logPacket('D', packet, rssi, snr, RealMeshPacketLog::INVALID);
        return false;
    }

    // An old public message a backbone node replays for us (or for a neighbour)
    if (packet.header.routingFlags & ROUTE_HISTORY) {
        logPacket('R', packet, rssi, snr);
        handleHistoryItem(packet, rssi, snr);
        return false;
    }

    // Did the next hop pass on what we sent it?
    noteHopProgress(packet);
    // Anything from a neighbour (even a copy we ignore) shows it is still there
    uint8_t onAir = packet.header.hopCount == 0 ? shortId(packet.source) : packet.header.pathHistory[0];
    if (onAir != 0) {
        if (heardFrom.size() >= 64 && !heardFrom.count(onAir)) heardFrom.clear();
        heardFrom[onAir] = millis();
    }
    if (!lostReports.empty()) forgetLostReportsBetween(packet);

    // Our own packet, relayed back to us by a neighbour
    if (isOwnPacket(packet)) {
        logPacket('D', packet, rssi, snr, RealMeshPacketLog::OWN_ECHO);
        noteOwnEcho(packet);
        return false;
    }

    // Each on-air copy is handled once, however many neighbours relay it.
    // Hearing a copy also means a neighbour already relayed it, so our own
    // pending flood relay of it is no longer needed.
    uint32_t key = packetKey(packet);
    if (seenPackets.checkAndRemember(packet.source.uuid.bytes, RM_UUID_LENGTH, key, millis())) {
        stats.messagesDropped++;
        logPacket('D', packet, rssi, snr, RealMeshPacketLog::DUPLICATE);
        // One copy from a backbone node is enough: that is what backbones
        // are for. Otherwise wait for a second neighbour's copy, since one
        // relay alone often leaves a gap behind us.
        uint8_t relayer = packet.header.hopCount == 0 ? shortId(packet.source) : packet.header.pathHistory[0];
        auto bb = backboneHeard.find(relayer);
        bool fromBackbone = bb != backboneHeard.end() && millis() - bb->second < RM_BACKBONE_NEAR_MS;
        if (txQueue.cancelRelay(key, fromBackbone ? 1 : RM_RELAY_CANCEL_COPIES)) {
            stats.relaysCancelled++;
        }
        // The previous hop sent our message again: it didn't hear our ACK.
        // (Only for a message we did take: one we couldn't read stays unanswered.)
        if (packet.header.messageType == MSG_DATA && (packet.header.routingFlags & ROUTE_DIRECT) &&
            packet.header.nextHop == shortId(ownAddress) && !isBroadcast(packet) && isPacketForUs(packet) &&
            deliveredMessages.contains(packet.source.uuid.bytes, RM_UUID_LENGTH, packet.header.messageId, millis())) {
            sendAck(packet);
        }
        return false;
    }

    stats.messagesReceived++;
    logPacket('R', packet, rssi, snr);
    stats.avgRSSI = (stats.messagesReceived == 1) ? rssi : (stats.avgRSSI * 0.9f) + (rssi * 0.1f);

    // A node using a name someone else holds: tell it, and don't let it
    // take over the holder's route
    if (checkName(packet, millis())) learnFromPacket(packet, rssi, snr);
    if (!held.empty()) {
        // An ACK on its way back: the message got through, forget our copy
        if ((packet.header.messageType == MSG_ACK) && packet.header.payloadLength >= sizeof(uint32_t)) {
            uint32_t ackedId;
            memcpy(&ackedId, packet.payload, sizeof(uint32_t));
            dropHeld(ackedId, packet.source);
        }
        // The node is back: send what it missed
        releaseHeldFor(packet.source, millis());
    }
    if (packet.header.messageType == MSG_ROUTE_REPLY) {
        // Every node on the way back learns the route too
        learnFromRouteReply(packet, rssi, snr);
    }
    if (packet.header.messageType == MSG_ROUTE_ANNOUNCE && !isPacketForUs(packet)) {
        // On the way back to the sender: nodes whose route went the same
        // broken way drop it too; a "back" notice teaches them the new way
        if (packet.header.payloadLength >= 1 && packet.payload[0] == ROUTE_ANNOUNCE_BACK) {
            learnFromRouteBack(packet, rssi, snr, false);
        } else {
            noteRouteLost(packet);
        }
    }

    if (isPacketForUs(packet)) {
        switch (packet.header.messageType) {
            case MSG_DATA:
                if ((packet.header.routingFlags & ROUTE_ENCRYPTED) && !isBroadcast(packet)) {
                    handleEncryptedData(packet, rssi, snr);
                    return false;
                }
                if (isBroadcast(packet)) rememberPublic(packet, millis());
                if ((packet.header.routingFlags & ROUTE_CHANNEL) && isBroadcast(packet)) {
                    // Read it if it is one of our channels; relay it either way
                    handleChannelData(packet, rssi, snr);
                    return queueRelay(packet, rssi, snr);
                }
                handleDataMessage(packet, rssi, snr);
                // Broadcasts are for everyone: deliver, then pass them on
                return isBroadcast(packet) ? queueRelay(packet, rssi, snr) : false;
            case MSG_HEARTBEAT:
                handleAnnounce(packet);
                return queueRelay(packet, rssi, snr);
            case MSG_ACK:
                handleAckMessage(packet);
                return false;
            case MSG_NACK:
                // Reserved (PROTOCOL.md): no firmware sends it, and it must not count as delivered
                return false;
            case MSG_TRACE:
                handleTrace(packet, rssi, snr);
                return false;
            case MSG_TRACE_REPLY:
                handleTraceReply(packet, rssi, snr);
                return false;
            case MSG_KEY_REQUEST:
            case MSG_KEY_REPLY:
                handleKeyPacket(packet);
                return false;
            case MSG_ROUTE_REQUEST:
                // Asked for us: we are the way. Retry copies get one answer.
                if (!deliveredMessages.checkAndRemember(packet.source.uuid.bytes, RM_UUID_LENGTH,
                                                        packet.header.messageId, millis())) {
                    sendRouteReply(packet.source, ownAddress, 0);
                }
                return false;
            case MSG_ROUTE_REPLY:
                return false;   // learned above
            case MSG_HISTORY_REQUEST:
                handleHistoryRequest(packet);
                return false;
            case MSG_PROBE:
                handleProbe(packet, rssi, snr);
                return false;
            case MSG_PROBE_REPLY:
                handleProbeReply(packet, rssi, snr);
                return false;
            case MSG_ROUTE_ANNOUNCE:
                if (packet.header.payloadLength >= 1 && packet.payload[0] == ROUTE_ANNOUNCE_BACK) {
                    learnFromRouteBack(packet, rssi, snr, true);
                } else {
                    handleRouteLost(packet);
                }
                return false;
            case MSG_NAME_CONFLICT:
                // Meant for the node with the payload's UUID; if that is
                // another node using our name, pass it on
                if (handleNameConflict(packet)) return false;
                return queueRelay(packet, rssi, snr);
            default:
                // A type this firmware doesn't know (a later version's): not for us to
                // act on, but a broadcast still travels on so newer nodes behind us get it
                // (PROTOCOL.md, Freeze). Hop limits and duplicate checks apply as usual.
                Serial.printf("[ROUTER] Unknown message type %d from %s\n",
                              packet.header.messageType, packet.source.getFullAddress().c_str());
                return isBroadcast(packet) ? queueRelay(packet, rssi, snr) : false;
        }
    }

    // A backbone node that knows the way answers for the destination, so
    // the request needn't travel farther
    if (packet.header.messageType == MSG_ROUTE_REQUEST && answerRouteRequest(packet)) {
        return false;
    }

    return queueRelay(packet, rssi, snr);
}

void RealMeshRouter::learnFromPacket(const MessagePacket& packet, int16_t rssi, float snr) {
    uint32_t now = millis();
    uint8_t lastHop = packet.header.pathHistory[0];

    if (packet.header.hopCount == 0) {
        // Heard the source itself: it's a neighbour
        uint8_t id = shortId(packet.source);
        if (id != 0) {
            neighbours[id] = { packet.source, now };
            if (packet.header.messageType == MSG_HEARTBEAT && packet.header.payloadLength >= 1) {
                if (packet.payload[0] == NODE_STATIONARY) noteBackbone(id, now);
                else backboneHeard.erase(id);   // it became a client
            }
            if (backboneHeard.count(id)) noteBackbone(id, now);
            // Routes learned through this neighbour before we knew its name
            for (auto& kv : routingTable) {
                if (kv.second.nextHopId == id && !kv.second.nextHop.isValid()) kv.second.nextHop = packet.source;
            }
        }
        addRoute(packet.source, packet.source, 1, rssi, snr);
        return;
    }

    // Heard a relay: the source is reachable through whoever transmitted last.
    // Its short ID is enough to send back the same way, even if we have not
    // heard that neighbour's own address yet.
    if (lastHop == 0) return;
    if (backboneHeard.count(lastHop)) noteBackbone(lastHop, now);
    NodeAddress relay;
    auto it = neighbours.find(lastHop);
    if (it != neighbours.end()) {
        it->second.lastHeard = now;
        relay = it->second.address;
        // We heard the relay itself, so its own route is fresh too
        RoutingEntry* relayRoute = findRoute(relay);
        if (relayRoute && relayRoute->hopCount == 1) {
            relayRoute->lastHeard = now;
            relayRoute->rssi = rssi;
            relayRoute->snr = snr;
        }
    }

    // A retry that reached us this way: the sender's earlier tries (and
    // probably our answers) went another way that no longer works
    bool prefer = (packet.header.routingFlags & ROUTE_RETRY) && !isBroadcast(packet);
    addRouteVia(packet.source, lastHop, relay, packet.header.hopCount + 1, rssi, snr, prefer);
}

void RealMeshRouter::handleDataMessage(const MessagePacket& packet, int16_t rssi, float snr) {
    // Personal messages are acknowledged every time a copy reaches us: if
    // our earlier ACK got lost, the sender's retry needs a new one.
    // Broadcasts are never ACKed (every node answering would jam the channel).
    if (!isBroadcast(packet)) {
        sendAck(packet);
    }

    // ...but the application sees each message only once
    if (deliveredMessages.checkAndRemember(packet.source.uuid.bytes, RM_UUID_LENGTH,
                                           packet.header.messageId, millis())) {
        return;
    }

    Serial.printf("[ROUTER] Message from %s (%d hops): %.*s\n",
                  packet.source.getFullAddress().c_str(),
                  packet.header.hopCount + 1,
                  packet.header.payloadLength,
                  (const char*)packet.payload);

    if (messageCallback) {
        messageCallback(packet, rssi, snr);
    }
}

// ----------------------------------------------------------------------------
// Keys for encrypted direct messages
// ----------------------------------------------------------------------------

void RealMeshRouter::sendKeyPacket(const NodeAddress& peer, MessageType type, bool retry) {
    if (!keys || !keys->ready()) return;
    MessagePacket packet = RealMeshPacket::createDataPacket(ownAddress, peer, "", PRIORITY_DIRECT);
    packet.header.messageType = type;
    if (retry) packet.header.routingFlags |= ROUTE_RETRY;
    memcpy(packet.payload, keys->ownPublic(), RealMeshCrypto::KEY_SIZE);
    packet.header.payloadLength = RealMeshCrypto::KEY_SIZE;
    originate(packet, false);
    if (type == MSG_KEY_REQUEST) {
        lastKeyRequestMs = millis();
        lastKeyRequestPeer = peer;
    }
}

bool RealMeshRouter::requestKey(const NodeAddress& peer) {
    if (!keys || !keys->ready() || !peer.isValid()) return false;
    sendKeyPacket(peer, MSG_KEY_REQUEST);
    return true;
}

void RealMeshRouter::learnKey(const NodeAddress& peer, const uint8_t* key) {
    RealMeshKeys::LearnResult result = keys->learn(peer, key);
    if (result == RealMeshKeys::KEY_NEW) {
        Serial.printf("[ROUTER] Key of %s: %s\n", peer.getFullAddress().c_str(),
                      RealMeshKeys::fingerprint(key).c_str());
        if (keyCallback) keyCallback(peer, KEY_LEARNED);
    } else if (result == RealMeshKeys::KEY_CHANGED) {
        // Someone with this node's ID sent another key: refuse it
        Serial.printf("[ROUTER] Key of %s CHANGED, refused\n", peer.getFullAddress().c_str());
        if (keyCallback) keyCallback(peer, KEY_CHANGED);
    }
}

void RealMeshRouter::handleKeyPacket(const MessagePacket& packet) {
    if (!keys || !keys->ready() || packet.header.payloadLength < RealMeshCrypto::KEY_SIZE) return;
    // Retry copies of the same request get one answer
    if (deliveredMessages.checkAndRemember(packet.source.uuid.bytes, RM_UUID_LENGTH,
                                           packet.header.messageId, millis())) {
        return;
    }
    learnKey(packet.source, packet.payload);
    if (packet.header.messageType == MSG_KEY_REQUEST) {
        sendKeyPacket(packet.source, MSG_KEY_REPLY);
    }
    if (keys->hasKey(packet.source) &&
        memcmp(keys->peerKey(packet.source), packet.payload, RealMeshCrypto::KEY_SIZE) == 0) {
        releaseKeyWait(packet.source, true);
    } else {
        releaseKeyWait(packet.source, false);
    }
}

void RealMeshRouter::releaseKeyWait(const NodeAddress& peer, bool send) {
    for (size_t i = 0; i < keyWaits.size(); i++) {
        if (keyWaits[i].forRoute) continue;
        if (!(keyWaits[i].peer.uuid == peer.uuid) &&
            keyWaits[i].peer.getFullAddress() != peer.getFullAddress()) continue;
        KeyWait wait = keyWaits[i];
        keyWaits.erase(keyWaits.begin() + i);
        if (send) {
            // The UUID is only known now: the packets were built with the
            // address the user typed
            for (auto& p : wait.packets) p.destination = peer;
            sendPackets(wait.packets, true);
        } else {
            for (const auto& p : wait.packets) reportDelivery(p.header.messageId, wait.peer, DELIVERY_FAILED);
        }
        return;
    }
}

void RealMeshRouter::processKeyWaits(uint32_t now) {
    for (size_t i = 0; i < keyWaits.size();) {
        KeyWait& wait = keyWaits[i];
        if ((int32_t)(now - wait.deadline) < 0) { i++; continue; }
        if (wait.forRoute) {
            // Nobody answered: send it the old way, flooding. Its retries
            // reach farther (client nodes relay them).
            KeyWait gone = wait;
            keyWaits.erase(keyWaits.begin() + i);
            Serial.printf("[ROUTER] No route answer for %s, flooding\n", gone.peer.getFullAddress().c_str());
            sendPackets(gone.packets, true);
            continue;
        }
        if (wait.requests < RM_KEY_REQUESTS) {
            wait.requests++;
            wait.deadline = now + std::max<uint32_t>(RM_KEY_WAIT_MS, floodRoundTripMs());
            sendKeyPacket(wait.peer, MSG_KEY_REQUEST, true);
            i++;
            continue;
        }
        KeyWait gone = wait;
        keyWaits.erase(keyWaits.begin() + i);
        Serial.printf("[ROUTER] No key from %s, message not sent\n", gone.peer.getFullAddress().c_str());
        if (keyCallback) keyCallback(gone.peer, KEY_NO_ANSWER);
        for (const auto& p : gone.packets) reportDelivery(p.header.messageId, gone.peer, DELIVERY_FAILED);
    }
}

void RealMeshRouter::handleChannelData(const MessagePacket& packet, int16_t rssi, float snr) {
    if (!channels) return;
    MessagePacket plain = packet;
    int index = -1;
    int length = channels->open(plain, plain.payload, plain.header.payloadLength, index);
    if (length < 0) return;   // another group's channel
    plain.header.payloadLength = (uint8_t)length;
    plain.channelSlot = (uint8_t)(index + 1);
    handleDataMessage(plain, rssi, snr);
}

void RealMeshRouter::handleEncryptedData(const MessagePacket& packet, int16_t rssi, float snr) {
    MessagePacket plain = packet;
    int length = keys ? keys->open(plain, plain.payload, plain.header.payloadLength) : -1;
    if (length < 0) {
        // Not for our key, or we lost theirs: no ACK, so the sender learns
        // it wasn't read. Ask for their key (not more than once a minute).
        Serial.printf("[ROUTER] Can't read encrypted message from %s\n", packet.source.getFullAddress().c_str());
        if (keys && !keys->hasKey(packet.source) &&
            (millis() - lastKeyRequestMs > 60000 || lastKeyRequestPeer.getFullAddress() != packet.source.getFullAddress())) {
            sendKeyPacket(packet.source, MSG_KEY_REQUEST);
        }
        return;
    }
    plain.header.payloadLength = (uint8_t)length;
    handleDataMessage(plain, rssi, snr);
}

void RealMeshRouter::handleAnnounce(const MessagePacket& packet) {
    NodeStatus status = packet.header.payloadLength >= 1 ? (NodeStatus)packet.payload[0] : NODE_MOBILE;

    RoutingEntry* entry = findRoute(packet.source);
    if (entry) {
        entry->status = status;
    }
    if (status == NODE_STATIONARY) {
        addStationaryHub(packet.source);
    }
    NodeTelemetry telemetry;
    if (packet.header.payloadLength > 2 &&
        RealMeshTelemetry::decode(packet.payload + 2, packet.header.payloadLength - 2, telemetry)) {
        rememberTelemetry(packet.source, telemetry);
        if (telemetry.hasTime()) {
            if (timeHeard) timeHeard(packet.source, telemetry.unixTime, telemetry.timeStratum, packet.header.hopCount + 1);
            // Someone else told the time nearby: no need for ours
            timeAnswerPending = false;
        } else if (telemetry.wantsTime()) {
            considerTimeAnswer(packet);
        }
    }

    Serial.printf("[ROUTER] Announce from %s (%s, %d hops)\n",
                  packet.source.getFullAddress().c_str(),
                  status == NODE_STATIONARY ? "stationary" : "mobile",
                  packet.header.hopCount + 1);
}

void RealMeshRouter::handleAckMessage(const MessagePacket& packet) {
    // The acknowledged message ID is in the payload (header.messageId is the ACK's own ID)
    if (packet.header.payloadLength < sizeof(uint32_t)) {
        return;
    }
    uint32_t ackedId = 0;
    memcpy(&ackedId, packet.payload, sizeof(uint32_t));

    for (size_t i = 0; i < pendingDeliveries.size(); i++) {
        if (pendingDeliveries[i].packet.header.messageId != ackedId) continue;

        NodeAddress destination = pendingDeliveries[i].packet.destination;
        pendingDeliveries.erase(pendingDeliveries.begin() + i);
        removeQueuedCopies(ackedId);   // a retry may still be waiting
        updateRouteQuality(destination, true);
        stats.messagesDelivered++;

        Serial.printf("[ROUTER] Message %08x delivered to %s\n", ackedId,
                      destination.getFullAddress().c_str());
        if (deliveryCallback) {
            reportDelivery(ackedId, destination, DELIVERY_DELIVERED);
        }
        return;
    }

    // A message we gave up on, delivered later by a backbone node
    for (size_t i = 0; i < lateAcks.size(); i++) {
        if (lateAcks[i].messageId != ackedId) continue;
        NodeAddress destination = lateAcks[i].destination;
        lateAcks.erase(lateAcks.begin() + i);
        stats.messagesDelivered++;
        Serial.printf("[ROUTER] Message %08x delivered late to %s\n", ackedId, destination.getFullAddress().c_str());
        if (deliveryCallback) deliveryCallback(ackedId, destination, DELIVERY_DELIVERED);
        return;
    }
}

// How long a small question flooded a few hops out, and its answer coming
// back along the route, can take at the current spreading factor
uint32_t RealMeshRouter::floodRoundTripMs() const {
    uint32_t airtime = loraAirtimeMs(RM_FLOOD_ROUND_TRIP_BYTES, spreadingFactor);
    uint32_t slot = airtime + RM_RELAY_SLOT_GUARD_MS;
    uint32_t out = RM_RELAY_DELAY_MIN_MS + slot * (RM_RELAY_SNR_SLOTS + RM_RELAY_RANDOM_SLOTS) / 2 + airtime;
    uint32_t back = RM_RELAY_JITTER_MS + airtime;
    return RM_FLOOD_ROUND_TRIP_HOPS * (out + back);
}

uint32_t RealMeshRouter::relaySlotMs(const MessagePacket& packet) const {
    return loraAirtimeMs(RealMeshPacket::serializedSize(packet), spreadingFactor) + RM_RELAY_SLOT_GUARD_MS;
}

bool RealMeshRouter::queueRelay(const MessagePacket& packet, int16_t rssi, float snr) {
    // Hop limit and loops
    if (packet.header.hopCount + 1 >= packet.header.maxHops) return false;  // maxHops = farthest distance in hops
    if (isInPathHistory(packet, ownAddress)) return false;

    bool arrivedDirect = (packet.header.routingFlags & ROUTE_DIRECT) != 0;
    bool arrivedFlood = (packet.header.routingFlags & ROUTE_FLOOD) != 0;

    // A targeted packet is relayed only by the neighbour it names
    if (arrivedDirect && packet.header.nextHop != shortId(ownAddress)) return false;
    if (!arrivedDirect && !arrivedFlood) return false;
    if (arrivedFlood && clientSkipsRelay(packet)) {
        stats.relaysLeftToBackbone++;
        return false;
    }
    // Backbone filtering: blocked senders and filtered types stay here
    switch (filterVerdict(packet)) {
        case RealMeshBackboneFilter::BLOCKED_SENDER:
            stats.filteredSenders++;
            logPacket('D', packet, rssi, snr, RealMeshPacketLog::BLOCKED_SENDER);
            return false;
        case RealMeshBackboneFilter::FILTERED_TYPE:
            stats.filteredTypes++;
            logPacket('D', packet, rssi, snr, RealMeshPacketLog::FILTERED_TYPE);
            return false;
        default:
            break;
    }

    MessagePacket forward = packet;
    forward.header.hopCount++;
    // DESIGN.md "пеглање": high local priorities stay local. A backbone node
    // carrying someone else's subdomain's message lowers it to the global cap.
    // Public messages and announces go no higher than an ordinary public
    // message out there; direct messages no higher than our global cap.
    if (isBackbone() && forward.header.priority != PRIORITY_EMERGENCY &&
        !forward.source.subdomain.equalsIgnoreCase(ownAddress.subdomain)) {
        bool toAll = isBroadcast(forward) || forward.header.messageType == MSG_HEARTBEAT;
        uint8_t cap = toAll ? std::min<uint8_t>(priorities.globalCap, PRIORITY_PUBLIC) : priorities.globalCap;
        if (forward.header.priority > cap) {
            forward.header.priority = cap;
            stats.prioritiesCapped++;
        }
    }

    if (!isBroadcast(forward)) {
        RoutingEntry* route = findRoute(forward.destination);
        uint8_t keep = forward.header.routingFlags & ~(ROUTE_DIRECT | ROUTE_FLOOD);
        if (route) {
            // We know the way: narrow the packet down to one path
            forward.header.routingFlags = keep | ROUTE_DIRECT;
            forward.header.nextHop = route->nextHopId;
            route->lastUsed = millis();
        } else if (uint8_t via = (forward.header.routingFlags & ROUTE_RETRY) ? 0
                                 : staticNextHop(forward.destination, &packet)) {
            // Planned route (first tries only)
            forward.header.routingFlags = keep | ROUTE_DIRECT;
            forward.header.nextHop = via;
            stats.staticRouted++;
        } else {
            // We were chosen but don't know the way on: fall back to flooding
            forward.header.routingFlags = keep | ROUTE_FLOOD;
            forward.header.nextHop = 0;
        }
    }
    addToPathHistory(forward);
    if (forward.header.messageType == MSG_TRACE || forward.header.messageType == MSG_TRACE_REPLY) {
        // Traceroute: say who we are and how well we heard the last hop
        appendTraceHop(forward, shortId(ownAddress), rssi, snr);
    }

    uint32_t now = millis();
    uint32_t delay;
    if (arrivedDirect) {
        // We are the chosen relay: no competition, just a little jitter
        delay = randomBelow(RM_RELAY_JITTER_MS);
    } else {
        // Flood: slotted contention (see RM_RELAY_RANDOM_SLOTS). Nodes that
        // heard the sender weakly (probably farther away, so they extend
        // coverage the most) go first; the others usually hear that relay
        // and cancel theirs.
        uint32_t slot = relaySlotMs(forward);
        float clamped = std::max(-20.0f, std::min(10.0f, snr));
        uint32_t snrSlots = (uint32_t)((clamped + 20.0f) / 30.0f * RM_RELAY_SNR_SLOTS + 0.5f);
        uint32_t slotIndex = snrSlots + randomBelow(RM_RELAY_RANDOM_SLOTS);
        // Public messages: a nearby backbone node goes first; we usually hear
        // it and drop our copy
        if (!isBackbone() && isBroadcast(packet) && backboneNearby() &&
            packet.header.priority != PRIORITY_EMERGENCY) {
            slotIndex += RM_CLIENT_PUBLIC_DELAY_SLOTS;
        }
        delay = RM_RELAY_DELAY_MIN_MS + slotIndex * slot + randomBelow(RM_RELAY_SLOT_JITTER_MS);
    }

    enqueue(forward, now + delay, true, arrivedFlood);
    if (isBackbone() && forward.header.messageType == MSG_DATA && !isBroadcast(forward)) {
        holdForLater(forward, now);
    }
    return true;
}

// ----------------------------------------------------------------------------
// Store and forward (backbone nodes)
// ----------------------------------------------------------------------------

void RealMeshRouter::holdForLater(const MessagePacket& forward, uint32_t now) {
    for (HeldMessage& h : held) {
        if (h.packet.header.messageId == forward.header.messageId &&
            memcmp(h.packet.source.uuid.bytes, forward.source.uuid.bytes, RM_UUID_LENGTH) == 0) {
            return;   // a retry of one we already keep
        }
    }
    if (held.size() >= RM_HOLD_MAX_MESSAGES) held.erase(held.begin());   // oldest goes
    HeldMessage h;
    h.packet = forward;
    h.heldAtMs = now;
    h.lastTryMs = 0;
    h.attempts = 0;
    held.push_back(h);
    heldChangeCount++;
}

void RealMeshRouter::dropHeld(uint32_t messageId, const NodeAddress& destination) {
    for (size_t i = 0; i < held.size(); i++) {
        if (held[i].packet.header.messageId == messageId &&
            held[i].packet.destination.getFullAddress() == destination.getFullAddress()) {
            held.erase(held.begin() + i);
            heldChangeCount++;
            return;
        }
    }
}

void RealMeshRouter::releaseHeldFor(const NodeAddress& node, uint32_t now) {
    String address = node.getFullAddress();
    for (HeldMessage& h : held) {
        if (h.packet.destination.getFullAddress() != address) continue;
        // While the sender is still retrying, its own copies will do
        if (now - h.heldAtMs < RM_HOLD_ARM_MS) continue;
        if (h.lastTryMs && now - h.lastTryMs < RM_HOLD_RETRY_MS) continue;
        if (h.attempts >= RM_HOLD_ATTEMPTS) continue;
        MessagePacket copy = h.packet;
        // New sequence number: relays see a new copy; the receiver still
        // shows it once and ACKs it to the original sender
        copy.header.sequenceNumber += 0x40 + h.attempts;
        // Still our relay of the sender's packet (hops and path stay), but
        // aimed at the node now that we have heard it
        uint8_t keep = copy.header.routingFlags & ~(ROUTE_DIRECT | ROUTE_FLOOD);
        RoutingEntry* route = findRoute(copy.destination);
        copy.header.routingFlags = keep | ROUTE_RETRY | (route ? ROUTE_DIRECT : ROUTE_FLOOD);
        copy.header.nextHop = route ? route->nextHopId : 0;
        seenPackets.checkAndRemember(copy.source.uuid.bytes, RM_UUID_LENGTH, packetKey(copy), now);
        // Give the node a moment to finish what it is sending
        enqueue(copy, now + 1500 + randomBelow(RM_RELAY_JITTER_MS), false, false);
        h.attempts++;
        h.lastTryMs = now;
        stats.heldReleased++;
        Serial.printf("[ROUTER] %s is back: resending held message %08x (try %u)\n",
                      address.c_str(), copy.header.messageId, h.attempts);
    }
}

// [0] version 1, [1] count, then per message: age in minutes u16, tries u8,
// packet length u16 and the packet as it goes on air
std::vector<uint8_t> RealMeshRouter::exportHeld(uint32_t now) const {
    std::vector<uint8_t> out;
    out.push_back(1);
    out.push_back((uint8_t)held.size());
    for (const HeldMessage& h : held) {
        uint32_t minutes = (now - h.heldAtMs) / 60000UL;
        if (minutes > 0xFFFF) minutes = 0xFFFF;
        std::vector<uint8_t> bytes = RealMeshPacket::serialize(h.packet);
        out.push_back((uint8_t)minutes);
        out.push_back((uint8_t)(minutes >> 8));
        out.push_back(h.attempts);
        out.push_back((uint8_t)bytes.size());
        out.push_back((uint8_t)(bytes.size() >> 8));
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    return out;
}

size_t RealMeshRouter::importHeld(const std::vector<uint8_t>& blob, uint32_t now) {
    if (blob.size() < 2 || blob[0] != 1) return 0;
    size_t n = 2, read = 0;
    for (uint8_t i = 0; i < blob[1]; i++) {
        if (n + 5 > blob.size()) break;
        uint32_t minutes = blob[n] | (blob[n + 1] << 8);
        uint8_t attempts = blob[n + 2];
        size_t length = blob[n + 3] | (blob[n + 4] << 8);
        n += 5;
        if (n + length > blob.size()) break;
        std::vector<uint8_t> bytes(blob.begin() + n, blob.begin() + n + length);
        n += length;
        HeldMessage h;
        if (!RealMeshPacket::deserialize(bytes, h.packet)) continue;
        if ((uint64_t)minutes * 60000ULL >= RM_HOLD_MAX_AGE_MS) continue;   // too old by now
        h.heldAtMs = now - minutes * 60000UL;
        h.lastTryMs = 0;
        h.attempts = attempts;
        bool known = false;
        for (const HeldMessage& k : held) {
            if (k.packet.header.messageId == h.packet.header.messageId &&
                k.packet.destination.getFullAddress() == h.packet.destination.getFullAddress()) {
                known = true;
            }
        }
        if (known) continue;
        if (held.size() >= RM_HOLD_MAX_MESSAGES) held.erase(held.begin());
        held.push_back(h);
        read++;
    }
    return read;
}

void RealMeshRouter::processHeld(uint32_t now) {
    for (size_t i = 0; i < held.size();) {
        const HeldMessage& h = held[i];
        bool expired = now - h.heldAtMs > RM_HOLD_MAX_AGE_MS;
        bool givenUp = h.attempts >= RM_HOLD_ATTEMPTS && now - h.lastTryMs > RM_HOLD_RETRY_MS;
        if (expired || givenUp || !isBackbone()) {
            held.erase(held.begin() + i);
            heldChangeCount++;
        } else {
            i++;
        }
    }
    for (size_t i = 0; i < lateAcks.size();) {
        if (now - lateAcks[i].failedAtMs > RM_HOLD_MAX_AGE_MS) lateAcks.erase(lateAcks.begin() + i);
        else i++;
    }
}

// ----------------------------------------------------------------------------
// Outgoing
// ----------------------------------------------------------------------------

uint32_t RealMeshRouter::sendDirectMessage(const NodeAddress& destination, const String& message, bool encrypted,
                                           uint8_t priority) {
    // 255 is SOS only, and a message is never below system traffic
    if (priority == 0) priority = priorities.direct;
    if (priority > PRIORITY_USER_MAX) priority = PRIORITY_USER_MAX;
    if (priority < PRIORITY_PUBLIC) priority = PRIORITY_PUBLIC;
    if (!destination.isValid() || destination.getFullAddress() == ownAddress.getFullAddress()) {
        Serial.println("[ROUTER] Invalid destination");
        return 0;
    }
    if (encrypted && !(keys && keys->ready())) {
        Serial.println("[ROUTER] No keys, can't encrypt");
        return 0;
    }
    if (message.isEmpty() || message.length() > maxMessageLength(destination, encrypted)) {
        Serial.printf("[ROUTER] Message length %d not allowed (max %d)\n",
                      message.length(), maxMessageLength(destination, encrypted));
        return 0;
    }
    // The user types a name; keys belong to the node's UUID, which we know
    // once we have heard from it
    NodeAddress target = destination;
    bool noUuid = true;
    for (int i = 0; i < RM_UUID_LENGTH; i++) if (target.uuid.bytes[i]) noUuid = false;
    if (noUuid) {
        RoutingEntry* route = findRoute(destination);
        if (route) target.uuid = route->destination.uuid;
    }
    std::vector<MessagePacket> packets = buildPackets(target, message, priority, encrypted);
    if (packets.empty()) return 0;

    size_t waiting = 0;
    for (const auto& w : keyWaits) waiting += w.packets.size();
    bool haveRoute = findRoute(target) != nullptr || staticNextHop(target) != 0;
    if (packets.size() > 1 && pendingDeliveries.size() + waiting + packets.size() > RM_MAX_PENDING_DELIVERIES) {
        Serial.println("[ROUTER] Too many messages waiting for delivery");
        return 0;
    }
    if (packets.size() > 1) {
        PartGroup group = {packets[0].header.messageId, destination, {}, false, false};
        for (const auto& p : packets) group.waiting.push_back(p.header.messageId);
        if (partGroups.size() >= RM_MAX_PENDING_DELIVERIES) partGroups.erase(partGroups.begin());
        partGroups.push_back(group);
    }
    uint32_t id = packets[0].header.messageId;

    bool needKey = encrypted && !keys->hasKey(target);
    if (needKey || !haveRoute) {
        // Park the message until the destination tells us its key (that
        // exchange also finds the way), or until someone tells us the way
        bool forRoute = !needKey;
        for (auto& w : keyWaits) {
            if (w.forRoute == forRoute && w.peer.getFullAddress() == destination.getFullAddress()) {
                w.packets.insert(w.packets.end(), packets.begin(), packets.end());
                return id;
            }
        }
        if (keyWaits.size() >= RM_MAX_PENDING_DELIVERIES) {
            for (const auto& p : packets) reportDelivery(p.header.messageId, destination, DELIVERY_FAILED);
            return id;
        }
        if (forRoute) {
            keyWaits.push_back({target, packets, millis() + std::max<uint32_t>(RM_ROUTE_WAIT_MS, floodRoundTripMs()), 1, true});
            sendRouteRequest(target);
            Serial.printf("[ROUTER] Asking the way to %s first\n", destination.getFullAddress().c_str());
        } else {
            keyWaits.push_back({destination, packets, millis() + std::max<uint32_t>(RM_KEY_WAIT_MS, floodRoundTripMs()), 1, false});
            sendKeyPacket(destination, MSG_KEY_REQUEST);
            Serial.printf("[ROUTER] Asking %s for its key first\n", destination.getFullAddress().c_str());
        }
        return id;
    }
    return sendPackets(packets, true) ? id : 0;
}

uint32_t RealMeshRouter::sendPublicMessage(const String& message) {
    NodeAddress broadcast = {};  // Empty address = whole network ("svet")
    if (message.isEmpty() || message.length() > maxMessageLength(broadcast)) return 0;
    std::vector<MessagePacket> packets = buildPackets(broadcast, message, priorities.publicMsg, false);
    if (packets.empty()) return 0;
    if (packets.size() > 1) {
        Serial.printf("[ROUTER] Long message %08x in %u parts\n", packets[0].header.messageId,
                      (unsigned)packets.size());
    }
    return sendPackets(packets, false);
}

uint32_t RealMeshRouter::sendChannelMessage(const String& channel, const String& message) {
    int index = channels ? channels->find(channel) : -1;
    if (index < 0) {
        Serial.printf("[ROUTER] Unknown channel %s\n", channel.c_str());
        return 0;
    }
    NodeAddress broadcast = {};
    // Sized like an encrypted message: the channel adds the same overhead
    if (message.isEmpty() || message.length() > maxMessageLength(broadcast, true)) return 0;
    std::vector<MessagePacket> packets = buildPackets(broadcast, message, priorities.channel, true);
    if (packets.empty()) return 0;
    for (MessagePacket& p : packets) {
        p.header.routingFlags = (p.header.routingFlags & ~ROUTE_ENCRYPTED) | ROUTE_CHANNEL;
        p.channelSlot = (uint8_t)(index + 1);
    }
    return sendPackets(packets, false);
}

std::vector<MessagePacket> RealMeshRouter::buildPackets(const NodeAddress& destination, const String& message,
                                                        uint8_t priority, bool encrypted) {
    std::vector<MessagePacket> packets;
    size_t single = singlePacketLength(destination, encrypted);
    if (message.length() <= single) {
        packets.push_back(RealMeshPacket::createDataPacket(ownAddress, destination, message, priority, encrypted));
        return packets;
    }
    if (single <= RealMeshSegment::HEADER_SIZE) return packets;
    std::vector<String> parts = RealMeshSegment::split(message, single - RealMeshSegment::HEADER_SIZE);
    if (parts.empty()) return packets;

    uint16_t group = nextPartGroup++;
    if (randomSource) group = (uint16_t)randomSource(65536);
    for (size_t i = 0; i < parts.size(); i++) {
        MessagePacket packet = RealMeshPacket::createDataPacket(ownAddress, destination, parts[i], priority, encrypted);
        size_t length = packet.header.payloadLength;
        memmove(packet.payload + RealMeshSegment::HEADER_SIZE, packet.payload, length);
        RealMeshSegment::writeHeader(packet.payload, group, (uint8_t)i, (uint8_t)parts.size());
        packet.header.payloadLength = (uint8_t)(length + RealMeshSegment::HEADER_SIZE);
        packet.header.routingFlags |= ROUTE_SEGMENT;
        packets.push_back(packet);
    }
    return packets;
}

bool RealMeshRouter::sealPacket(MessagePacket& packet) const {
    if (packet.header.routingFlags & ROUTE_CHANNEL) {
        if (!channels || packet.channelSlot == 0) return false;
        size_t capacity = RealMeshPacket::maxPayloadFor(packet.source, packet.destination);
        size_t sealed = channels->seal(packet, packet.channelSlot - 1, packet.payload,
                                       packet.header.payloadLength, capacity);
        if (!sealed) return false;
        packet.header.payloadLength = (uint8_t)sealed;
        return true;
    }
    if (!(packet.header.routingFlags & ROUTE_ENCRYPTED)) return true;
    if (!keys) return false;
    size_t capacity = RealMeshPacket::maxPayloadFor(packet.source, packet.destination);
    size_t sealed = keys->seal(packet, packet.payload, packet.header.payloadLength, capacity);
    if (!sealed) return false;
    packet.header.payloadLength = (uint8_t)sealed;
    return true;
}

uint32_t RealMeshRouter::sendPackets(std::vector<MessagePacket>& packets, bool trackDelivery) {
    uint32_t first = 0;
    for (size_t i = 0; i < packets.size(); i++) {
        MessagePacket& packet = packets[i];
        if (!sealPacket(packet)) {
            if (trackDelivery) reportDelivery(packet.header.messageId, packet.destination, DELIVERY_FAILED);
            continue;
        }
        uint32_t id = originate(packet, trackDelivery);
        if (i == 0) first = id;
    }
    return first;
}

void RealMeshRouter::noteOwnEcho(const MessagePacket& packet) {
    // A copy of our own direct message, sent on by a neighbour: it left
    // our radio range. Told to the app once, as an in-between state.
    if (packet.header.hopCount == 0) return;
    for (PendingDelivery& pending : pendingDeliveries) {
        if (pending.packet.header.messageId != packet.header.messageId) continue;
        if (pending.relayReported) return;
        pending.relayReported = true;
        uint32_t id = packet.header.messageId;
        for (PartGroup& group : partGroups) {
            if (std::find(group.waiting.begin(), group.waiting.end(), id) == group.waiting.end()) continue;
            if (group.relayReported || group.failed) return;
            group.relayReported = true;
            id = group.messageId;
            break;
        }
        if (deliveryCallback) deliveryCallback(id, pending.packet.destination, DELIVERY_RELAYED);
        return;
    }
}

void RealMeshRouter::reportDelivery(uint32_t messageId, const NodeAddress& destination, DeliveryState state) {
    for (size_t g = 0; g < partGroups.size(); g++) {
        PartGroup& group = partGroups[g];
        auto it = std::find(group.waiting.begin(), group.waiting.end(), messageId);
        if (it == group.waiting.end()) continue;
        group.waiting.erase(it);
        uint32_t reportedId = group.messageId;
        bool report = false;
        if (state == DELIVERY_FAILED && !group.failed) {
            group.failed = true;   // one lost part: the message can't be read
            report = true;
        } else if (group.waiting.empty() && !group.failed) {
            report = true;
        }
        if (group.waiting.empty()) partGroups.erase(partGroups.begin() + g);
        if (report && deliveryCallback) deliveryCallback(reportedId, destination, state);
        return;
    }
    if (state == DELIVERY_FAILED) {
        if (lateAcks.size() >= RM_LATE_ACK_MEMORY) lateAcks.erase(lateAcks.begin());
        lateAcks.push_back({messageId, destination, millis()});
    }
    if (deliveryCallback) deliveryCallback(messageId, destination, state);
}

uint32_t RealMeshRouter::sendEmergencyMessage(const String& message, uint8_t repeats) {
    NodeAddress broadcast = {};
    if (message.isEmpty() || message.length() > singlePacketLength(broadcast)) return 0;
    MessagePacket packet = RealMeshPacket::createDataPacket(ownAddress, broadcast, message, PRIORITY_EMERGENCY);
    uint32_t id = originate(packet, false);
    if (id && repeats > 0) {
        // Only the newest emergency keeps repeating
        pendingRepeats.clear();
        pendingRepeats.push_back({packet, millis() + RM_SOS_REPEAT_INTERVAL_MS, repeats});
    }
    return id;
}

// ----------------------------------------------------------------------------
// Traceroute
// ----------------------------------------------------------------------------
//
// Request payload: one 3-byte record per node that received it on the way
// (relays and the target): short ID, -RSSI, SNR*4.
// Reply payload: request ID (4 bytes, little endian), number of forward
// records, the forward records, then one record per node that received the
// reply on the way back (relays and finally us).

static const size_t TRACE_RECORD_SIZE = 3;
static const size_t TRACE_REPLY_HEADER = 5;

bool RealMeshRouter::appendTraceHop(MessagePacket& packet, uint8_t id, int16_t rssi, float snr) {
    size_t room = RealMeshPacket::maxPayloadFor(packet.source, packet.destination);
    size_t len = packet.header.payloadLength;
    if (len + TRACE_RECORD_SIZE > room) return false;
    int r = -rssi;
    if (r < 0) r = 0;
    if (r > 255) r = 255;
    int q = (int)(snr * 4.0f + (snr >= 0 ? 0.5f : -0.5f));
    if (q < -128) q = -128;
    if (q > 127) q = 127;
    packet.payload[len] = id;
    packet.payload[len + 1] = (uint8_t)r;
    packet.payload[len + 2] = (uint8_t)(int8_t)q;
    packet.header.payloadLength = len + TRACE_RECORD_SIZE;
    return true;
}

TraceHop RealMeshRouter::readTraceHop(const uint8_t* record) {
    TraceHop hop;
    hop.id = record[0];
    hop.rssi = -(int16_t)record[1];
    hop.snr = (int8_t)record[2] / 4.0f;
    return hop;
}

uint32_t RealMeshRouter::sendTrace(const NodeAddress& destination) {
    if (!destination.isValid() || destination.getFullAddress() == ownAddress.getFullAddress()) return 0;
    if (pendingTraces.size() >= RM_MAX_PENDING_TRACES) return 0;
    MessagePacket packet = RealMeshPacket::createDataPacket(ownAddress, destination, "", PRIORITY_DIRECT);
    packet.header.messageType = MSG_TRACE;
    packet.header.payloadLength = 0;
    uint32_t id = originate(packet, false);
    if (id) {
        // Long enough for the request to get there and the answer to come
        // back over the same number of hops
        pendingTraces.push_back({id, destination, millis() + 2 * ackTimeoutFor(packet)});
    }
    return id;
}

void RealMeshRouter::handleTrace(const MessagePacket& packet, int16_t rssi, float snr) {
    MessagePacket request = packet;
    appendTraceHop(request, shortId(ownAddress), rssi, snr);
    size_t forwardRecords = request.header.payloadLength / TRACE_RECORD_SIZE;

    MessagePacket reply = RealMeshPacket::createDataPacket(ownAddress, packet.source, "", PRIORITY_DIRECT);
    reply.header.messageType = MSG_TRACE_REPLY;
    size_t room = RealMeshPacket::maxPayloadFor(reply.source, reply.destination);
    if (room < TRACE_REPLY_HEADER) return;
    size_t maxForward = (room - TRACE_REPLY_HEADER) / TRACE_RECORD_SIZE;
    if (forwardRecords > maxForward) forwardRecords = maxForward;
    uint32_t requestId = packet.header.messageId;
    reply.payload[0] = requestId & 0xFF;
    reply.payload[1] = (requestId >> 8) & 0xFF;
    reply.payload[2] = (requestId >> 16) & 0xFF;
    reply.payload[3] = (requestId >> 24) & 0xFF;
    reply.payload[4] = (uint8_t)forwardRecords;
    memcpy(reply.payload + TRACE_REPLY_HEADER, request.payload, forwardRecords * TRACE_RECORD_SIZE);
    reply.header.payloadLength = TRACE_REPLY_HEADER + forwardRecords * TRACE_RECORD_SIZE;

    Serial.printf("[ROUTER] Trace from %s, %u hops\n", packet.source.getFullAddress().c_str(),
                  (unsigned)forwardRecords);
    prepareRouting(reply);  // we just learned the way back from the request
    seenPackets.checkAndRemember(ownAddress.uuid.bytes, RM_UUID_LENGTH, packetKey(reply), millis());
    enqueue(reply, millis() + randomBelow(RM_RELAY_JITTER_MS), false, false);
}

void RealMeshRouter::handleTraceReply(const MessagePacket& packet, int16_t rssi, float snr) {
    if (packet.header.payloadLength < TRACE_REPLY_HEADER) return;
    const uint8_t* p = packet.payload;
    uint32_t requestId = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    size_t forwardRecords = p[4];
    size_t len = packet.header.payloadLength;
    if (TRACE_REPLY_HEADER + forwardRecords * TRACE_RECORD_SIZE > len) return;

    auto it = pendingTraces.begin();
    while (it != pendingTraces.end() && it->id != requestId) ++it;
    if (it == pendingTraces.end()) return;  // not ours, or already timed out
    NodeAddress target = it->target;
    pendingTraces.erase(it);

    std::vector<TraceHop> forward, back;
    size_t offset = TRACE_REPLY_HEADER;
    for (size_t i = 0; i < forwardRecords; i++, offset += TRACE_RECORD_SIZE) {
        forward.push_back(readTraceHop(p + offset));
    }
    for (; offset + TRACE_RECORD_SIZE <= len; offset += TRACE_RECORD_SIZE) {
        back.push_back(readTraceHop(p + offset));
    }
    // The last step back is how we heard the final transmitter
    back.push_back({shortId(ownAddress), rssi, snr});

    if (traceCallback) traceCallback(requestId, target, true, forward, back);
}

void RealMeshRouter::processTraces(uint32_t now) {
    for (size_t i = 0; i < pendingTraces.size();) {
        if ((int32_t)(now - pendingTraces[i].deadline) < 0) {
            i++;
            continue;
        }
        PendingTrace expired = pendingTraces[i];
        pendingTraces.erase(pendingTraces.begin() + i);
        if (traceCallback) traceCallback(expired.id, expired.target, false, {}, {});
    }
}

NodeAddress RealMeshRouter::addressForShortId(uint8_t id) const {
    if (id == shortId(ownAddress)) return ownAddress;
    auto n = neighbours.find(id);
    if (n != neighbours.end() && n->second.address.isValid()) return n->second.address;
    for (const auto& kv : routingTable) {
        if (shortId(kv.second.destination) == id) return kv.second.destination;
    }
    return NodeAddress();
}

void RealMeshRouter::processRepeats(uint32_t now) {
    for (size_t i = 0; i < pendingRepeats.size();) {
        PendingRepeat& r = pendingRepeats[i];
        if ((int32_t)(now - r.dueMs) < 0) {
            i++;
            continue;
        }
        // Same message ID, new sequence number: relays pass the new copy on,
        // nodes that already have the message don't show it again
        r.packet.header.sequenceNumber++;
        prepareRouting(r.packet);
        seenPackets.checkAndRemember(ownAddress.uuid.bytes, RM_UUID_LENGTH, packetKey(r.packet), now);
        enqueue(r.packet, now, false, false);
        r.left--;
        if (r.left == 0) {
            pendingRepeats.erase(pendingRepeats.begin() + i);
        } else {
            r.dueMs = now + RM_SOS_REPEAT_INTERVAL_MS;
            i++;
        }
    }
}

bool RealMeshRouter::sendAnnounce() {
    HeartbeatData announce;
    announce.sender = ownAddress;
    announce.status = ownStatus;
    if (telemetrySource) announce.telemetry = telemetrySource();
    if (timeSource) {
        uint32_t utc = 0;
        uint8_t stratum = 0;
        if (timeSource(utc, stratum)) announce.telemetry.setTime(utc, stratum);
        else announce.telemetry.setWantsTime(true);
    }
    timeAnswerPending = false;   // whoever asked hears this one

    MessagePacket packet = RealMeshPacket::createHeartbeatPacket(ownAddress, announce);
    packet.header.priority = priorities.announce;
    originate(packet, false);

    lastAnnounce = millis();
    stats.lastHeartbeat = lastAnnounce;
    Serial.printf("[ROUTER] Announce queued (%s)\n", ownStatus == NODE_STATIONARY ? "stationary" : "mobile");
    return true;
}

size_t RealMeshRouter::singlePacketLength(const NodeAddress& destination, bool encrypted) const {
    size_t room = RealMeshPacket::maxPayloadFor(ownAddress, destination);
    if (!encrypted) return room;
    return room > RealMeshKeys::OVERHEAD ? room - RealMeshKeys::OVERHEAD : 0;
}

size_t RealMeshRouter::maxMessageLength(const NodeAddress& destination, bool encrypted) const {
    size_t single = singlePacketLength(destination, encrypted);
    if (single <= RealMeshSegment::HEADER_SIZE) return single;
    size_t inParts = RM_MAX_MESSAGE_PARTS * (single - RealMeshSegment::HEADER_SIZE);
    size_t longest = std::min(inParts, (size_t)RM_MAX_MESSAGE_LENGTH);
    return std::max(single, longest);
}

uint32_t RealMeshRouter::originate(MessagePacket& packet, bool trackDelivery) {
    if (packet.header.messageType == MSG_DATA && isBroadcast(packet)) rememberPublic(packet, millis());
    bool usedRoute = prepareRouting(packet);

    // Remember our own packet so relayed echoes are ignored
    seenPackets.checkAndRemember(ownAddress.uuid.bytes, RM_UUID_LENGTH, packetKey(packet), millis());
    enqueue(packet, millis(), false, false);

    if (trackDelivery) {
        if (pendingDeliveries.size() >= RM_MAX_PENDING_DELIVERIES) {
            // Give up on the oldest one rather than refusing the new message
            PendingDelivery oldest = pendingDeliveries.front();
            pendingDeliveries.erase(pendingDeliveries.begin());
            stats.messagesFailed++;
            if (deliveryCallback) {
                reportDelivery(oldest.packet.header.messageId, oldest.packet.destination, DELIVERY_FAILED);
            }
        }
        PendingDelivery pending;
        pending.packet = packet;
        pending.retries = 0;
        pending.awaitingTransmit = true;
        pending.sentViaRoute = usedRoute;
        pending.ackDeadline = 0;
        pending.relayReported = false;
        pending.retryNow = false;
        pending.quickRetryUsed = false;
        pendingDeliveries.push_back(pending);
    }

    Serial.printf("[ROUTER] Queued %08x to %s (%s)\n", packet.header.messageId,
                  isBroadcast(packet) ? "svet" : packet.destination.getFullAddress().c_str(),
                  usedRoute ? "direct route" : "flood");
    return packet.header.messageId;
}

bool RealMeshRouter::prepareRouting(MessagePacket& packet, bool allowStatic) {
    uint8_t keep = packet.header.routingFlags & ~(ROUTE_DIRECT | ROUTE_FLOOD);
    packet.header.hopCount = 0;
    memset(packet.header.pathHistory, 0, RM_PATH_HISTORY_SIZE);
    addToPathHistory(packet);

    RoutingEntry* route = isBroadcast(packet) ? nullptr : findRoute(packet.destination);
    if (route) {
        packet.header.routingFlags = keep | ROUTE_DIRECT;
        packet.header.nextHop = route->nextHopId;
        route->lastUsed = millis();
        return true;
    }
    uint8_t via = (allowStatic && !isBroadcast(packet)) ? staticNextHop(packet.destination) : 0;
    if (via) {
        packet.header.routingFlags = keep | ROUTE_DIRECT;
        packet.header.nextHop = via;
        stats.staticRouted++;
        return false;   // not a learned route: nothing to forget if it fails
    }

    packet.header.routingFlags = keep | ROUTE_FLOOD;
    packet.header.nextHop = 0;
    return false;
}

void RealMeshRouter::enqueue(const MessagePacket& packet, uint32_t notBefore, bool isRelay, bool cancelOnDuplicate,
                             uint8_t hopResends) {
    TxEntry entry;
    entry.packet = packet;
    entry.key = packetKey(packet);
    entry.queuedAt = millis();
    entry.notBefore = notBefore;
    entry.sendAttempts = 0;
    entry.isRelay = isRelay;
    entry.cancelOnDuplicate = cancelOnDuplicate;
    entry.hopResends = hopResends;

    if (!txQueue.push(entry)) {
        stats.messagesDropped++;
        logPacket('D', packet, 0, 0, RealMeshPacketLog::QUEUE_FULL);
        Serial.println("[ROUTER] Transmit queue full, dropped oldest entry");
    }
}

void RealMeshRouter::sendAck(const MessagePacket& dataPacket) {
    MessagePacket ack = RealMeshPacket::createAckPacket(ownAddress, dataPacket.source, dataPacket.header.messageId);
    prepareRouting(ack);  // we just learned the way back from the data packet
    seenPackets.checkAndRemember(ownAddress.uuid.bytes, RM_UUID_LENGTH, packetKey(ack), millis());
    enqueue(ack, millis() + randomBelow(RM_RELAY_JITTER_MS), false, false);
}

void RealMeshRouter::pumpTxQueue(uint32_t now) {
    if (!sendCallback) return;

    int index = txQueue.nextReady(now);
    if (index < 0) return;

    // Copy: the send callback may block for seconds and we must not hold a
    // reference into the queue while it runs
    TxEntry entry = txQueue.at(index);
    uint32_t airtime = loraAirtimeMs(RealMeshPacket::serializedSize(entry.packet), spreadingFactor);

    if (!dutyCycle.canTransmit(now, airtime)) {
        // Stays queued until the hourly budget frees up
        return;
    }

    txQueue.removeAt(index);

    if (sendCallback(entry.packet)) {
        logPacket('T', entry.packet, 0, 0);
        dutyCycle.record(now, airtime);
        onTransmitted(entry, now);
        return;
    }

    // Channel busy or radio error: back off and try again a few times
    entry.sendAttempts++;
    if (entry.sendAttempts >= RM_TX_MAX_SEND_ATTEMPTS) {
        stats.messagesDropped++;
        logPacket('D', entry.packet, 0, 0, RealMeshPacketLog::SEND_FAILED);
        Serial.printf("[ROUTER] Giving up sending %08x after %d attempts\n",
                      entry.packet.header.messageId, entry.sendAttempts);
        return;
    }
    entry.notBefore = now + RM_TX_BUSY_BACKOFF_MS * entry.sendAttempts + randomBelow(RM_RELAY_JITTER_MS);
    txQueue.push(entry);
}

void RealMeshRouter::onTransmitted(const TxEntry& entry, uint32_t now) {
    if (probeActive && entry.packet.header.messageType == MSG_PROBE &&
        entry.packet.header.messageId == probeId) {
        probeDeadline = now + probeRoundMs(probeSlots);   // answers come after it's on air
    }
    watchHop(entry, now);
    if (entry.hopResends > 0) {
        stats.hopResends++;
        return;
    }
    if (entry.isRelay) {
        stats.messagesForwarded++;
        return;
    }
    stats.messagesSent++;

    // Start the ACK timer only now that the message is actually on air
    for (PendingDelivery& pending : pendingDeliveries) {
        if (pending.packet.header.messageId == entry.packet.header.messageId &&
            pending.packet.header.sequenceNumber == entry.packet.header.sequenceNumber) {
            pending.awaitingTransmit = false;
            pending.ackDeadline = now + ackTimeoutFor(entry.packet);
        }
    }
}

uint32_t RealMeshRouter::ackTimeoutFor(const MessagePacket& packet) {
    // Time for the packet to travel and the ACK to come back, plus margin
    uint32_t airtime = loraAirtimeMs(RealMeshPacket::serializedSize(packet), spreadingFactor);
    if (packet.header.routingFlags & ROUTE_DIRECT) {
        RoutingEntry* route = findRoute(packet.destination);
        uint32_t hops = route ? route->hopCount : 1;
        return RM_ACK_TIMEOUT_DIRECT + 2 * hops * (airtime + RM_RELAY_JITTER_MS);
    }
    // A flood waits in relay slots at every hop (half the slot window on
    // average); allow for a few hops of that on top
    uint32_t slotWait = relaySlotMs(packet) * (RM_RELAY_SNR_SLOTS + RM_RELAY_RANDOM_SLOTS) / 2;
    return RM_ACK_TIMEOUT_FLOOD + 4 * airtime + 3 * slotWait;
}

void RealMeshRouter::processDeliveries(uint32_t now) {
    for (size_t i = 0; i < pendingDeliveries.size();) {
        PendingDelivery& pending = pendingDeliveries[i];
        if (pending.awaitingTransmit) {
            if (txQueue.contains(packetKey(pending.packet))) {
                i++;
                continue;
            }
            // It left the queue without going on air (channel busy too long,
            // queue full, too old): count it as a try that got no ACK, so the
            // message still gets its retries and a final state
            pending.awaitingTransmit = false;
            pending.ackDeadline = now;
            stats.unsentTries++;
        }
        if ((int32_t)(now - pending.ackDeadline) < 0) {
            i++;
            continue;
        }

        // No ACK in time. A learned route that didn't work is dropped, so
        // the retry floods and can find another way.
        if (pending.sentViaRoute) {
            updateRouteQuality(pending.packet.destination, false);
            removeRoute(pending.packet.destination);
        }

        // A relay told us the route broke: one extra try at once, by flood,
        // on top of the usual retries (the route, not the message, failed)
        bool quick = pending.retryNow && !pending.quickRetryUsed;
        pending.retryNow = false;
        if (!quick && (pending.retries >= RM_MAX_RETRY_ATTEMPTS || pending.retries >= RETRY_DELAY_COUNT)) {
            uint32_t id = pending.packet.header.messageId;
            NodeAddress destination = pending.packet.destination;
            pendingDeliveries.erase(pendingDeliveries.begin() + i);
            stats.messagesFailed++;
            Serial.printf("[ROUTER] Message %08x to %s not delivered\n", id, destination.getFullAddress().c_str());
            if (deliveryCallback) {
                reportDelivery(id, destination, DELIVERY_FAILED);
            }
            continue;
        }

        // Same message ID (the receiver shows it once), new sequence number
        // (relays see a new copy and pass it on)
        uint32_t delay = quick ? randomBelow(RM_RELAY_JITTER_MS) : RETRY_DELAYS_MS[pending.retries];
        if (quick) pending.quickRetryUsed = true;
        else pending.retries++;
        pending.packet.header.sequenceNumber++;
        pending.packet.header.routingFlags |= ROUTE_RETRY;   // every node relays a retry
        pending.sentViaRoute = prepareRouting(pending.packet, false);
        pending.awaitingTransmit = true;
        seenPackets.checkAndRemember(ownAddress.uuid.bytes, RM_UUID_LENGTH, packetKey(pending.packet), now);
        enqueue(pending.packet, now + delay, false, false);

        Serial.printf("[ROUTER] No ACK for %08x, retry %d in %u s\n",
                      pending.packet.header.messageId, pending.retries, delay / 1000);
        i++;
    }
}

// ----------------------------------------------------------------------------
// Public history: backbone nodes replay what a node missed
// ----------------------------------------------------------------------------

void RealMeshRouter::rememberPublic(const MessagePacket& packet, uint32_t now) {
    if (packet.header.messageType != MSG_DATA || (packet.header.routingFlags & ROUTE_HISTORY)) return;
    recentPublicIds.push_back(packet.header.messageId);
    if (recentPublicIds.size() > RM_HISTORY_KNOWN_IDS) recentPublicIds.erase(recentPublicIds.begin());
    if (!isBackbone()) return;
    // What we don't carry, we don't replay later either
    if (filterVerdict(packet) != RealMeshBackboneFilter::PASS) return;
    if (history.size() >= RM_HISTORY_SIZE) history.erase(history.begin());
    history.push_back({packet, now});
}

bool RealMeshRouter::requestHistory(bool byHand) {
    uint32_t now = millis();
    if (isBackbone()) return false;
    if (byHand && askedHistory && now - lastHistoryAskMs < RM_HISTORY_MANUAL_GAP_MS) return false;
    // The backbone neighbour heard most recently
    const Neighbour* best = nullptr;
    uint32_t bestAt = 0;
    for (const auto& kv : backboneHeard) {
        if (now - kv.second >= RM_BACKBONE_NEAR_MS) continue;
        auto it = neighbours.find(kv.first);
        if (it == neighbours.end()) continue;
        if (!best || (int32_t)(kv.second - bestAt) > 0) { best = &it->second; bestAt = kv.second; }
    }
    // None known (just started): ask any backbone node in range. Only the
    // automatic first question does that; asking by hand needs one known.
    if (!best && (byHand || askedHistory)) return false;
    NodeAddress to = best ? best->address : NodeAddress{};

    // Payload: [most wanted][count][count x message ID we already have]
    MessagePacket packet = RealMeshPacket::createDataPacket(ownAddress, to, "", PRIORITY_PUBLIC);
    packet.header.messageType = MSG_HISTORY_REQUEST;
    packet.header.maxHops = 1;   // neighbours only
    uint8_t* p = packet.payload;
    size_t count = recentPublicIds.size();
    p[0] = RM_HISTORY_REPLAY_MAX;
    p[1] = (uint8_t)count;
    for (size_t i = 0; i < count; i++) memcpy(p + 2 + 4 * i, &recentPublicIds[count - 1 - i], 4);   // newest first
    packet.header.payloadLength = (uint8_t)(2 + 4 * count);
    originate(packet, false);
    askedHistory = true;
    lastHistoryAskMs = now;
    stats.historyRequests++;
    Serial.printf("[ROUTER] Asking %s for missed public messages\n",
                  best ? best->address.getFullAddress().c_str() : "any backbone node");
    return true;
}

void RealMeshRouter::handleHistoryRequest(const MessagePacket& packet) {
    if (!isBackbone() || packet.header.hopCount != 0 || packet.header.payloadLength < 2) return;
    const uint8_t* p = packet.payload;
    size_t wanted = std::min<size_t>(p[0], RM_HISTORY_REPLAY_MAX);
    size_t count = std::min<size_t>(p[1], (packet.header.payloadLength - 2) / 4);
    uint32_t now = millis();
    uint32_t notBefore = now + RM_RELAY_JITTER_MS + randomBelow(RM_RELAY_JITTER_MS);
    if (isBroadcast(packet)) {
        // Asked of any backbone node: answer in a random slot; another
        // backbone node that answers first makes us drop ours
        MessagePacket sample = packet;
        sample.header.payloadLength = 120;   // a typical replayed message
        notBefore += randomBelow(RM_HISTORY_ANSWER_SLOTS) * relaySlotMs(sample);
    }
    replayHistory(packet.source, p + 2, count, wanted, notBefore);
}

void RealMeshRouter::replayHistory(const NodeAddress& to, const uint8_t* knownIds, size_t knownCount,
                                   size_t wanted, uint32_t notBefore) {
    uint32_t now = millis();
    uint8_t asker = shortId(to);
    if (asker == 0 || history.empty()) return;
    auto answered = historyAnswered.find(asker);
    if (answered != historyAnswered.end() && now - answered->second < RM_HISTORY_ANSWER_GAP_MS) return;

    // Which ones did it miss? Those it doesn't list as heard. When its list
    // is full, it heard everything up to the oldest one listed (as far as
    // we can tell), so only what came after that counts.
    auto isKnown = [&](uint32_t id) {
        for (size_t i = 0; i < knownCount; i++) {
            uint32_t k;
            memcpy(&k, knownIds + 4 * i, 4);
            if (k == id) return true;
        }
        return false;
    };
    size_t from = 0;
    if (knownCount >= RM_HISTORY_KNOWN_IDS) {
        for (size_t h = 0; h < history.size(); h++) {
            if (isKnown(history[h].packet.header.messageId)) { from = h + 1; break; }
        }
    }
    std::vector<size_t> missed;
    for (size_t h = from; h < history.size(); h++) {
        const HistoryItem& item = history[h];
        if (isKnown(item.packet.header.messageId)) continue;
        if (now - item.heardAt > RM_HISTORY_MAX_AGE_MS) continue;
        if (item.packet.source.getFullAddress() == to.getFullAddress()) continue;   // its own
        missed.push_back(h);
    }
    if (missed.size() > wanted) missed.erase(missed.begin(), missed.end() - wanted);   // the newest ones
    if (missed.empty()) return;
    historyAnswered[asker] = now;
    if (historyAnswered.size() > 32) historyAnswered.erase(historyAnswered.begin());

    size_t sent = 0;
    for (size_t h : missed) {
        const HistoryItem& item = history[h];
        MessagePacket replay = item.packet;
        replay.header.routingFlags = (replay.header.routingFlags & (ROUTE_SEGMENT | ROUTE_CHANNEL)) |
                                     ROUTE_DIRECT | ROUTE_HISTORY;
        replay.header.nextHop = asker;
        replay.header.maxHops = replay.header.hopCount + 1;   // nobody relays it
        uint32_t minutes = std::min<uint32_t>((now - item.heardAt) / 60000, 0xFFFF);
        replay.header.pathHistory[0] = (uint8_t)(minutes & 0xFF);
        replay.header.pathHistory[1] = (uint8_t)(minutes >> 8);
        replay.header.pathHistory[2] = 0;
        enqueue(replay, notBefore, true, false);
        sent++;
    }
    stats.historyReplayed += sent;
    Serial.printf("[ROUTER] %u missed public messages for %s\n", (unsigned)sent, to.getFullAddress().c_str());
}

void RealMeshRouter::cancelHistoryReplays(uint8_t asker) {
    for (size_t i = 0; i < txQueue.size();) {
        const MessagePacket& p = txQueue.at((int)i).packet;
        if ((p.header.routingFlags & ROUTE_HISTORY) && p.header.nextHop == asker) {
            txQueue.removeAt((int)i);
        } else {
            i++;
        }
    }
}

void RealMeshRouter::handleHistoryItem(const MessagePacket& packet, int16_t rssi, float snr) {
    // For one node only; nobody else reads, learns from or relays it. A
    // backbone node that was about to answer the same node leaves it.
    if (packet.header.nextHop != shortId(ownAddress)) {
        if (isBackbone()) {
            cancelHistoryReplays(packet.header.nextHop);
            historyAnswered[packet.header.nextHop] = millis();
        }
        return;
    }
    if (packet.header.messageType != MSG_DATA) return;
    if (!isBroadcast(packet) || isOwnPacket(packet)) return;
    // Already heard it the normal way (or from another backbone node)
    if (seenPackets.checkAndRemember(packet.source.uuid.bytes, RM_UUID_LENGTH, packetKey(packet), millis())) return;
    stats.historyReceived++;
    rememberPublic(packet, millis());
    if (packet.header.routingFlags & ROUTE_CHANNEL) {
        handleChannelData(packet, rssi, snr);
    } else {
        handleDataMessage(packet, rssi, snr);
    }
}

// ----------------------------------------------------------------------------
// Hop by hop: a lost hop is sent again at once
// ----------------------------------------------------------------------------

void RealMeshRouter::watchHop(const TxEntry& entry, uint32_t now) {
    const MessagePacket& p = entry.packet;
    if (!(p.header.routingFlags & ROUTE_DIRECT) || p.header.nextHop == 0 || isBroadcast(p)) return;
    // Is the next node the destination itself? Relayed packets carry the
    // destination's name but not always its ID, so ask the route as well.
    static const NodeUUID noId = {};
    bool lastHop = !(p.destination.uuid == noId) && p.header.nextHop == shortId(p.destination);
    if (!lastHop) {
        RoutingEntry* route = findRoute(p.destination);
        lastHop = route && route->hopCount <= 1 && route->nextHopId == p.header.nextHop;
    }
    // At the last hop only a data packet gets an answer (its ACK)
    if (lastHop && p.header.messageType != MSG_DATA) return;
    // The next node won't pass it on: the hop limit ends here
    if (!lastHop && p.header.hopCount + 1 >= p.header.maxHops) return;

    if (hopWatches.size() >= RM_HOP_WATCH_MAX) hopWatches.erase(hopWatches.begin());
    uint32_t airtime = loraAirtimeMs(RealMeshPacket::serializedSize(p), spreadingFactor);
    HopWatch watch;
    watch.packet = p;
    watch.key = entry.key;
    watch.deadline = now + 2 * airtime + RM_RELAY_JITTER_MS + RM_HOP_LISTEN_MARGIN_MS;
    watch.resends = entry.hopResends;
    watch.isRelay = entry.isRelay;
    watch.last = entry.hopResends >= RM_HOP_RESENDS;
    hopWatches.push_back(watch);
}

void RealMeshRouter::noteHopProgress(const MessagePacket& packet) {
    if (hopWatches.empty()) return;
    uint32_t key = packetKey(packet);
    uint32_t ackedId = 0;
    bool isAck = packet.header.messageType == MSG_ACK && packet.header.payloadLength >= sizeof(uint32_t);
    if (isAck) memcpy(&ackedId, packet.payload, sizeof(uint32_t));
    for (size_t i = 0; i < hopWatches.size();) {
        const HopWatch& w = hopWatches[i];
        // The next node relayed it (a copy that went one hop further)...
        bool passedOn = w.key == key && packet.header.hopCount > w.packet.header.hopCount;
        // ...or the destination answered it
        if (!passedOn && isAck && w.packet.header.messageType == MSG_DATA &&
            ackedId == w.packet.header.messageId) {
            passedOn = packet.source.uuid == w.packet.destination.uuid ||
                       packet.source.getFullAddress() == w.packet.destination.getFullAddress();
        }
        if (passedOn) {
            txQueue.cancelHopResend(w.key);
            hopWatches.erase(hopWatches.begin() + i);
        } else {
            i++;
        }
    }
}

void RealMeshRouter::processHopWatches(uint32_t now) {
    for (size_t i = 0; i < hopWatches.size();) {
        if ((int32_t)(now - hopWatches[i].deadline) < 0) {
            i++;
            continue;
        }
        HopWatch w = hopWatches[i];
        hopWatches.erase(hopWatches.begin() + i);
        if (w.last) {
            hopFailed(w, now);
            continue;
        }
        // Heard nothing: send the very same packet again (same key, so nodes
        // that did get it ignore the copy); watched again once it is on air
        enqueue(w.packet, now + randomBelow(RM_RELAY_JITTER_MS), w.isRelay, false, (uint8_t)(w.resends + 1));
    }
}

// ----------------------------------------------------------------------------
// ROUTE_ANNOUNCE: a broken route is reported back to the sender
// ----------------------------------------------------------------------------

void RealMeshRouter::hopFailed(const HopWatch& w, uint32_t now) {
    uint8_t deadHop = w.packet.header.nextHop;
    // Silent through every try? On a lossy link we may simply have missed
    // its relay: if we heard the neighbour at all lately, it is there, and
    // the end-to-end retry is the better judge.
    auto heard = heardFrom.find(deadHop);
    if (heard != heardFrom.end() && now - heard->second < RM_ROUTE_LOST_SILENCE_MS) return;
    if (w.packet.header.messageType != MSG_DATA) return;
    // The destination itself silent: no other way would help, the sender's
    // own retries decide. Only a vanished relay is worth announcing.
    static const NodeUUID noId = {};
    if (!(w.packet.destination.uuid == noId) && deadHop == shortId(w.packet.destination)) return;
    auto nb = neighbours.find(deadHop);
    if (nb != neighbours.end() && addressToKey(nb->second.address) == addressToKey(w.packet.destination)) return;
    // The way to this destination through the silent neighbour is gone
    auto route = routingTable.find(addressToKey(w.packet.destination));
    if (route != routingTable.end() && route->second.isValid && route->second.nextHopId == deadHop) {
        removeRoute(w.packet.destination);
    }
    if (isOwnPacket(w.packet)) {
        // Our own message: retry right away (by flood) instead of waiting
        for (PendingDelivery& p : pendingDeliveries) {
            if (p.packet.header.messageId == w.packet.header.messageId && !p.awaitingTransmit) {
                p.ackDeadline = now;
                p.retryNow = true;
            }
        }
        return;
    }
    if (w.isRelay) sendRouteLost(w.packet, deadHop, now);
}

void RealMeshRouter::sendRouteLost(const MessagePacket& stuck, uint8_t deadHop, uint32_t now) {
    String key = addressToKey(stuck.destination);
    auto it = routeLostSentAt.find(key);
    if (it != routeLostSentAt.end() && now - it->second < RM_ROUTE_LOST_GAP_MS) return;
    if (routeLostSentAt.size() >= 32) routeLostSentAt.clear();
    routeLostSentAt[key] = now;

    MessagePacket notice = RealMeshPacket::createDataPacket(ownAddress, stuck.source, "", PRIORITY_CONTROL);
    notice.header.messageType = MSG_ROUTE_ANNOUNCE;
    uint8_t* p = notice.payload;
    p[0] = ROUTE_ANNOUNCE_LOST;
    p[1] = deadHop;
    memcpy(p + 2, stuck.destination.uuid.bytes, RM_UUID_LENGTH);
    String to = stuck.destination.getFullAddress();
    size_t room = RealMeshPacket::maxPayloadFor(ownAddress, stuck.source) - 2 - RM_UUID_LENGTH;
    size_t n = std::min<size_t>(to.length(), room);
    memcpy(p + 2 + RM_UUID_LENGTH, to.c_str(), n);
    notice.header.payloadLength = 2 + RM_UUID_LENGTH + n;
    prepareRouting(notice);   // back the way the stuck packet came
    seenPackets.checkAndRemember(ownAddress.uuid.bytes, RM_UUID_LENGTH, packetKey(notice), now);
    enqueue(notice, now + randomBelow(RM_RELAY_JITTER_MS), false, false);
    stats.routesLostSent++;
    rememberLostReport(stuck.destination, stuck.source, deadHop, now);
    Serial.printf("[ROUTER] Told %s the way to %s broke here\n",
                  stuck.source.getFullAddress().c_str(), to.c_str());
}

static bool readRouteAnnounce(const MessagePacket& packet, uint8_t kind, NodeAddress& destination) {
    const size_t head = 2 + RM_UUID_LENGTH;
    if (packet.header.payloadLength <= head || packet.header.payloadLength > RM_MAX_PAYLOAD_SIZE) return false;
    if (packet.payload[0] != kind) return false;
    String text((const char*)packet.payload + head, packet.header.payloadLength - head);
    int at = text.indexOf('@');
    if (at <= 0 || at >= (int)text.length() - 1) return false;
    destination.nodeId = text.substring(0, at);
    destination.subdomain = text.substring(at + 1);
    memcpy(destination.uuid.bytes, packet.payload + 2, RM_UUID_LENGTH);
    return true;
}

bool RealMeshRouter::noteRouteLost(const MessagePacket& packet) {
    NodeAddress destination;
    if (!readRouteAnnounce(packet, ROUTE_ANNOUNCE_LOST, destination)) return false;
    // Whoever put this copy on air: the source itself or the last relay
    uint8_t from = packet.header.hopCount == 0 ? shortId(packet.source) : packet.header.pathHistory[0];
    auto it = routingTable.find(addressToKey(destination));
    if (it != routingTable.end() && it->second.isValid && it->second.nextHopId == from) {
        removeRoute(destination);
        stats.routesLostHeard++;
    }
    return true;
}

void RealMeshRouter::handleRouteLost(const MessagePacket& packet) {
    NodeAddress destination;
    if (!readRouteAnnounce(packet, ROUTE_ANNOUNCE_LOST, destination)) return;
    removeRoute(destination);
    bool retried = false;
    uint32_t now = millis();
    for (PendingDelivery& p : pendingDeliveries) {
        if (p.awaitingTransmit || !p.sentViaRoute) continue;
        if (addressToKey(p.packet.destination) != addressToKey(destination)) continue;
        p.ackDeadline = now;
        p.retryNow = true;
        retried = true;
    }
    if (retried) stats.routesLostHeard++;
}

// ----------------------------------------------------------------------------
// ROUTE_ANNOUNCE "back": the way that broke works again
// ----------------------------------------------------------------------------

void RealMeshRouter::rememberLostReport(const NodeAddress& destination, const NodeAddress& source, uint8_t deadHop,
                                        uint32_t now) {
    String d = addressToKey(destination), s = addressToKey(source);
    for (LostReport& r : lostReports) {
        if (addressToKey(r.destination) == d && addressToKey(r.source) == s) {
            r.deadHop = deadHop;
            r.at = now;
            r.asked = false;
            return;
        }
    }
    if (lostReports.size() >= RM_ROUTE_BACK_MAX) lostReports.erase(lostReports.begin());   // the oldest
    lostReports.push_back({ destination, source, deadHop, now, false });
}

void RealMeshRouter::forgetLostReportsBetween(const MessagePacket& packet) {
    // X answering the sender (its ACK passing by): they found each other
    // without us, nothing to tell
    if (packet.header.messageType != MSG_ACK && packet.header.messageType != MSG_DATA) return;
    if (isBroadcast(packet)) return;
    String from = addressToKey(packet.source), to = addressToKey(packet.destination);
    for (size_t i = 0; i < lostReports.size();) {
        if (addressToKey(lostReports[i].destination) == from && addressToKey(lostReports[i].source) == to) {
            lostReports.erase(lostReports.begin() + i);
        } else {
            i++;
        }
    }
}

void RealMeshRouter::processLostReports(uint32_t now) {
    for (size_t i = 0; i < lostReports.size();) {
        LostReport& r = lostReports[i];
        if (now - r.at > RM_ROUTE_BACK_WINDOW_MS) {
            lostReports.erase(lostReports.begin() + i);
            continue;
        }
        // A way to X learned (or refreshed) after the break, not through the
        // sender itself: tell the sender once
        RoutingEntry* route = findRoute(r.destination);
        if (route && (int32_t)(route->lastHeard - r.at) > 0 && route->nextHopId != shortId(r.source) &&
            route->hopCount > 0) {
            sendRouteBack(r, (uint8_t)std::min<uint16_t>(route->hopCount, 255));
            lostReports.erase(lostReports.begin() + i);
            continue;
        }
        // The silent neighbour is back: ask whether X is there too (once)
        auto heard = heardFrom.find(r.deadHop);
        if (!r.asked && heard != heardFrom.end() && (int32_t)(heard->second - r.at) > 0) {
            r.asked = true;
            Serial.printf("[ROUTER] #%02x is back, asking for the way to %s\n", r.deadHop,
                          r.destination.getFullAddress().c_str());
            sendRouteRequest(r.destination);
        }
        i++;
    }
}

void RealMeshRouter::sendRouteBack(const LostReport& report, uint8_t hops) {
    MessagePacket notice = RealMeshPacket::createDataPacket(ownAddress, report.source, "", PRIORITY_CONTROL);
    notice.header.messageType = MSG_ROUTE_ANNOUNCE;
    uint8_t* p = notice.payload;
    p[0] = ROUTE_ANNOUNCE_BACK;
    p[1] = hops;
    memcpy(p + 2, report.destination.uuid.bytes, RM_UUID_LENGTH);
    String to = report.destination.getFullAddress();
    size_t room = RealMeshPacket::maxPayloadFor(ownAddress, report.source) - 2 - RM_UUID_LENGTH;
    size_t n = std::min<size_t>(to.length(), room);
    memcpy(p + 2 + RM_UUID_LENGTH, to.c_str(), n);
    notice.header.payloadLength = 2 + RM_UUID_LENGTH + n;
    originate(notice, false);
    stats.routesBackSent++;
    Serial.printf("[ROUTER] Told %s that %s can be reached through us again (%u hops)\n",
                  report.source.getFullAddress().c_str(), to.c_str(), (unsigned)hops);
}

void RealMeshRouter::learnFromRouteBack(const MessagePacket& packet, int16_t rssi, float snr, bool forUs) {
    NodeAddress target;
    if (!readRouteAnnounce(packet, ROUTE_ANNOUNCE_BACK, target)) return;
    uint8_t hops = packet.payload[1];
    if (hops == 0 || target.getFullAddress() == ownAddress.getFullAddress()) return;
    // X is that many hops beyond the announcing node, which we reach the
    // way this copy came
    uint8_t via = packet.header.hopCount == 0 ? shortId(packet.source) : packet.header.pathHistory[0];
    if (via == 0) return;
    NodeAddress viaAddress;
    auto it = neighbours.find(via);
    if (it != neighbours.end()) viaAddress = it->second.address;
    addRouteVia(target, via, viaAddress, packet.header.hopCount + 1 + hops, rssi, snr);
    if (!forUs) return;
    stats.routesBackHeard++;
    Serial.printf("[ROUTER] %s can be reached again (told by %s)\n", target.getFullAddress().c_str(),
                  packet.source.getFullAddress().c_str());
    if (routeBackCallback) routeBackCallback(target, hops);
}

RealMeshBackboneFilter::Verdict RealMeshRouter::filterVerdict(const MessagePacket& packet) const {
    if (!isBackbone()) return RealMeshBackboneFilter::PASS;
    return backboneFilter.judge(packet, ownAddress.subdomain);
}

void RealMeshRouter::removeQueuedCopies(uint32_t messageId) {
    for (size_t i = 0; i < txQueue.size();) {
        const TxEntry& e = txQueue.at((int)i);
        if (!e.isRelay && e.packet.header.messageType == MSG_DATA && e.packet.header.messageId == messageId) {
            txQueue.removeAt((int)i);
        } else {
            i++;
        }
    }
}

// ----------------------------------------------------------------------------
// Backbone nodes and routes on demand
// ----------------------------------------------------------------------------

void RealMeshRouter::noteBackbone(uint8_t id, uint32_t now) {
    if (id == 0 || id == shortId(ownAddress)) return;
    backboneHeard[id] = now;
    // Back in range of a backbone node after a while (or for the first
    // time): ask it what svet said meanwhile
    if (!isBackbone() && (!heardAnyBackbone || now - lastBackboneMs >= RM_HISTORY_ASK_GAP_MS) &&
        historyAskAt == 0) {
        historyAskAt = now + RM_HISTORY_ASK_DELAY_MS + randomBelow(RM_HISTORY_ASK_DELAY_MS);
        if (historyAskAt == 0) historyAskAt = 1;
    }
    heardAnyBackbone = true;
    lastBackboneMs = now;
}

bool RealMeshRouter::backboneNearby() const {
    uint32_t now = millis();
    for (const auto& kv : backboneHeard) {
        if (now - kv.second < RM_BACKBONE_NEAR_MS) return true;
    }
    return false;
}

std::vector<NodeAddress> RealMeshRouter::getBackboneNeighbours() const {
    std::vector<NodeAddress> list;
    uint32_t now = millis();
    for (const auto& kv : backboneHeard) {
        if (now - kv.second >= RM_BACKBONE_NEAR_MS) continue;
        auto it = neighbours.find(kv.first);
        if (it != neighbours.end()) list.push_back(it->second.address);
    }
    return list;
}

size_t RealMeshRouter::getWaitingForKeyCount() const {
    size_t n = 0;
    for (const auto& w : keyWaits) if (!w.forRoute) n++;
    return n;
}

size_t RealMeshRouter::getWaitingForRouteCount() const {
    size_t n = 0;
    for (const auto& w : keyWaits) if (w.forRoute) n++;
    return n;
}

bool RealMeshRouter::clientSkipsRelay(const MessagePacket& packet) const {
    // DESIGN.md: client nodes save airtime and battery; backbone nodes carry
    // the traffic. Without a backbone nearby a client relays like everyone.
    if (isBackbone() || !backboneNearby()) return false;
    if (packet.header.priority == PRIORITY_EMERGENCY) return false;  // SOS: everyone helps
    if (packet.header.routingFlags & ROUTE_RETRY) return false;     // first try didn't get through
    if (isBroadcast(packet)) return false;                          // public: only delayed (queueRelay)
    switch (packet.header.messageType) {
        case MSG_DATA:
        case MSG_ROUTE_REQUEST:
        case MSG_KEY_REQUEST:
        case MSG_TRACE:
            return true;
        default:
            return false;   // answers and ACKs: rare, and someone waits for them
    }
}

bool RealMeshRouter::requestRoute(const NodeAddress& target) {
    if (!target.isValid() || target.getFullAddress() == ownAddress.getFullAddress()) return false;
    sendRouteRequest(target);
    return true;
}

void RealMeshRouter::sendRouteRequest(const NodeAddress& target) {
    // Addressed to the target itself, flooded; the payload is empty
    MessagePacket packet = RealMeshPacket::createDataPacket(ownAddress, target, "", PRIORITY_DIRECT);
    packet.header.messageType = MSG_ROUTE_REQUEST;
    packet.header.payloadLength = 0;
    stats.routeRequests++;
    originate(packet, false);
}

// Reply payload: [name len][name][sub len][sub][uuid 8][hops from the one answering]
void RealMeshRouter::sendRouteReply(const NodeAddress& requester, const NodeAddress& target, uint8_t hops) {
    MessagePacket packet = RealMeshPacket::createDataPacket(ownAddress, requester, "", PRIORITY_DIRECT);
    packet.header.messageType = MSG_ROUTE_REPLY;
    size_t capacity = RealMeshPacket::maxPayloadFor(ownAddress, requester);
    size_t need = 2 + target.nodeId.length() + target.subdomain.length() + RM_UUID_LENGTH + 1;
    if (need > capacity || target.nodeId.length() > 255 || target.subdomain.length() > 255) return;
    uint8_t* p = packet.payload;
    size_t o = 0;
    p[o++] = (uint8_t)target.nodeId.length();
    memcpy(p + o, target.nodeId.c_str(), target.nodeId.length()); o += target.nodeId.length();
    p[o++] = (uint8_t)target.subdomain.length();
    memcpy(p + o, target.subdomain.c_str(), target.subdomain.length()); o += target.subdomain.length();
    memcpy(p + o, target.uuid.bytes, RM_UUID_LENGTH); o += RM_UUID_LENGTH;
    p[o++] = hops;
    packet.header.payloadLength = (uint8_t)o;
    stats.routeAnswers++;
    originate(packet, false);   // goes back along the way the request came
}

static bool readReplyTarget(const MessagePacket& packet, NodeAddress& target, uint8_t& hops) {
    const uint8_t* p = packet.payload;
    size_t len = packet.header.payloadLength, o = 0;
    if (o >= len) return false;
    size_t n = p[o++];
    if (o + n > len) return false;
    target.nodeId = String((const char*)p + o, n); o += n;
    if (o >= len) return false;
    n = p[o++];
    if (o + n + RM_UUID_LENGTH + 1 > len) return false;
    target.subdomain = String((const char*)p + o, n); o += n;
    memcpy(target.uuid.bytes, p + o, RM_UUID_LENGTH); o += RM_UUID_LENGTH;
    hops = p[o];
    return target.isValid();
}

bool RealMeshRouter::answerRouteRequest(const MessagePacket& packet) {
    if (!isBackbone()) return false;
    if (packet.header.hopCount + 1 >= packet.header.maxHops) return false;
    RoutingEntry* route = findRoute(packet.destination);
    if (!route || millis() - route->lastHeard > RM_ROUTE_PROXY_FRESH_MS) return false;
    // Not back through the node that asked, nor through whoever just passed it to us
    uint8_t from = packet.header.hopCount == 0 ? shortId(packet.source) : packet.header.pathHistory[0];
    if (route->nextHopId == shortId(packet.source) || route->nextHopId == from) return false;
    if (deliveredMessages.checkAndRemember(packet.source.uuid.bytes, RM_UUID_LENGTH,
                                           packet.header.messageId ^ 0x5A5A5A5Au, millis())) {
        return true;   // answered a copy already
    }
    Serial.printf("[ROUTER] Answering for %s (%d hops from here) to %s\n",
                  route->destination.getFullAddress().c_str(), route->hopCount,
                  packet.source.getFullAddress().c_str());
    sendRouteReply(packet.source, route->destination, (uint8_t)std::min<uint16_t>(route->hopCount, 255));
    return true;
}

void RealMeshRouter::learnFromRouteReply(const MessagePacket& packet, int16_t rssi, float snr) {
    NodeAddress target;
    uint8_t hops = 0;
    if (!readReplyTarget(packet, target, hops)) return;
    if (target.getFullAddress() == ownAddress.getFullAddress()) return;

    if (hops > 0) {
        // Someone answered for the target: it is that many hops beyond them,
        // and we reach them the way their reply came
        uint8_t via = packet.header.hopCount == 0 ? shortId(packet.source) : packet.header.pathHistory[0];
        NodeAddress viaAddress;
        auto it = neighbours.find(via);
        if (it != neighbours.end()) viaAddress = it->second.address;
        addRouteVia(target, via, viaAddress, packet.header.hopCount + 1 + hops, rssi, snr);
    }

    if (isPacketForUs(packet) && !isBroadcast(packet)) {
        // Our answer: send what waited for this route
        for (size_t i = 0; i < keyWaits.size(); i++) {
            if (!keyWaits[i].forRoute || keyWaits[i].peer.getFullAddress() != target.getFullAddress()) continue;
            KeyWait wait = keyWaits[i];
            keyWaits.erase(keyWaits.begin() + i);
            for (auto& p : wait.packets) p.destination = target;   // now with its UUID
            Serial.printf("[ROUTER] Way to %s found, sending\n", target.getFullAddress().c_str());
            sendPackets(wait.packets, true);
            break;
        }
    }
}

static String hopName(uint8_t id, const NodeAddress& address) {
    if (address.isValid()) return address.getFullAddress();
    char buf[8];
    snprintf(buf, sizeof(buf), "#%02x", id);
    return String(buf);
}

// ----------------------------------------------------------------------------
// Routing table
// ----------------------------------------------------------------------------

void RealMeshRouter::addRoute(const NodeAddress& destination, const NodeAddress& nextHop, uint8_t hopCount,
                              int16_t rssi, float snr) {
    addRouteVia(destination, shortId(nextHop), nextHop, hopCount, rssi, snr);
}

void RealMeshRouter::addRouteVia(const NodeAddress& destination, uint8_t nextHopId, const NodeAddress& nextHop,
                                 uint8_t hopCount, int16_t rssi, float snr, bool prefer) {
    if (nextHopId == 0 || !destination.isValid() || destination.getFullAddress() == ownAddress.getFullAddress()) {
        return;
    }

    uint32_t now = millis();
    String key = addressToKey(destination);
    auto it = routingTable.find(key);

    if (it == routingTable.end()) {
        // Keep the table bounded: forget the node we heard from longest ago
        if (routingTable.size() >= RM_MAX_KNOWN_NODES) {
            auto oldest = routingTable.begin();
            for (auto i = routingTable.begin(); i != routingTable.end(); ++i) {
                if ((int32_t)(i->second.lastHeard - oldest->second.lastHeard) < 0) oldest = i;
            }
            routingTable.erase(oldest);
        }

        RoutingEntry entry = {};
        entry.destination = destination;
        entry.nextHop = nextHop;
        entry.nextHopId = nextHopId;
        entry.hopCount = hopCount;
        entry.lastHeard = now;
        entry.lastUsed = 0;
        entry.rssi = rssi;
        entry.snr = snr;
        entry.reliability = 100;
        entry.status = NODE_MOBILE;
        entry.isValid = true;
        routingTable[key] = entry;

        Serial.printf("[ROUTER] New node %s via %s (%d hops)\n",
                      destination.getFullAddress().c_str(), hopName(nextHopId, nextHop).c_str(), hopCount);
        if (routeCallback) {
            routeCallback("Route added: " + destination.getFullAddress());
        }
        return;
    }

    RoutingEntry& entry = it->second;
    bool sameNextHop = entry.nextHopId == nextHopId;
    bool better = hopCount < entry.hopCount;
    bool stale = !entry.isValid || isRouteExpired(entry) || entry.reliability < 50;

    entry.lastHeard = now;
    entry.rssi = rssi;
    entry.snr = snr;
    entry.destination.uuid = destination.uuid;

    if (sameNextHop || better || stale || prefer) {
        if (nextHop.isValid() || !sameNextHop) entry.nextHop = nextHop;
        entry.nextHopId = nextHopId;
        entry.hopCount = hopCount;
        entry.isValid = true;
        if (stale) entry.reliability = 100;
    }
}

void RealMeshRouter::removeRoute(const NodeAddress& destination) {
    auto it = routingTable.find(addressToKey(destination));
    if (it == routingTable.end()) return;

    // Keep the node in the list, but don't send through the old path again
    it->second.isValid = false;
    Serial.printf("[ROUTER] Route to %s invalidated\n", destination.getFullAddress().c_str());
    if (routeCallback) {
        routeCallback("Route removed: " + destination.getFullAddress());
    }
}

void RealMeshRouter::updateRouteQuality(const NodeAddress& destination, bool success) {
    auto it = routingTable.find(addressToKey(destination));
    if (it == routingTable.end()) return;

    RoutingEntry& entry = it->second;
    if (success) {
        entry.reliability = std::min(100, entry.reliability + 10);
    } else {
        entry.reliability = std::max(0, entry.reliability - 30);
    }
}

RoutingEntry* RealMeshRouter::findRoute(const NodeAddress& destination) {
    auto it = routingTable.find(addressToKey(destination));
    if (it != routingTable.end() && it->second.isValid && !isRouteExpired(it->second)) {
        return &it->second;
    }
    return nullptr;
}

std::vector<KnownNode> RealMeshRouter::getKnownNodes() const {
    std::vector<KnownNode> nodes;
    for (const auto& pair : routingTable) {
        const RoutingEntry& e = pair.second;
        KnownNode node;
        node.address = e.destination;
        node.hops = (uint8_t)e.hopCount;
        node.rssi = e.rssi;
        node.snr = e.snr;
        node.lastHeardMs = e.lastHeard;
        node.status = (NodeStatus)e.status;
        nodes.push_back(node);
    }
    // Most recently heard first
    std::sort(nodes.begin(), nodes.end(), [](const KnownNode& a, const KnownNode& b) {
        return (int32_t)(a.lastHeardMs - b.lastHeardMs) > 0;
    });
    return nodes;
}

bool RealMeshRouter::isStationaryHub(const NodeAddress& node) const {
    auto it = subdomains.find(node.subdomain);
    if (it == subdomains.end()) return false;
    for (const NodeAddress& hub : it->second.stationaryHubs) {
        if (hub.getFullAddress() == node.getFullAddress()) return true;
    }
    return false;
}

void RealMeshRouter::addStationaryHub(const NodeAddress& hub) {
    if (isStationaryHub(hub)) return;
    SubdomainInfo& info = subdomains[hub.subdomain];
    info.subdomainName = hub.subdomain;
    info.stationaryHubs.push_back(hub);
    info.lastUpdated = millis();
    Serial.printf("[ROUTER] Stationary hub %s for %s\n", hub.getFullAddress().c_str(), hub.subdomain.c_str());
}

void RealMeshRouter::cleanupRoutingTable(uint32_t now) {
    // Forget nodes not heard from for a long time; neighbours likewise
    const uint32_t forgetAfter = 24UL * 3600UL * 1000UL;
    for (auto it = routingTable.begin(); it != routingTable.end();) {
        if (now - it->second.lastHeard > forgetAfter) {
            it = routingTable.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = neighbours.begin(); it != neighbours.end();) {
        if (now - it->second.lastHeard > forgetAfter) {
            it = neighbours.erase(it);
        } else {
            ++it;
        }
    }
}

bool RealMeshRouter::isRouteExpired(const RoutingEntry& entry) const {
    // A path not confirmed by any traffic for a while is probably gone
    // (people move). Fixed infrastructure changes less often.
    uint32_t expireTime = (ownStatus == NODE_STATIONARY) ? 6UL * 3600UL * 1000UL : 3600UL * 1000UL;
    return (millis() - entry.lastHeard) > expireTime;
}

// ----------------------------------------------------------------------------
// Status
// ----------------------------------------------------------------------------

NetworkStats RealMeshRouter::getNetworkStats() const {
    NetworkStats s = stats;
    uint32_t now = millis();
    s.routingTableSize = routingTable.size();
    s.heldMessages = held.size();
    s.airtimeUsedMs = dutyCycle.usedMs(now);
    s.networkLoad = dutyCycle.loadPercent(now);
    return s;
}

void RealMeshRouter::setOwnStatus(NodeStatus status) {
    if (ownStatus == status) return;
    Serial.printf("[ROUTER] Node status changed: %d -> %d\n", ownStatus, status);
    ownStatus = status;
    if (status == NODE_STATIONARY) {
        addStationaryHub(ownAddress);
    }
    // Neighbours should know we're now a (non-)stationary node
    sendAnnounce();
}

void RealMeshRouter::setCallbacks(OnSendPacket sendCallback, OnMessageForUs messageCallback, OnRouteUpdate routeCallback) {
    this->sendCallback = sendCallback;
    this->messageCallback = messageCallback;
    this->routeCallback = routeCallback;
}

// ----------------------------------------------------------------------------
// Utilities
// ----------------------------------------------------------------------------

uint32_t RealMeshRouter::packetKey(const MessagePacket& packet) {
    // A retry keeps its message ID but gets a new sequence number, so relays
    // treat it as a new copy while the receiver still shows it only once
    return packet.header.messageId ^ ((uint32_t)packet.header.sequenceNumber * 0x9E3779B1u);
}

uint32_t RealMeshRouter::randomBelow(uint32_t upperBound) {
    if (upperBound == 0) return 0;
    if (randomSource) return randomSource(upperBound) % upperBound;
    return (uint32_t)random((long)upperBound);
}

String RealMeshRouter::addressToKey(const NodeAddress& address) const {
    return address.getFullAddress();
}

bool RealMeshRouter::isValidPacket(const MessagePacket& packet) const {
    return packet.source.isValid() &&
           packet.header.protocolVersion == RM_PROTOCOL_VERSION &&
           packet.header.payloadLength <= RM_MAX_PAYLOAD_SIZE;
}

bool RealMeshRouter::isPacketForUs(const MessagePacket& packet) const {
    if (packet.destination.getFullAddress() == ownAddress.getFullAddress()) return true;
    // Whole network
    if (packet.destination.nodeId.isEmpty() && packet.destination.subdomain.isEmpty()) return true;
    // Our subdomain
    if (packet.destination.nodeId.isEmpty() && packet.destination.subdomain == ownAddress.subdomain) return true;
    return false;
}

bool RealMeshRouter::isBroadcast(const MessagePacket& packet) const {
    // Empty node ID = whole network ("svet") or a whole subdomain
    return packet.destination.nodeId.isEmpty();
}

bool RealMeshRouter::isOwnPacket(const MessagePacket& packet) const {
    return packet.source.uuid == ownAddress.uuid;
}

void RealMeshRouter::addToPathHistory(MessagePacket& packet) const {
    for (int i = RM_PATH_HISTORY_SIZE - 1; i > 0; i--) {
        packet.header.pathHistory[i] = packet.header.pathHistory[i - 1];
    }
    packet.header.pathHistory[0] = shortId(ownAddress);
}

bool RealMeshRouter::isInPathHistory(const MessagePacket& packet, const NodeAddress& address) const {
    uint8_t id = shortId(address);
    for (int i = 0; i < RM_PATH_HISTORY_SIZE; i++) {
        if (packet.header.pathHistory[i] == id) return true;
    }
    return false;
}

// ----------------------------------------------------------------------------
// Debugging
// ----------------------------------------------------------------------------

void RealMeshRouter::printRoutingTable() {
    Serial.printf("[ROUTER] Known nodes (%d):\n", (int)routingTable.size());
    uint32_t now = millis();
    for (const auto& pair : routingTable) {
        const RoutingEntry& e = pair.second;
        Serial.printf("  %s via %s, %d hops, %d dBm, %.1f dB SNR, %us ago%s\n",
                      e.destination.getFullAddress().c_str(),
                      hopName(e.nextHopId, e.nextHop).c_str(),
                      e.hopCount, e.rssi, e.snr,
                      (unsigned)((now - e.lastHeard) / 1000),
                      e.isValid ? "" : " (route invalid)");
    }
}

void RealMeshRouter::printSubdomainInfo() {
    Serial.printf("[ROUTER] Subdomains (%d):\n", (int)subdomains.size());
    for (const auto& pair : subdomains) {
        Serial.printf("  %s: %d hubs%s\n", pair.second.subdomainName.c_str(),
                      (int)pair.second.stationaryHubs.size(), pair.second.isLocal ? " (local)" : "");
    }
}

void RealMeshRouter::printNetworkStats() {
    NetworkStats s = getNetworkStats();
    Serial.println("=== NETWORK STATISTICS ===");
    Serial.printf("Sent: %u, received: %u, forwarded: %u, dropped: %u\n",
                  s.messagesSent, s.messagesReceived, s.messagesForwarded, s.messagesDropped);
    Serial.printf("Relays skipped: %u, delivered: %u, failed: %u\n",
                  s.relaysCancelled, s.messagesDelivered, s.messagesFailed);
    Serial.printf("Hop resends: %u, tries never sent: %u\n", s.hopResends, s.unsentTries);
    Serial.printf("Broken routes reported: %u, notices acted on: %u, priorities lowered: %u\n", s.routesLostSent, s.routesLostHeard, s.prioritiesCapped);
    Serial.printf("Routes back: told %u, heard %u\n", s.routesBackSent, s.routesBackHeard);
    if (s.filteredSenders || s.filteredTypes) {
        Serial.printf("Filtered: blocked senders %u, types %u\n", s.filteredSenders, s.filteredTypes);
    }
    Serial.printf("Known nodes: %u, queue: %d, pending ACKs: %d\n",
                  s.routingTableSize, (int)txQueue.size(), (int)pendingDeliveries.size());
    Serial.printf("Airtime last hour: %u ms (%u%% of budget)\n", s.airtimeUsedMs, s.networkLoad);
    Serial.printf("Average RSSI: %.1f dBm\n", s.avgRSSI);
}

// ----------------------------------------------------------------------------
// Telemetry heard in announces
// ----------------------------------------------------------------------------

void RealMeshRouter::rememberTelemetry(const NodeAddress& node, const NodeTelemetry& telemetry) {
    uint32_t now = millis();
    String key = node.getFullAddress();
    for (auto& h : heardTelemetry) {
        if (h.address.getFullAddress() == key) {
            h.address = node;
            h.telemetry = telemetry;
            h.heardMs = now;
            return;
        }
    }
    if (heardTelemetry.size() >= RM_TELEMETRY_MAX_NODES) {
        // Forget the one heard longest ago
        size_t oldest = 0;
        for (size_t i = 1; i < heardTelemetry.size(); i++) {
            if ((int32_t)(heardTelemetry[i].heardMs - heardTelemetry[oldest].heardMs) < 0) oldest = i;
        }
        heardTelemetry.erase(heardTelemetry.begin() + oldest);
    }
    heardTelemetry.push_back({node, telemetry, now});
}

bool RealMeshRouter::getTelemetry(const NodeAddress& node, NodeTelemetry& out, uint32_t& heardMs) const {
    String key = node.getFullAddress();
    for (const auto& h : heardTelemetry) {
        if (h.address.getFullAddress() == key) {
            out = h.telemetry;
            heardMs = h.heardMs;
            return true;
        }
    }
    return false;
}

// ----------------------------------------------------------------------------
// Time for a node that asks (0.13.0)
// ----------------------------------------------------------------------------

void RealMeshRouter::considerTimeAnswer(const MessagePacket& packet) {
    if (!timeSource || timeAnswerPending) return;
    if (packet.header.hopCount != 0) return;   // only a node that hears us directly
    uint32_t utc = 0;
    uint8_t stratum = 0;
    if (!timeSource(utc, stratum) || stratum > RM_TIME_ANSWER_MAX_STRATUM) return;
    // Backbone nodes answer; a client only with a time straight from a phone
    if (!isBackbone() && stratum > 1) return;
    uint32_t now = millis();
    if (lastAnnounce != 0 && now - lastAnnounce < RM_TIME_ANSWER_GAP_MS) return;
    uint32_t spread = randomBelow(RM_TIME_ANSWER_SPREAD_MS);
    timeAnswerAt = now + RM_TIME_ANSWER_DELAY_MS + spread;
    timeAnswerPending = true;
}

void RealMeshRouter::processTimeAnswer(uint32_t now) {
    if (!timeAnswerPending || (int32_t)(now - timeAnswerAt) < 0) return;
    timeAnswerPending = false;
    if (lastAnnounce != 0 && now - lastAnnounce < RM_TIME_ANSWER_GAP_MS) return;
    timeAnswers++;
    sendAnnounce();
}

// ----------------------------------------------------------------------------
// "Who hears me?"
// ----------------------------------------------------------------------------

// Reply payload: [probe ID 4][RSSI int16 LE][SNR x4 int8][status]
static const size_t PROBE_REPLY_SIZE = 8;

uint32_t RealMeshRouter::probeSlotMs() const {
    // One answer on air plus a guard; the answer is a small one-hop packet
    MessagePacket sample = RealMeshPacket::createDataPacket(ownAddress, ownAddress, "", PRIORITY_CONTROL);
    sample.header.payloadLength = PROBE_REPLY_SIZE;
    return loraAirtimeMs(RealMeshPacket::serializedSize(sample), spreadingFactor) + RM_RELAY_SLOT_GUARD_MS;
}

uint32_t RealMeshRouter::probeRoundMs(uint8_t slots) const {
    // Every slot, plus room for an answer delayed by a busy channel
    return (slots + 2) * probeSlotMs() + RM_RELAY_JITTER_MS;
}

uint32_t RealMeshRouter::probeWindowMs() const {
    return RM_PROBE_ROUNDS * (probeRoundMs(RM_PROBE_MAX_SLOTS) + loraAirtimeMs(64, spreadingFactor));
}

// Neighbours heard in the last hour that have not answered yet
size_t RealMeshRouter::probeUnansweredNeighbours(uint32_t now) const {
    size_t n = 0;
    for (const auto& kv : neighbours) {
        if (now - kv.second.lastHeard > 3600000UL) continue;
        bool answered = false;
        for (const auto& r : probeResults) if (shortId(r.address) == kv.first) answered = true;
        if (!answered) n++;
    }
    return n;
}

bool RealMeshRouter::probeNeighbours() {
    uint32_t now = millis();
    if (probeActive) return false;
    if (probedOnce && now - lastProbeMs < RM_PROBE_MIN_GAP_MS) return false;
    probeActive = true;
    probedOnce = true;
    lastProbeMs = now;
    probeRound = 0;
    probeRoundIds.clear();
    probeResults.clear();
    sendProbeRound();
    Serial.println("[ROUTER] Asking who hears us");
    return true;
}

// Question payload: [slots][round][count][short IDs already heard...]
void RealMeshRouter::sendProbeRound() {
    uint32_t now = millis();
    // About two slots per node we expect to answer: fewer collisions
    // without making a quiet neighbourhood wait
    size_t known = probeUnansweredNeighbours(now);
    uint8_t slots;
    if (probeRound == 0 && known < 3) {
        // We hardly know who is around (just started?): a long first round
        // costs less than answers lost to collisions
        slots = RM_PROBE_MAX_SLOTS;
    } else {
        size_t expected = std::max<size_t>(known, 2);
        slots = (uint8_t)std::max<size_t>(RM_PROBE_MIN_SLOTS, std::min<size_t>(RM_PROBE_MAX_SLOTS, expected * 2));
    }
    if (probeRound > 0 && probeResults.size() - probeHeardBefore >= 2) {
        // A round that still found nodes: there may be more we didn't know
        // of, and answers that collided. Don't shrink.
        slots = std::max<uint8_t>(slots, probeSlots);
    }
    probeSlots = slots;
    probeHeardBefore = probeResults.size();

    NodeAddress everyone;   // empty name and subdomain: the whole network
    MessagePacket packet = RealMeshPacket::createDataPacket(ownAddress, everyone, "", PRIORITY_CONTROL);
    packet.header.messageType = MSG_PROBE;
    packet.header.maxHops = 1;   // neighbours only
    packet.payload[0] = probeSlots;
    packet.payload[1] = probeRound;
    size_t count = std::min<size_t>(probeResults.size(), RM_MAX_PAYLOAD_SIZE - 3);
    packet.payload[2] = (uint8_t)count;
    for (size_t i = 0; i < count; i++) packet.payload[3 + i] = shortId(probeResults[i].address);
    packet.header.payloadLength = 3 + count;
    originate(packet, false);

    probeId = packet.header.messageId;
    probeRoundIds.push_back(probeId);
    // Until it is on air (onTransmitted moves this): the queue may hold it
    probeDeadline = now + probeRoundMs(probeSlots) + RM_MESSAGE_MAX_AGE;
}

void RealMeshRouter::handleProbe(const MessagePacket& packet, int16_t rssi, float snr) {
    if (packet.header.hopCount != 0) return;   // only the asker's own copy counts
    uint32_t now = millis();
    uint8_t asker = shortId(packet.source);
    uint8_t slots = packet.header.payloadLength >= 1 ? packet.payload[0] : RM_PROBE_MIN_SLOTS;
    uint8_t round = packet.header.payloadLength >= 2 ? packet.payload[1] : 0;
    if (packet.header.payloadLength >= 3) {
        // Already heard: stay quiet
        size_t count = std::min<size_t>(packet.payload[2], packet.header.payloadLength - 3);
        for (size_t i = 0; i < count; i++) if (packet.payload[3 + i] == shortId(ownAddress)) return;
    }
    auto it = probeAnswered.find(asker);
    if (round == 0 && it != probeAnswered.end() && now - it->second < RM_PROBE_ANSWER_GAP_MS) return;
    if (round >= RM_PROBE_ROUNDS) return;
    if (probeAnswered.size() >= 32) probeAnswered.clear();
    probeAnswered[asker] = now;

    MessagePacket reply = RealMeshPacket::createDataPacket(ownAddress, packet.source, "", PRIORITY_CONTROL);
    reply.header.messageType = MSG_PROBE_REPLY;
    reply.header.maxHops = 1;
    reply.header.routingFlags = ROUTE_DIRECT;
    reply.header.nextHop = asker;
    reply.header.hopCount = 0;
    memset(reply.header.pathHistory, 0, RM_PATH_HISTORY_SIZE);
    addToPathHistory(reply);
    memcpy(reply.payload, &packet.header.messageId, 4);
    int16_t r = rssi;
    reply.payload[4] = (uint8_t)(r & 0xFF);
    reply.payload[5] = (uint8_t)((r >> 8) & 0xFF);
    float s4 = std::max(-128.0f, std::min(127.0f, snr * 4.0f));
    reply.payload[6] = (uint8_t)(int8_t)(s4 < 0 ? s4 - 0.5f : s4 + 0.5f);
    reply.payload[7] = (uint8_t)ownStatus;
    reply.header.payloadLength = PROBE_REPLY_SIZE;

    if (slots == 0 || slots > 32) slots = RM_PROBE_MIN_SLOTS;
    uint32_t delay = randomBelow(slots) * probeSlotMs() + randomBelow(RM_RELAY_SLOT_JITTER_MS);
    seenPackets.checkAndRemember(ownAddress.uuid.bytes, RM_UUID_LENGTH, packetKey(reply), now);
    enqueue(reply, now + delay, false, false);
}

void RealMeshRouter::handleProbeReply(const MessagePacket& packet, int16_t rssi, float snr) {
    if (!probeActive || packet.header.hopCount != 0 || packet.header.payloadLength < PROBE_REPLY_SIZE) return;
    uint32_t id;
    memcpy(&id, packet.payload, 4);
    if (std::find(probeRoundIds.begin(), probeRoundIds.end(), id) == probeRoundIds.end()) return;
    for (const auto& r : probeResults) {
        if (r.address.uuid == packet.source.uuid) return;
    }
    ProbeResult result;
    result.address = packet.source;
    result.theirRssi = (int16_t)(packet.payload[4] | (packet.payload[5] << 8));
    result.theirSnr = (int8_t)packet.payload[6] / 4.0f;
    result.ourRssi = rssi;
    result.ourSnr = snr;
    result.backbone = packet.payload[7] == NODE_STATIONARY;
    probeResults.push_back(result);
}

void RealMeshRouter::processProbe(uint32_t now) {
    if (!probeActive || (int32_t)(now - probeDeadline) < 0) return;
    // Always a second round: answers that collided are lost without a
    // trace. After that, more rounds while they still find someone or a
    // neighbour we know hasn't answered.
    size_t newAnswers = probeResults.size() - probeHeardBefore;
    bool more = probeRound == 0 || newAnswers > 0 || probeUnansweredNeighbours(now) > 0;
    if (probeRound + 1 < RM_PROBE_ROUNDS && more) {
        probeRound++;
        sendProbeRound();
        return;
    }
    probeActive = false;
    // Strongest first
    std::sort(probeResults.begin(), probeResults.end(), [](const ProbeResult& a, const ProbeResult& b) {
        return a.theirSnr + a.ourSnr > b.theirSnr + b.ourSnr;
    });
    Serial.printf("[ROUTER] %u neighbours hear us\n", (unsigned)probeResults.size());
    if (probeCallback) probeCallback(probeResults);
}

// ----------------------------------------------------------------------------
// Names
// ----------------------------------------------------------------------------

// Payload: [newcomer UUID 8][holder UUID 8][holder last heard, minutes ago, uint16 LE]
//          [minutes the sender has used the name, uint16 LE; 0xFFFF from a backbone node]
static const size_t NAME_CONFLICT_SIZE = 2 * RM_UUID_LENGTH + 4;
static const uint16_t NAME_USE_UNKNOWN = 0xFFFF;

bool RealMeshRouter::checkName(const MessagePacket& packet, uint32_t now) {
    const NodeAddress& sender = packet.source;
    if (RealMeshNameRegistry::isZero(sender.uuid)) return true;
    // Notices themselves don't count (a holder's notice carries its name)
    if (packet.header.messageType == MSG_NAME_CONFLICT) return true;

    if (sender.getFullAddress() == ownAddress.getFullAddress()) {
        // Our own name, another UUID (our own packets were filtered out
        // before): the active node keeps its name. Once told that we are
        // the newcomer, we stop claiming it.
        if (!nameTaken) sendNameConflict(packet, ownAddress.uuid, 0, now);
        return false;
    }
    if (!isBackbone()) return true;
    RealMeshNameRegistry::Entry holder;
    RealMeshNameRegistry::Verdict verdict = names.check(sender, now, &holder);
    if (verdict == RealMeshNameRegistry::NAME_TAKEN_OVER) {
        Serial.printf("[ROUTER] %s now belongs to a new node (old one silent over 72 h)\n",
                      sender.getFullAddress().c_str());
        removeRoute(sender);
        return true;
    }
    if (verdict != RealMeshNameRegistry::NAME_TAKEN) return true;
    sendNameConflict(packet, holder.uuid, now - holder.lastHeard, now);
    return false;
}

void RealMeshRouter::sendNameConflict(const MessagePacket& offending, const NodeUUID& holder,
                                      uint32_t holderAgeMs, uint32_t now) {
    String key = offending.source.uuid.toString();
    auto it = nameNoticeSent.find(key);
    if (it != nameNoticeSent.end() && now - it->second < RM_NAME_NOTICE_GAP_MS) return;
    if (nameNoticeSent.size() >= 16) nameNoticeSent.clear();
    nameNoticeSent[key] = now;

    MessagePacket notice = RealMeshPacket::createDataPacket(ownAddress, offending.source, "", PRIORITY_CONTROL);
    notice.header.messageType = MSG_NAME_CONFLICT;
    // As far as the newcomer's packet came, and one hop more
    notice.header.maxHops = std::min<uint8_t>(RM_MAX_HOP_COUNT, offending.header.hopCount + 2);
    memcpy(notice.payload, offending.source.uuid.bytes, RM_UUID_LENGTH);
    memcpy(notice.payload + RM_UUID_LENGTH, holder.bytes, RM_UUID_LENGTH);
    uint32_t minutes = std::min<uint32_t>(holderAgeMs / 60000UL, 0xFFFF);
    notice.payload[2 * RM_UUID_LENGTH] = minutes & 0xFF;
    notice.payload[2 * RM_UUID_LENGTH + 1] = (minutes >> 8) & 0xFF;
    uint32_t using_ = (ownAddress.uuid == holder) ? std::min<uint32_t>((now - startedAt) / 60000UL, 0xFFFE)
                                                  : NAME_USE_UNKNOWN;
    notice.payload[2 * RM_UUID_LENGTH + 2] = using_ & 0xFF;
    notice.payload[2 * RM_UUID_LENGTH + 3] = (using_ >> 8) & 0xFF;
    notice.header.payloadLength = NAME_CONFLICT_SIZE;

    // Flooded: a route to this name leads to the node that holds it
    notice.header.hopCount = 0;
    memset(notice.header.pathHistory, 0, RM_PATH_HISTORY_SIZE);
    addToPathHistory(notice);
    notice.header.routingFlags = ROUTE_FLOOD;
    notice.header.nextHop = 0;
    seenPackets.checkAndRemember(ownAddress.uuid.bytes, RM_UUID_LENGTH, packetKey(notice), now);
    enqueue(notice, now + randomBelow(RM_RELAY_JITTER_MS), false, false);
    stats.nameConflicts++;
    Serial.printf("[ROUTER] Told a new node that %s is taken\n", offending.source.getFullAddress().c_str());
}

bool RealMeshRouter::handleNameConflict(const MessagePacket& packet) {
    if (packet.header.payloadLength < NAME_CONFLICT_SIZE) return false;
    if (memcmp(packet.payload, ownAddress.uuid.bytes, RM_UUID_LENGTH) != 0) return false;   // another node with our name
    NodeUUID holder;
    memcpy(holder.bytes, packet.payload + RM_UUID_LENGTH, RM_UUID_LENGTH);
    if (holder == ownAddress.uuid) return true;
    uint32_t minutes = packet.payload[2 * RM_UUID_LENGTH] | (packet.payload[2 * RM_UUID_LENGTH + 1] << 8);
    uint16_t theirUse = packet.payload[2 * RM_UUID_LENGTH + 2] | (packet.payload[2 * RM_UUID_LENGTH + 3] << 8);
    if (theirUse != NAME_USE_UNKNOWN) {
        // The holder itself says so. Two nodes that both used the name for
        // a while (they were far apart, then met): the one that has used
        // it longer keeps it; a tie goes to the lower UUID.
        uint32_t ourUse = (millis() - startedAt) / 60000UL;
        if (ourUse > theirUse ||
            (ourUse == theirUse && memcmp(ownAddress.uuid.bytes, holder.bytes, RM_UUID_LENGTH) < 0)) {
            return true;
        }
    }
    if (nameTaken) return true;   // already told
    nameTaken = true;
    Serial.printf("[ROUTER] Our name %s is taken (by %s)\n", ownAddress.getFullAddress().c_str(),
                  packet.source.getFullAddress().c_str());
    if (nameConflictCallback) nameConflictCallback(holder, minutes, packet.source);
    return true;
}

// ----------------------------------------------------------------------------
// Static routes
// ----------------------------------------------------------------------------

uint8_t RealMeshRouter::staticNextHop(const NodeAddress& destination, const MessagePacket* passing) const {
    if (!staticRoutes || staticRoutes->size() == 0) return 0;
    String via = staticRoutes->lookup(destination);
    if (via.isEmpty()) return 0;
    String own = ownAddress.getFullAddress();
    own.toLowerCase();
    if (via == own) return 0;   // we are the way: no static hop from here
    for (const auto& kv : neighbours) {
        String name = kv.second.address.getFullAddress();
        name.toLowerCase();
        if (name != via) continue;
        uint8_t id = kv.first;
        if (passing && isInPathHistory(*passing, kv.second.address)) return 0;   // would go back
        return id;
    }
    return 0;   // never heard it: we don't know its short ID
}
