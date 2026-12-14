#ifndef REALMESH_NAME_REGISTRY_H
#define REALMESH_NAME_REGISTRY_H

#include "RealMeshTypes.h"
#include <vector>

// Who holds which name (DESIGN.md, "Конфликт имена и идентитет чвора").
//
// Every node has a hidden UUID made at its first start, and every packet
// carries it. Backbone nodes remember, for each name they hear, the UUID
// that uses it. Another UUID using a name that was heard in the last
// RM_NAME_HOLD_MS (72 hours) is a conflict: the active node keeps the name
// and the newcomer is told to pick another. A holder silent for longer
// loses the name to whoever uses it next. A node that comes back with its
// own UUID simply keeps its name.
class RealMeshNameRegistry {
public:
    enum Verdict {
        NAME_OK,          // new name, or its own holder
        NAME_TAKEN,       // someone else holds it: the sender must rename
        NAME_TAKEN_OVER   // the old holder was silent too long; the sender has it now
    };
    struct Entry {
        String name;          // full address
        NodeUUID uuid;
        uint32_t lastHeard;   // millis()
    };

    explicit RealMeshNameRegistry(size_t capacity = 64, uint32_t holdMs = 259200000UL)
        : capacity_(capacity), holdMs_(holdMs) {}

    // Look at the sender of a packet. On NAME_TAKEN, holder (if given) gets
    // the entry of the node that keeps the name; the registry is unchanged.
    Verdict check(const NodeAddress& sender, uint32_t now, Entry* holder = nullptr) {
        if (!sender.isValid() || isZero(sender.uuid)) return NAME_OK;
        String name = sender.getFullAddress();
        for (auto& e : entries_) {
            if (e.name != name) continue;
            if (e.uuid == sender.uuid) {
                e.lastHeard = now;
                return NAME_OK;
            }
            if (now - e.lastHeard < holdMs_) {
                if (holder) *holder = e;
                return NAME_TAKEN;
            }
            NodeUUID uuid = sender.uuid;
            forget(uuid);   // its old name, if it had one (e may move)
            entries_.push_back({name, uuid, now});
            removeName(name, uuid);
            return NAME_TAKEN_OVER;
        }
        // A node has one name: a new one frees the name it used before
        forget(sender.uuid);
        if (entries_.size() >= capacity_) {
            // Forget the name heard longest ago
            size_t oldest = 0;
            for (size_t i = 1; i < entries_.size(); i++) {
                if (now - entries_[i].lastHeard > now - entries_[oldest].lastHeard) oldest = i;
            }
            entries_.erase(entries_.begin() + oldest);
        }
        entries_.push_back({name, sender.uuid, now});
        return NAME_OK;
    }

    // The node with this UUID changed its name: free the old one at once
    void forget(const NodeUUID& uuid) {
        for (size_t i = 0; i < entries_.size();) {
            if (entries_[i].uuid == uuid) entries_.erase(entries_.begin() + i);
            else i++;
        }
    }

    size_t size() const { return entries_.size(); }
    bool holds(const String& name, const NodeUUID& uuid) const {
        for (const auto& e : entries_) if (e.name == name && e.uuid == uuid) return true;
        return false;
    }
    const std::vector<Entry>& entries() const { return entries_; }

    static bool isZero(const NodeUUID& uuid) {
        for (int i = 0; i < RM_UUID_LENGTH; i++) if (uuid.bytes[i]) return false;
        return true;
    }

private:
    // Drop the entries for this name that belong to another UUID
    void removeName(const String& name, const NodeUUID& keep) {
        for (size_t i = 0; i < entries_.size();) {
            if (entries_[i].name == name && !(entries_[i].uuid == keep)) entries_.erase(entries_.begin() + i);
            else i++;
        }
    }
    size_t capacity_;
    uint32_t holdMs_;
    std::vector<Entry> entries_;
};

#endif // REALMESH_NAME_REGISTRY_H
