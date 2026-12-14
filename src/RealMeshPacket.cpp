#include "RealMeshPacket.h"
#include "RealMeshConfig.h"
#include <ArduinoJson.h>
#include <vector>
#include <algorithm>

// ============================================================================
// Message Packet Implementation
// ============================================================================

// One sequence counter for every packet type this node creates. Separate
// counters per type made data, ACK and heartbeat packets created in the same
// second get identical message IDs, which breaks duplicate detection.
static uint16_t sequenceCounter = 0;
static uint32_t messageIdSeed = 0;

static uint16_t nextSequenceNumber() {
    return ++sequenceCounter;
}

// 32-bit mixer (murmur3 finalizer): spreads small input changes over all bits
static uint32_t mix32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x85ebca6bu;
    x ^= x >> 13;
    x *= 0xc2b2ae35u;
    x ^= x >> 16;
    return x;
}

void RealMeshPacket::seedMessageIds(uint32_t seed) {
    messageIdSeed = seed;
    sequenceCounter = (uint16_t)(seed >> 16);
}

// Wire format, protocol 3 (18 fixed bytes, was 23):
//   [0] version  [1..4] messageId  [5..6] sequence  [7] type  [8] priority
//   [9] flags  [10] hopCount<<4 | maxHops  [11] payloadLength  [12] nextHop
//   [13..15] pathHistory  then source (len+name, len+subdomain, 8-byte UUID),
//   destination (len+name, len+subdomain, no UUID), payload, CRC-16 of all
//   bytes before it. The timestamp no longer travels: it only fed the ID.
static void putU16(std::vector<uint8_t>& b, uint16_t v) { b.push_back(v & 0xFF); b.push_back(v >> 8); }
static void putU32(std::vector<uint8_t>& b, uint32_t v) { for (int i = 0; i < 4; i++) b.push_back((v >> (8 * i)) & 0xFF); }
static uint16_t getU16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t getU32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

