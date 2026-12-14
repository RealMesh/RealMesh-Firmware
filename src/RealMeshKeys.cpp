#include "RealMeshKeys.h"
#include <string.h>
#include <algorithm>

using namespace RealMeshCrypto;

bool RealMeshKeys::begin(const uint8_t* privateKey) {
    if (privateKey) {
        memcpy(ownPrivate_, privateKey, KEY_SIZE);
    } else {
        randomBytes(ownPrivate_, KEY_SIZE);
    }
    ready_ = publicKey(ownPrivate_, ownPublic_);
    // Session keys depend on our own key
    for (auto& p : peers) deriveSession(p);
    return ready_;
}

int RealMeshKeys::find(const NodeAddress& peer) const {
    for (size_t i = 0; i < peers.size(); i++) {
        if (peers[i].uuid == peer.uuid) return (int)i;
    }
    return -1;
}

const uint8_t* RealMeshKeys::peerKey(const NodeAddress& peer) const {
    int i = find(peer);
    return i < 0 ? nullptr : peers[i].publicKey;
}

bool RealMeshKeys::deriveSession(Peer& peer) const {
    uint8_t secret[KEY_SIZE];
    if (!sharedSecret(ownPrivate_, peer.publicKey, secret)) return false;
    // Both sides hash the same bytes: label, secret, the two public keys in order
    uint8_t material[11 + 3 * KEY_SIZE];
    memcpy(material, "RealMesh-v1", 11);
    memcpy(material + 11, secret, KEY_SIZE);
    bool ownFirst = memcmp(ownPublic_, peer.publicKey, KEY_SIZE) < 0;
    memcpy(material + 11 + KEY_SIZE, ownFirst ? ownPublic_ : peer.publicKey, KEY_SIZE);
    memcpy(material + 11 + 2 * KEY_SIZE, ownFirst ? peer.publicKey : ownPublic_, KEY_SIZE);
    uint8_t digest[32];
    sha256(material, sizeof(material), digest);
    memcpy(peer.sessionKey, digest, 16);
    memset(secret, 0, sizeof(secret));
    memset(material, 0, sizeof(material));
    return true;
}

RealMeshKeys::LearnResult RealMeshKeys::learn(const NodeAddress& peer, const uint8_t key[KEY_SIZE]) {
    if (!ready_) return KEY_INVALID;
    int i = find(peer);
    if (i >= 0) {
        peers[i].lastUsed = millis();
        return memcmp(peers[i].publicKey, key, KEY_SIZE) == 0 ? KEY_SAME : KEY_CHANGED;
    }
    Peer fresh = {};
    fresh.uuid = peer.uuid;
    memcpy(fresh.publicKey, key, KEY_SIZE);
    fresh.lastUsed = millis();
    if (!deriveSession(fresh)) return KEY_INVALID;
    if (peers.size() >= MAX_PEERS) {
        // Make room by forgetting the peer we haven't heard from longest
        auto oldest = std::min_element(peers.begin(), peers.end(),
            [](const Peer& a, const Peer& b) { return a.lastUsed < b.lastUsed; });
        peers.erase(oldest);
    }
    peers.push_back(fresh);
    return KEY_NEW;
}

bool RealMeshKeys::forget(const NodeAddress& peer) {
    int i = find(peer);
    if (i < 0) return false;
    peers.erase(peers.begin() + i);
    return true;
}

static String hexGroups(const uint8_t* bytes, size_t groups) {
    static const char* digits = "0123456789ABCDEF";
    String out;
    for (size_t g = 0; g < groups; g++) {
        if (g) out += ' ';
        for (int b = 0; b < 2; b++) {
            uint8_t v = bytes[g * 2 + b];
            out += digits[v >> 4];
            out += digits[v & 0x0F];
        }
    }
    return out;
}

String RealMeshKeys::fingerprint(const uint8_t key[KEY_SIZE]) {
    uint8_t digest[32];
    sha256(key, KEY_SIZE, digest);
    return hexGroups(digest, 3);
}

