#ifndef REALMESH_KEYS_H
#define REALMESH_KEYS_H

// Keys for encrypted direct messages.
//
// Every node has an X25519 key pair. Two nodes swap public keys the first
// time one writes to the other (MSG_KEY_REQUEST / MSG_KEY_REPLY) and derive
// a shared AES-128 key from them. A peer's key is pinned to its UUID the
// first time it is seen; a different key later is refused and reported, so
// a node pretending to be someone else can't read or forge their messages.
// The owner can forget a peer's key (for example after the peer was reset).
//
// Sealed payload: [4 random bytes][ciphertext][8-byte tag]. The nonce is
// message ID + those 4 bytes + the sender's first 5 UUID bytes; the message
// ID and both addresses are authenticated as well.

#include <Arduino.h>
#include <vector>
#include "RealMeshTypes.h"
#include "RealMeshCrypto.h"

class RealMeshKeys {
public:
    static const size_t OVERHEAD = 4 + RealMeshCrypto::TAG_SIZE;
    static const size_t MAX_PEERS = 32;

    enum LearnResult { KEY_NEW, KEY_SAME, KEY_CHANGED, KEY_INVALID };

    // A fresh random private key when `privateKey` is null
    bool begin(const uint8_t* privateKey = nullptr);
    const uint8_t* ownPrivate() const { return ownPrivate_; }
    const uint8_t* ownPublic() const { return ownPublic_; }
    bool ready() const { return ready_; }

    LearnResult learn(const NodeAddress& peer, const uint8_t publicKey[RealMeshCrypto::KEY_SIZE]);
    bool hasKey(const NodeAddress& peer) const { return find(peer) >= 0; }
    bool forget(const NodeAddress& peer);
    const uint8_t* peerKey(const NodeAddress& peer) const;
    size_t peerCount() const { return peers.size(); }

    // Short code both sides can read out to check they have the right keys,
    // like "4F2A 91C0 7B3E"
    static String fingerprint(const uint8_t publicKey[RealMeshCrypto::KEY_SIZE]);
    // Code for this pair of nodes, the same on both sides
    String pairCode(const NodeAddress& peer) const;

    // payload[0..length) -> sealed in place; returns the new length (0 = failed)
    size_t seal(const MessagePacket& packet, uint8_t* payload, size_t length, size_t capacity) const;
    // sealed in place -> plain; returns the plain length, or -1 if it can't be read
    int open(const MessagePacket& packet, uint8_t* payload, size_t length) const;

    // Peers as one blob for storage: 8-byte UUID + 32-byte key each
    std::vector<uint8_t> savePeers() const;
    void loadPeers(const uint8_t* data, size_t length);

private:
    struct Peer {
        NodeUUID uuid;
        uint8_t publicKey[RealMeshCrypto::KEY_SIZE];
        uint8_t sessionKey[16];
        uint32_t lastUsed;
    };
    std::vector<Peer> peers;
    uint8_t ownPrivate_[RealMeshCrypto::KEY_SIZE] = {0};
    uint8_t ownPublic_[RealMeshCrypto::KEY_SIZE] = {0};
    bool ready_ = false;

    int find(const NodeAddress& peer) const;
    bool deriveSession(Peer& peer) const;
    static void nonceFor(const MessagePacket& packet, const uint8_t extra[4], uint8_t nonce[RealMeshCrypto::NONCE_SIZE]);
    static std::vector<uint8_t> aadFor(const MessagePacket& packet);
};

#endif // REALMESH_KEYS_H