uint16_t RealMeshPacket::crc16(const uint8_t* data, size_t length) {
    // CRC-16/CCITT-FALSE
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < length; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

std::vector<uint8_t> RealMeshPacket::serialize(const MessagePacket& packet) {
    std::vector<uint8_t> buffer;
    buffer.reserve(RM_MAX_PACKET_SIZE);
    const MessageHeader& h = packet.header;

    buffer.push_back(h.protocolVersion);
    putU32(buffer, h.messageId);
    putU16(buffer, h.sequenceNumber);
    buffer.push_back(h.messageType);
    buffer.push_back(h.priority);
    buffer.push_back(h.routingFlags);
    buffer.push_back((uint8_t)((std::min<uint8_t>(h.hopCount, 15) << 4) | std::min<uint8_t>(h.maxHops, 15)));
    buffer.push_back(h.payloadLength);
    buffer.push_back(h.nextHop);
    buffer.insert(buffer.end(), h.pathHistory, h.pathHistory + RM_PATH_HISTORY_SIZE);

    serializeNodeAddress(buffer, packet.source);
    serializeString(buffer, packet.destination.nodeId);
    serializeString(buffer, packet.destination.subdomain);

    buffer.insert(buffer.end(), packet.payload, packet.payload + h.payloadLength);

    // The checksum covers everything relays may change (hops, nextHop,
    // path), so it is computed here, on what is actually sent
    putU16(buffer, crc16(buffer.data(), buffer.size()));
    return buffer;
}

bool RealMeshPacket::deserialize(const std::vector<uint8_t>& data, MessagePacket& packet) {
    if (data.size() < RM_HEADER_SIZE) {
        return false;
    }
    size_t bodyLength = data.size() - 2;
    uint16_t sent = getU16(data.data() + bodyLength);
    if (crc16(data.data(), bodyLength) != sent) {
        return false;
    }

    const uint8_t* ptr = data.data();
    MessageHeader& h = packet.header;
    h = {};
    h.protocolVersion = ptr[0];
    h.messageId = getU32(ptr + 1);
    h.sequenceNumber = getU16(ptr + 5);
    h.messageType = ptr[7];
    h.priority = ptr[8];
    h.routingFlags = ptr[9];
    h.hopCount = ptr[10] >> 4;
    h.maxHops = ptr[10] & 0x0F;
    h.payloadLength = ptr[11];
    h.nextHop = ptr[12];
    memcpy(h.pathHistory, ptr + 13, RM_PATH_HISTORY_SIZE);
    h.checksum = sent;
    h.timestamp = millis() / 1000; // receive time; the sender's time isn't sent

    // Reject payloads that don't fit our buffer (payloadLength is untrusted
    // radio input; without this check memcpy below can overflow packet.payload)
    if (h.payloadLength > RM_MAX_PAYLOAD_SIZE) {
        return false;
    }

    ptr += RM_HEADER_SIZE - 2;
    size_t remaining = bodyLength - (RM_HEADER_SIZE - 2);

    if (!deserializeNodeAddress(ptr, remaining, packet.source)) {
        return false;
    }
    packet.destination = NodeAddress{};
    if (!deserializeString(ptr, remaining, packet.destination.nodeId) ||
        !deserializeString(ptr, remaining, packet.destination.subdomain)) {
        return false;
    }

    if (remaining != h.payloadLength) {
        return false;
    }
    memcpy(packet.payload, ptr, h.payloadLength);
    return true;
}

uint32_t RealMeshPacket::generateMessageId(const NodeAddress& source, uint32_t timestamp, uint16_t sequence) {
    // Unique per source: duplicate detection keys on (source UUID, message ID),
    // so the ID only has to differ between this node's own messages. The boot
    // seed keeps IDs from repeating after a restart.
    uint32_t id = messageIdSeed;
    for (int i = 0; i < RM_UUID_LENGTH; i++) {
        id = mix32(id ^ source.uuid.bytes[i]);
    }
    id = mix32(id ^ timestamp);
    id = mix32(id ^ sequence);
    return id == 0 ? 1 : id;
}

size_t RealMeshPacket::serializedSize(const MessagePacket& packet) {
    auto nameSize = [](const NodeAddress& a) {
        return 1 + std::min((size_t)a.nodeId.length(), (size_t)255) +
               1 + std::min((size_t)a.subdomain.length(), (size_t)255);
    };
    return RM_HEADER_SIZE + nameSize(packet.source) + RM_UUID_LENGTH +
           nameSize(packet.destination) + packet.header.payloadLength;
}

size_t RealMeshPacket::maxPayloadFor(const NodeAddress& source, const NodeAddress& destination) {
    MessagePacket probe = {};
    probe.source = source;
    probe.destination = destination;
    probe.header.payloadLength = 0;
    size_t overhead = serializedSize(probe);
    if (overhead >= RM_MAX_PACKET_SIZE) return 0;
    return std::min((size_t)(RM_MAX_PACKET_SIZE - overhead), (size_t)RM_MAX_PAYLOAD_SIZE);
}

MessagePacket RealMeshPacket::createDataPacket(
    const NodeAddress& source,
    const NodeAddress& destination,  
    const String& message,
    MessagePriority priority,
    bool encrypted
) {
    MessagePacket packet = {};
    
    // Fill header
    packet.header.protocolVersion = RM_PROTOCOL_VERSION;
    packet.header.messageType = MSG_DATA;
    packet.header.priority = priority;
    packet.header.routingFlags = ROUTE_DIRECT;
    if (encrypted) packet.header.routingFlags |= ROUTE_ENCRYPTED;
    packet.header.hopCount = 0;
    packet.header.maxHops = RM_MAX_HOP_COUNT;
    packet.header.timestamp = millis() / 1000; // Unix timestamp
    packet.header.sequenceNumber = nextSequenceNumber();
    packet.header.messageId = generateMessageId(source, packet.header.timestamp, packet.header.sequenceNumber);
    
    // Copy message to payload (callers check length first; this only
    // guarantees the packet never grows past one radio frame)
    size_t messageLen = std::min((size_t)message.length(), maxPayloadFor(source, destination));
    memcpy(packet.payload, message.c_str(), messageLen);
    packet.header.payloadLength = messageLen;
    
    // Clear path history
    memset(packet.header.pathHistory, 0, RM_PATH_HISTORY_SIZE);
    
    // Set addresses
    packet.source = source;
    packet.destination = destination;
    
    
    return packet;
}

MessagePacket RealMeshPacket::createHeartbeatPacket(const NodeAddress& source, const HeartbeatData& heartbeat) {
    MessagePacket packet = {};
    
    // Fill header
    packet.header.protocolVersion = RM_PROTOCOL_VERSION;
    packet.header.messageType = MSG_HEARTBEAT;
    packet.header.priority = PRIORITY_CONTROL;
    packet.header.routingFlags = ROUTE_FLOOD; // Announces are always flooded
    packet.header.hopCount = 0;
    packet.header.maxHops = RM_ANNOUNCE_MAX_HOPS; // ...but only nearby
    packet.header.timestamp = millis() / 1000;
    packet.header.sequenceNumber = nextSequenceNumber();
    packet.header.messageId = generateMessageId(source, packet.header.timestamp, packet.header.sequenceNumber);
    
    // Announce payload stays tiny: every byte costs about 0.26 ms of airtime
    // per hop at SF12. The sender's address is already in the packet.
    packet.payload[0] = (uint8_t)heartbeat.status;
    packet.payload[1] = RM_PROTOCOL_VERSION;
    packet.header.payloadLength = 2;
    size_t extra = RealMeshTelemetry::encode(heartbeat.telemetry, packet.payload + 2,
                                             RM_TELEMETRY_MAX_BYTES);
    packet.header.payloadLength = (uint8_t)(2 + extra);
    
    // Set addresses (heartbeat destination is broadcast)
    packet.source = source;
    packet.destination = {}; // Empty destination = broadcast
    
    
    return packet;
}

MessagePacket RealMeshPacket::createAckPacket(
    const NodeAddress& source,
    const NodeAddress& destination,
    uint32_t originalMessageId
) {
    MessagePacket packet = {};
    
    // Fill header
    packet.header.protocolVersion = RM_PROTOCOL_VERSION;
    packet.header.messageType = MSG_ACK;
    packet.header.priority = PRIORITY_CONTROL;
    packet.header.routingFlags = ROUTE_DIRECT;
    packet.header.hopCount = 0;
    packet.header.maxHops = RM_MAX_HOP_COUNT;
    packet.header.timestamp = millis() / 1000;
    packet.header.sequenceNumber = nextSequenceNumber();
    packet.header.messageId = generateMessageId(source, packet.header.timestamp, packet.header.sequenceNumber);
    
    // Put original message ID in payload
    memcpy(packet.payload, &originalMessageId, sizeof(uint32_t));
    packet.header.payloadLength = sizeof(uint32_t);
    
    // Set addresses
    packet.source = source;
    packet.destination = destination;
    
    
    return packet;
}

MessagePacket RealMeshPacket::createNameConflictPacket(
    const NodeAddress& source,
    const NodeAddress& conflictingNode,
    const String& reason
) {
    MessagePacket packet = {};
    
    // Fill header
    packet.header.protocolVersion = RM_PROTOCOL_VERSION;
    packet.header.messageType = MSG_NAME_CONFLICT;
    packet.header.priority = PRIORITY_CONTROL;
    packet.header.routingFlags = ROUTE_DIRECT;
    packet.header.hopCount = 0;
    packet.header.maxHops = 1; // Direct only
    packet.header.timestamp = millis() / 1000;
    packet.header.sequenceNumber = nextSequenceNumber();
    packet.header.messageId = generateMessageId(source, packet.header.timestamp, packet.header.sequenceNumber);
    
    // Put reason in payload
    size_t reasonLen = std::min((size_t)reason.length(), (size_t)RM_MAX_PAYLOAD_SIZE - 1);
    reason.getBytes(packet.payload, reasonLen + 1);
    packet.header.payloadLength = reasonLen;
    
    // Set addresses
    packet.source = source;
    packet.destination = conflictingNode;
    
    
    return packet;
}

String RealMeshPacket::packetToString(const MessagePacket& packet) {
    String result = "Packet[";
    result += "ID:" + String(packet.header.messageId, HEX);
    result += " Type:" + String(packet.header.messageType);
    result += " From:" + packet.source.getFullAddress();
    result += " To:" + packet.destination.getFullAddress();
    result += " Hops:" + String(packet.header.hopCount);
    result += " Len:" + String(packet.header.payloadLength);
    result += "]";
    return result;
}

void RealMeshPacket::printPacketDebug(const MessagePacket& packet) {
    Serial.println("=== PACKET DEBUG ===");
    Serial.printf("Message ID: 0x%08X\n", packet.header.messageId);
    Serial.printf("Type: %d, Priority: %d\n", packet.header.messageType, packet.header.priority);
    Serial.printf("Routing Flags: 0x%02X\n", packet.header.routingFlags);
    Serial.printf("Hop Count: %d/%d\n", packet.header.hopCount, packet.header.maxHops);
    Serial.printf("Source: %s\n", packet.source.getFullAddress().c_str());
    Serial.printf("Destination: %s\n", packet.destination.getFullAddress().c_str());
    Serial.printf("Payload Length: %d\n", packet.header.payloadLength);
    Serial.printf("Timestamp: %d\n", packet.header.timestamp);
    Serial.println("==================");
}

// Private helper methods

void RealMeshPacket::serializeNodeAddress(std::vector<uint8_t>& buffer, const NodeAddress& address) {
    serializeString(buffer, address.nodeId);
    serializeString(buffer, address.subdomain);
    serializeUUID(buffer, address.uuid);
}

bool RealMeshPacket::deserializeNodeAddress(const uint8_t*& data, size_t& remaining, NodeAddress& address) {
    return deserializeString(data, remaining, address.nodeId) &&
           deserializeString(data, remaining, address.subdomain) &&
           deserializeUUID(data, remaining, address.uuid);
}

void RealMeshPacket::serializeString(std::vector<uint8_t>& buffer, const String& str) {
    uint8_t len = (uint8_t)std::min((size_t)str.length(), (size_t)255);
    buffer.push_back(len);
    for (int i = 0; i < len; i++) {
        buffer.push_back(str[i]);
    }
}

bool RealMeshPacket::deserializeString(const uint8_t*& data, size_t& remaining, String& str) {
    if (remaining < 1) return false;
    
    uint8_t len = *data++;
    remaining--;
    
    if (remaining < len) return false;
    
    str = "";
    for (int i = 0; i < len; i++) {
        str += (char)data[i];
    }
    
    data += len;
    remaining -= len;
    return true;
}

void RealMeshPacket::serializeUUID(std::vector<uint8_t>& buffer, const NodeUUID& uuid) {
    buffer.insert(buffer.end(), uuid.bytes, uuid.bytes + RM_UUID_LENGTH);
}

bool RealMeshPacket::deserializeUUID(const uint8_t*& data, size_t& remaining, NodeUUID& uuid) {
    if (remaining < RM_UUID_LENGTH) return false;
    
    memcpy(uuid.bytes, data, RM_UUID_LENGTH);
    data += RM_UUID_LENGTH;
    remaining -= RM_UUID_LENGTH;
    return true;
}