String RealMeshKeys::pairCode(const NodeAddress& peer) const {
    const uint8_t* other = peerKey(peer);
    if (!other || !ready_) return "";
    uint8_t both[2 * KEY_SIZE];
    bool ownFirst = memcmp(ownPublic_, other, KEY_SIZE) < 0;
    memcpy(both, ownFirst ? ownPublic_ : other, KEY_SIZE);
    memcpy(both + KEY_SIZE, ownFirst ? other : ownPublic_, KEY_SIZE);
    uint8_t digest[32];
    sha256(both, sizeof(both), digest);
    return hexGroups(digest, 3);
}

void RealMeshKeys::nonceFor(const MessagePacket& packet, const uint8_t extra[4], uint8_t nonce[NONCE_SIZE]) {
    uint32_t id = packet.header.messageId;
    for (int i = 0; i < 4; i++) nonce[i] = (id >> (8 * i)) & 0xFF;
    memcpy(nonce + 4, extra, 4);
    memcpy(nonce + 8, packet.source.uuid.bytes, 5);
}

std::vector<uint8_t> RealMeshKeys::aadFor(const MessagePacket& packet) {
    std::vector<uint8_t> aad;
    uint32_t id = packet.header.messageId;
    for (int i = 0; i < 4; i++) aad.push_back((id >> (8 * i)) & 0xFF);
    aad.push_back(packet.header.messageType);
    aad.insert(aad.end(), packet.source.uuid.bytes, packet.source.uuid.bytes + RM_UUID_LENGTH);
    String from = packet.source.getFullAddress();
    String to = packet.destination.getFullAddress();
    aad.insert(aad.end(), from.c_str(), from.c_str() + from.length());
    aad.push_back(0);
    aad.insert(aad.end(), to.c_str(), to.c_str() + to.length());
    return aad;
}

size_t RealMeshKeys::seal(const MessagePacket& packet, uint8_t* payload, size_t length, size_t capacity) const {
    int i = find(packet.destination);
    if (i < 0 || length + OVERHEAD > capacity) return 0;
    uint8_t extra[4];
    randomBytes(extra, 4);
    uint8_t nonce[NONCE_SIZE];
    nonceFor(packet, extra, nonce);
    std::vector<uint8_t> aad = aadFor(packet);
    std::vector<uint8_t> sealed(length + TAG_SIZE);
    if (!RealMeshCrypto::seal(peers[i].sessionKey, nonce, aad.data(), aad.size(), payload, length, sealed.data())) {
        return 0;
    }
    memcpy(payload, extra, 4);
    memcpy(payload + 4, sealed.data(), sealed.size());
    return length + OVERHEAD;
}

int RealMeshKeys::open(const MessagePacket& packet, uint8_t* payload, size_t length) const {
    int i = find(packet.source);
    if (i < 0 || length < OVERHEAD) return -1;
    size_t plainLength = length - OVERHEAD;
    uint8_t nonce[NONCE_SIZE];
    nonceFor(packet, payload, nonce);
    std::vector<uint8_t> aad = aadFor(packet);
    std::vector<uint8_t> plain(plainLength + 1);
    if (!RealMeshCrypto::open(peers[i].sessionKey, nonce, aad.data(), aad.size(), payload + 4, plainLength, plain.data())) {
        return -1;
    }
    memcpy(payload, plain.data(), plainLength);
    return (int)plainLength;
}

std::vector<uint8_t> RealMeshKeys::savePeers() const {
    std::vector<uint8_t> out;
    for (const auto& p : peers) {
        out.insert(out.end(), p.uuid.bytes, p.uuid.bytes + RM_UUID_LENGTH);
        out.insert(out.end(), p.publicKey, p.publicKey + KEY_SIZE);
    }
    return out;
}

void RealMeshKeys::loadPeers(const uint8_t* data, size_t length) {
    peers.clear();
    const size_t record = RM_UUID_LENGTH + KEY_SIZE;
    for (size_t at = 0; at + record <= length && peers.size() < MAX_PEERS; at += record) {
        Peer p = {};
        memcpy(p.uuid.bytes, data + at, RM_UUID_LENGTH);
        memcpy(p.publicKey, data + at + RM_UUID_LENGTH, KEY_SIZE);
        if (!ready_ || deriveSession(p)) peers.push_back(p);
    }
}
