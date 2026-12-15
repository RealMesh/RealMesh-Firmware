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
                touched_ = true;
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
            changed_ = true;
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
        changed_ = true;
        return NAME_OK;
    }

    // The node with this UUID changed its name: free the old one at once
    void forget(const NodeUUID& uuid) {
        for (size_t i = 0; i < entries_.size();) {
            if (entries_[i].uuid == uuid) {
                entries_.erase(entries_.begin() + i);
                changed_ = true;
            } else {
                i++;
            }
        }
    }

    // Kept across restarts (backbone nodes): "name>uuid hex>minutes since
    // heard;..." Minutes count from the save; the time the node was off is
    // not known and is not counted, so a holder keeps its name a little
    // longer, never shorter.
    String serialize(uint32_t now) const {
        String out;
        for (const auto& e : entries_) {
            if (out.length()) out += ";";
            out += e.name + ">" + hex(e.uuid) + ">" + String((unsigned long)((now - e.lastHeard) / 60000UL));
        }
        return out;
    }

    // Replaces the registry. Entries that don't parse, or whose holder was
    // silent longer than the hold time, are skipped. Returns how many were kept.
    size_t deserialize(const String& text, uint32_t now) {
        entries_.clear();
        int start = 0;
        while (start < (int)text.length() && entries_.size() < capacity_) {
            int end = text.indexOf(';', start);
            if (end < 0) end = text.length();
            String item = text.substring(start, end);
            start = end + 1;
            int a = item.indexOf('>');
            int b = a < 0 ? -1 : item.indexOf('>', a + 1);
            if (a <= 0 || b < 0) continue;
            String name = item.substring(0, a);
            String uuidText = item.substring(a + 1, b);
            String ageText = item.substring(b + 1);
            if (name.indexOf('@') <= 0 || ageText.length() == 0 || ageText.length() > 6) continue;
            bool digits = true;
            for (size_t i = 0; i < ageText.length(); i++) if (ageText[i] < '0' || ageText[i] > '9') digits = false;
            NodeUUID uuid;
            if (!digits || !unhex(uuidText, uuid) || isZero(uuid)) continue;
            uint32_t ageMs = (uint32_t)ageText.toInt() * 60000UL;
            if (ageMs >= holdMs_) continue;
            bool duplicate = false;
            for (const auto& e : entries_) if (e.name == name || e.uuid == uuid) duplicate = true;
            if (duplicate) continue;
            entries_.push_back({name, uuid, now - ageMs});
        }
        changed_ = false;
        touched_ = false;
        return entries_.size();
    }

    // Something new to save: a name added, taken over or freed (changed),
    // or only a holder heard again (touched)
    bool changed() const { return changed_; }
    bool touched() const { return touched_ || changed_; }
    void markSaved() { changed_ = touched_ = false; }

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
    static String hex(const NodeUUID& uuid) {
        static const char* digits = "0123456789abcdef";
        String out;
        for (int i = 0; i < RM_UUID_LENGTH; i++) {
            out += digits[uuid.bytes[i] >> 4];
            out += digits[uuid.bytes[i] & 0x0F];
        }
        return out;
    }
    static bool unhex(const String& text, NodeUUID& uuid) {
        if (text.length() != RM_UUID_LENGTH * 2) return false;
        auto value = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        for (int i = 0; i < RM_UUID_LENGTH; i++) {
            int hi = value(text[2 * i]), lo = value(text[2 * i + 1]);
            if (hi < 0 || lo < 0) return false;
            uuid.bytes[i] = (uint8_t)(hi << 4 | lo);
        }
        return true;
    }
    bool changed_ = false;
    bool touched_ = false;
    // Drop the entries for this name that belong to another UUID
    void removeName(const String& name, const NodeUUID& keep) {
        for (size_t i = 0; i < entries_.size();) {
            if (entries_[i].name == name && !(entries_[i].uuid == keep)) {
                entries_.erase(entries_.begin() + i);
                changed_ = true;
            } else {
                i++;
            }
        }
    }
    size_t capacity_;
    uint32_t holdMs_;
    std::vector<Entry> entries_;
};

#endif // REALMESH_NAME_REGISTRY_H
