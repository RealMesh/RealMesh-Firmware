#ifndef REALMESH_SEEN_CACHE_H
#define REALMESH_SEEN_CACHE_H

#include <stdint.h>
#include <string.h>

// ============================================================================
// Duplicate packet detection
// ============================================================================
//
// Remembers which (source UUID, message ID) pairs this node has already
// handled, so that copies of a flooded packet arriving from several
// neighbours are processed and rebroadcast only once. Without this, every
// relay of a flood triggers another relay and the channel fills up.
//
// Fixed-size ring buffer, no heap use. Entries older than maxAgeMs are ignored.

template <size_t CAPACITY>
class RealMeshSeenCache {
public:
    explicit RealMeshSeenCache(uint32_t maxAgeMs) : maxAgeMs(maxAgeMs), next(0) {
        memset(entries, 0, sizeof(entries));
    }

    // Returns true if this packet was already seen (and not expired).
    // Otherwise records it and returns false.
    bool checkAndRemember(const uint8_t* uuid, size_t uuidLen, uint32_t messageId, uint32_t nowMs) {
        uint32_t key = makeKey(uuid, uuidLen);

        for (size_t i = 0; i < CAPACITY; i++) {
            const Entry& e = entries[i];
            if (e.used && e.sourceKey == key && e.messageId == messageId &&
                (uint32_t)(nowMs - e.seenAt) <= maxAgeMs) {
                return true;
            }
        }

        Entry& slot = entries[next];
        slot.used = true;
        slot.sourceKey = key;
        slot.messageId = messageId;
        slot.seenAt = nowMs;
        next = (next + 1) % CAPACITY;
        return false;
    }

    // Seen already? (does not record it)
    bool contains(const uint8_t* uuid, size_t uuidLen, uint32_t messageId, uint32_t nowMs) const {
        uint32_t key = makeKey(uuid, uuidLen);
        for (size_t i = 0; i < CAPACITY; i++) {
            const Entry& e = entries[i];
            if (e.used && e.sourceKey == key && e.messageId == messageId &&
                (uint32_t)(nowMs - e.seenAt) <= maxAgeMs) {
                return true;
            }
        }
        return false;
    }

    void clear() {
        memset(entries, 0, sizeof(entries));
        next = 0;
    }

private:
    struct Entry {
        uint32_t sourceKey;
        uint32_t messageId;
        uint32_t seenAt;
        bool used;
    };

    // FNV-1a over the source UUID: compact, and different nodes almost
    // never share a key even when their first UUID bytes match.
    static uint32_t makeKey(const uint8_t* uuid, size_t len) {
        uint32_t hash = 2166136261u;
        for (size_t i = 0; i < len; i++) {
            hash ^= uuid[i];
            hash *= 16777619u;
        }
        return hash;
    }

    Entry entries[CAPACITY];
    uint32_t maxAgeMs;
    size_t next;
};

#endif // REALMESH_SEEN_CACHE_H
