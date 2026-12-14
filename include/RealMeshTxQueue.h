#ifndef REALMESH_TX_QUEUE_H
#define REALMESH_TX_QUEUE_H

#include <vector>
#include "RealMeshTypes.h"
#include "RealMeshConfig.h"

// ============================================================================
// Transmit queue with priorities (DESIGN.md: "Управљање редовима")
// ============================================================================
//
// - Emergency first, then direct messages, then system traffic (ACKs,
//   announces), then public chat and relays of public chat.
// - Each class has its own size limit; when full, the oldest entry of that
//   class is dropped (emergency drops its oldest only when it is full too).
// - Entries can wait until a given time (relay jitter, retry backoff).
// - A pending relay is cancelled when a neighbour is heard relaying the same
//   packet first.

struct TxEntry {
    MessagePacket packet;
    uint32_t key;              // identifies the packet on air (source + id + attempt)
    uint32_t queuedAt;
    uint32_t notBefore;        // don't send before this time
    uint8_t sendAttempts;      // radio refused (channel busy, error)
    bool isRelay;              // we are passing someone else's packet on
    bool cancelOnDuplicate;    // drop it if someone else relays first
    uint8_t hopResends = 0;    // >0: sent again because the next hop stayed silent
    uint8_t duplicatesHeard = 0; // flood relay: copies heard from others while we wait
};

class RealMeshTxQueue {
public:
    enum Lane : uint8_t { LANE_EMERGENCY = 0, LANE_DIRECT, LANE_CONTROL, LANE_PUBLIC, LANE_RELAY, LANE_COUNT };

    static Lane laneFor(const TxEntry& entry) {
        switch (entry.packet.header.priority) {
            case PRIORITY_EMERGENCY: return LANE_EMERGENCY;
            case PRIORITY_DIRECT:    return entry.isRelay ? LANE_RELAY : LANE_DIRECT;
            case PRIORITY_CONTROL:   return LANE_CONTROL;
            default:                 return entry.isRelay ? LANE_RELAY : LANE_PUBLIC;
        }
    }

    static size_t laneCapacity(Lane lane) {
        switch (lane) {
            case LANE_EMERGENCY: return RM_QUEUE_EMERGENCY_SIZE;
            case LANE_DIRECT:    return RM_QUEUE_DIRECT_SIZE;
            case LANE_CONTROL:   return RM_QUEUE_CONTROL_SIZE;
            case LANE_PUBLIC:    return RM_QUEUE_PUBLIC_SIZE;
            default:             return RM_QUEUE_RELAY_SIZE;
        }
    }

    // Returns false if something had to be dropped to make room
    bool push(const TxEntry& entry) {
        Lane lane = laneFor(entry);
        bool droppedOld = false;
        if (countInLane(lane) >= laneCapacity(lane)) {
            removeOldestInLane(lane);
            droppedOld = true;
            dropped++;
        }
        entries.push_back(entry);
        return !droppedOld;
    }

    // Index of the entry to send next, or -1 if nothing is ready
    int nextReady(uint32_t nowMs) const {
        int best = -1;
        for (size_t i = 0; i < entries.size(); i++) {
            const TxEntry& e = entries[i];
            if ((int32_t)(nowMs - e.notBefore) < 0) continue;
            if (best < 0) { best = (int)i; continue; }
            const TxEntry& b = entries[best];
            Lane le = laneFor(e), lb = laneFor(b);
            if (le < lb || (le == lb && (int32_t)(e.queuedAt - b.queuedAt) < 0)) {
                best = (int)i;
            }
        }
        return best;
    }

    TxEntry& at(int index) { return entries[index]; }
    const TxEntry& at(int index) const { return entries[index]; }

    void removeAt(int index) {
        entries.erase(entries.begin() + index);
    }

    // The next hop passed the packet on after all: drop our queued resend
    bool cancelHopResend(uint32_t key) {
        for (size_t i = 0; i < entries.size(); i++) {
            if (entries[i].key == key && entries[i].hopResends > 0) {
                entries.erase(entries.begin() + i);
                return true;
            }
        }
        return false;
    }

    // Neighbours already relayed this packet: once we have heard it from
    // enough of them, drop our own pending relay
    bool cancelRelay(uint32_t key, uint8_t afterCopies = 1) {
        for (size_t i = 0; i < entries.size(); i++) {
            if (entries[i].key == key && entries[i].cancelOnDuplicate) {
                if (++entries[i].duplicatesHeard < afterCopies) return false;
                entries.erase(entries.begin() + i);
                cancelled++;
                return true;
            }
        }
        return false;
    }

    bool contains(uint32_t key) const {
        for (const TxEntry& e : entries) {
            if (e.key == key) return true;
        }
        return false;
    }

    // Chat older than maxAge is no longer worth the airtime (emergency stays)
    void dropExpired(uint32_t nowMs, uint32_t maxAgeMs) {
        for (size_t i = 0; i < entries.size();) {
            if (laneFor(entries[i]) != LANE_EMERGENCY && nowMs - entries[i].queuedAt > maxAgeMs) {
                entries.erase(entries.begin() + i);
                dropped++;
            } else {
                i++;
            }
        }
    }

    size_t size() const { return entries.size(); }
    bool empty() const { return entries.empty(); }
    void clear() { entries.clear(); }

    uint32_t droppedCount() const { return dropped; }
    uint32_t cancelledCount() const { return cancelled; }

private:
    std::vector<TxEntry> entries;
    uint32_t dropped = 0;
    uint32_t cancelled = 0;

    size_t countInLane(Lane lane) const {
        size_t n = 0;
        for (const TxEntry& e : entries) {
            if (laneFor(e) == lane) n++;
        }
        return n;
    }

    void removeOldestInLane(Lane lane) {
        int oldest = -1;
        for (size_t i = 0; i < entries.size(); i++) {
            if (laneFor(entries[i]) != lane) continue;
            if (oldest < 0 || (int32_t)(entries[i].queuedAt - entries[oldest].queuedAt) < 0) {
                oldest = (int)i;
            }
        }
        if (oldest >= 0) entries.erase(entries.begin() + oldest);
    }
};

#endif // REALMESH_TX_QUEUE_H
