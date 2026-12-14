#ifndef REALMESH_SEGMENTS_H
#define REALMESH_SEGMENTS_H

// Long messages: a text that doesn't fit one radio packet is sent as up to
// RM_MAX_MESSAGE_PARTS DATA packets with the ROUTE_SEGMENT flag. Each part's
// payload starts with a 3-byte segment header:
//   [0..1] group (same for all parts of one message)
//   [2]    index << 4 | (total - 1)
// Every part is acknowledged on its own; the sender reports the message as
// delivered when all parts are. The receiver joins the parts and shows the
// whole text once. Parts are joined as bytes, so a UTF-8 letter split
// between two parts comes out whole.

#include <Arduino.h>
#include <vector>
#include "RealMeshConfig.h"

namespace RealMeshSegment {
    static const size_t HEADER_SIZE = 3;

    inline void writeHeader(uint8_t* p, uint16_t group, uint8_t index, uint8_t total) {
        p[0] = group & 0xFF;
        p[1] = group >> 8;
        p[2] = (uint8_t)((index << 4) | ((total - 1) & 0x0F));
    }

    inline bool readHeader(const uint8_t* p, size_t length, uint16_t& group, uint8_t& index, uint8_t& total) {
        if (length <= HEADER_SIZE) return false;   // a part carries at least one byte
        group = (uint16_t)(p[0] | (p[1] << 8));
        index = p[2] >> 4;
        total = (uint8_t)((p[2] & 0x0F) + 1);
        return total >= 2 && total <= RM_MAX_MESSAGE_PARTS && index < total;
    }

    // Splits text into chunks of at most `chunk` bytes (empty if it would
    // need more than RM_MAX_MESSAGE_PARTS)
    inline std::vector<String> split(const String& text, size_t chunk) {
        std::vector<String> parts;
        if (chunk == 0) return parts;
        size_t length = text.length();
        size_t count = (length + chunk - 1) / chunk;
        if (count < 2 || count > RM_MAX_MESSAGE_PARTS) return parts;
        // Spread the bytes evenly, so the last part isn't a tiny one
        size_t per = (length + count - 1) / count;
        for (size_t from = 0; from < length; from += per) {
            size_t to = from + per < length ? from + per : length;
            parts.push_back(text.substring(from, to));
        }
        return parts;
    }
}

class RealMeshReassembler {
public:
    struct Result {
        String text;
        uint32_t firstMessageId;
    };

    // Adds one part. Returns true when it completed a message; `out` then
    // holds the whole text.
    bool add(const String& sourceKey, uint16_t group, uint8_t index, uint8_t total,
             const String& chunk, uint32_t messageId, uint32_t nowMs, Result& out) {
        expire(nowMs);
        Pending* pending = nullptr;
        for (auto& p : pendings) {
            if (p.source == sourceKey && p.group == group) { pending = &p; break; }
        }
        if (!pending) {
            if (pendings.size() >= MAX_PENDING) pendings.erase(pendings.begin());  // drop the oldest
            Pending fresh;
            fresh.source = sourceKey;
            fresh.group = group;
            fresh.total = total;
            fresh.parts.assign(total, String());
            fresh.have.assign(total, false);
            fresh.received = 0;
            fresh.firstMessageId = messageId;
            fresh.startedMs = nowMs;
            pendings.push_back(fresh);
            pending = &pendings.back();
        }
        if (pending->total != total || index >= total || pending->have[index]) return false;
        pending->parts[index] = chunk;
        pending->have[index] = true;
        pending->received++;
        if (index == 0) pending->firstMessageId = messageId;
        if (pending->received < total) return false;

        out.text = "";
        for (const auto& part : pending->parts) out.text += part;
        out.firstMessageId = pending->firstMessageId;
        for (size_t i = 0; i < pendings.size(); i++) {
            if (&pendings[i] == pending) { pendings.erase(pendings.begin() + i); break; }
        }
        return true;
    }

    size_t pendingCount() const { return pendings.size(); }

private:
    static const size_t MAX_PENDING = 6;

    struct Pending {
        String source;
        uint16_t group;
        uint8_t total;
        std::vector<String> parts;
        std::vector<bool> have;
        uint8_t received;
        uint32_t firstMessageId;
        uint32_t startedMs;
    };
    std::vector<Pending> pendings;

    void expire(uint32_t nowMs) {
        for (size_t i = 0; i < pendings.size();) {
            if (nowMs - pendings[i].startedMs > RM_SEGMENT_TIMEOUT_MS) {
                pendings.erase(pendings.begin() + i);
            } else {
                i++;
            }
        }
    }
};

#endif // REALMESH_SEGMENTS_H
