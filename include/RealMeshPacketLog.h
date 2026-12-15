#pragma once

// Packet log (0.16.0): the last packets this node heard, sent and dropped,
// kept in RAM for diagnosis. Each entry gets a running number (seq), so the
// app or a test script can fetch only what is new and see how much fell out
// of the ring in between. Counters per direction and drop reason keep going
// even while the ring itself is switched off.

#include <Arduino.h>
#include <vector>

struct PacketLogEntry {
    uint32_t seq = 0;
    uint32_t ms = 0;            // millis() when logged
    char dir = 'R';             // 'R' heard, 'T' sent, 'D' dropped
    uint8_t type = 0;           // MessageType
    uint8_t reason = 0;         // RealMeshPacketLog::Reason, for 'D'
    uint32_t messageId = 0;
    uint16_t part = 0;          // sequence number (segment)
    uint8_t hops = 0;
    uint8_t maxHops = 0;
    uint8_t length = 0;         // payload bytes
    uint8_t priority = 0;
    uint8_t flags = 0;          // routing flags
    int16_t rssi = 0;           // 0 for packets we sent
    float snr = 0;
    String from;
    String to;
};

class RealMeshPacketLog {
public:
    static const size_t CAPACITY = 48;
    static const size_t MAX_FETCH = 20;

    enum Reason : uint8_t {
        NONE = 0,
        DUPLICATE = 1,      // a copy of a packet already handled
        OWN_ECHO = 2,       // our own packet relayed back to us
        INVALID = 3,        // failed the header checks
        BLOCKED_SENDER = 4, // backbone filter: sender blocked, not relayed
        FILTERED_TYPE = 5,  // backbone filter: type stopped, not relayed
        QUEUE_FULL = 6,     // transmit queue full when this one came: it or a weaker one was dropped
        SEND_FAILED = 7,    // channel busy or radio error too many times
        REASON_COUNT = 8
    };

    bool enabled = true;

    /// Logs [e] at [nowMs]: gives it the next seq and counts it, and keeps it
    /// in the ring when enabled. Returns the seq (0 when it was only counted).
    uint32_t add(PacketLogEntry e, uint32_t nowMs) {
        if (e.dir == 'R') rx++;
        else if (e.dir == 'T') tx++;
        else {
            e.dir = 'D';
            drops++;
            if (e.reason >= REASON_COUNT) e.reason = NONE;
            byReason[e.reason]++;
        }
        if (e.dir != 'D') e.reason = NONE;
        if (!enabled) return 0;
        e.seq = ++next;
        e.ms = nowMs;
        if (ring.size() < CAPACITY) {
            ring.push_back(e);
        } else {
            ring[head] = e;
            head = (head + 1) % CAPACITY;
        }
        return e.seq;
    }

    size_t size() const { return ring.size(); }
    uint32_t lastSeq() const { return next; }
    uint32_t oldestSeq() const { return ring.empty() ? next + 1 : at(0).seq; }

    /// Entry [i] counted from the oldest kept
    const PacketLogEntry& at(size_t i) const { return ring[(head + i) % ring.size()]; }

    /// Entries newer than [seq], oldest first, at most [limit]
    std::vector<PacketLogEntry> since(uint32_t seq, size_t limit) const {
        std::vector<PacketLogEntry> out;
        for (size_t i = 0; i < ring.size() && out.size() < limit; i++) {
            if (at(i).seq > seq) out.push_back(at(i));
        }
        return out;
    }

    /// The newest [count] entries, oldest first
    std::vector<PacketLogEntry> last(size_t count) const {
        std::vector<PacketLogEntry> out;
        size_t from = ring.size() > count ? ring.size() - count : 0;
        for (size_t i = from; i < ring.size(); i++) out.push_back(at(i));
        return out;
    }

    /// How many entries newer than [seq] fell out of the ring (or were
    /// cleared) before they could be fetched
    uint32_t lostSince(uint32_t seq) const {
        if (seq >= next) return 0;
        uint32_t oldest = oldestSeq();
        return oldest > seq + 1 ? oldest - seq - 1 : 0;
    }

    /// Empties the ring; seq keeps counting so a reader sees the gap
    void clear() {
        ring.clear();
        head = 0;
    }

    uint32_t received() const { return rx; }
    uint32_t sent() const { return tx; }
    uint32_t dropped() const { return drops; }
    uint32_t dropped(Reason r) const { return r < REASON_COUNT ? byReason[r] : 0; }

    static String typeName(uint8_t type) {
        static const char* const names[] = {"?",     "DATA", "CTRL",  "BEAT",  "ACK",  "NACK",  "RREQ",  "RREP", "NAME",
                                            "TRACE", "TREP", "KREQ",  "KREP",  "HIST", "PROBE", "PREP", "ROUTE"};
        if (type > 0 && type < sizeof(names) / sizeof(names[0])) return names[type];
        char buf[8];
        snprintf(buf, sizeof(buf), "T%02X", type);
        return buf;
    }

    static const char* reasonName(uint8_t reason) {
        static const char* const names[] = {"",        "duplicate",  "own echo",   "invalid",
                                            "blocked", "filtered",   "queue full", "send failed"};
        return reason < REASON_COUNT ? names[reason] : "";
    }

    /// One console line: "  12   3.2s R DATA  ana@test > mika@test 1a2b3c4d#0 hop 1/5 40B p64 -87dBm 7.5dB"
    static String line(const PacketLogEntry& e, uint32_t nowMs) {
        char buf[200];
        uint32_t age = nowMs - e.ms;
        String type = typeName(e.type);
        int n = snprintf(buf, sizeof(buf), "%4lu %5lu.%lus %c %-5s %.40s > %.40s %08lx#%u hop %u/%u %uB p%u",
                         (unsigned long)e.seq, (unsigned long)(age / 1000), (unsigned long)(age % 1000 / 100), e.dir,
                         type.c_str(), e.from.length() ? e.from.c_str() : "?", e.to.length() ? e.to.c_str() : "*",
                         (unsigned long)e.messageId, (unsigned)e.part, (unsigned)e.hops, (unsigned)e.maxHops,
                         (unsigned)e.length, (unsigned)e.priority);
        String out = n > 0 ? String(buf) : String();
        if (e.dir == 'R' || (e.dir == 'D' && e.rssi != 0)) {
            snprintf(buf, sizeof(buf), " %ddBm %.1fdB", (int)e.rssi, (double)e.snr);
            out += buf;
        }
        if (e.dir == 'D') {
            out += " (";
            out += reasonName(e.reason);
            out += ")";
        }
        return out;
    }

private:
    std::vector<PacketLogEntry> ring;
    size_t head = 0;     // index of the oldest entry once the ring is full
    uint32_t next = 0;   // last seq given out
    uint32_t rx = 0, tx = 0, drops = 0;
    uint32_t byReason[REASON_COUNT] = {0};
};
