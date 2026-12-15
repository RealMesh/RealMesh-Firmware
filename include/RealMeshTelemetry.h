#pragma once

// Battery, temperature and (only if the owner allows it) position, carried
// in the node's announce. Announces go out once after joining and then every
// RM_ANNOUNCE_INTERVAL, so this adds no traffic of its own: a few bytes on a
// packet that was going out anyway.
//
// Announce payload:
//   [0] node role (NodeStatus)   [1] protocol version   -- as before
//   [2] flags: 1 battery, 2 temperature, 4 position, 8 hosts a bulletin board (no data)
//   battery:     millivolts u16, percent u8
//   temperature: tenths of a degree C, i16 (the chip's own sensor)
//   position:    latitude, longitude, i32 each, degrees * 1e7
//   time (0.13.0, flag 0x20): unix seconds u32, stratum u8 (RealMeshClock.h)
//   flag 0x40 (0.13.0, no data): the node does not know the time and asks for it
// All little-endian. Nodes that only read [0] and [1] ignore the rest.

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define RM_TELEMETRY_BATTERY      0x01
#define RM_TELEMETRY_TEMPERATURE  0x02
#define RM_TELEMETRY_POSITION     0x04
#define RM_TELEMETRY_BBS          0x08   // 0.11.0: the node answers bulletin board commands
#define RM_TELEMETRY_ARCHIVE      0x10   // 0.12.0: the node keeps an archive of the public channel
#define RM_TELEMETRY_TIME         0x20   // 0.13.0: unix time and stratum follow the position
#define RM_TELEMETRY_WANTS_TIME   0x40   // 0.13.0: the node does not know the time
#define RM_TELEMETRY_MAX_BYTES    21   // flags + 3 + 2 + 8 + 5 = 19, and a little room

struct NodeTelemetry {
    uint8_t flags = 0;
    uint16_t millivolts = 0;
    uint8_t batteryPercent = 0;
    int16_t temperatureTenths = 0;
    int32_t latitudeE7 = 0;
    int32_t longitudeE7 = 0;
    uint32_t unixTime = 0;
    uint8_t timeStratum = 0;

    bool hasBattery() const { return flags & RM_TELEMETRY_BATTERY; }
    bool hasTemperature() const { return flags & RM_TELEMETRY_TEMPERATURE; }
    bool hasPosition() const { return flags & RM_TELEMETRY_POSITION; }
    bool hasBbs() const { return flags & RM_TELEMETRY_BBS; }
    void setBbs(bool on) { flags = on ? (flags | RM_TELEMETRY_BBS) : (flags & ~RM_TELEMETRY_BBS); }
    bool hasArchive() const { return flags & RM_TELEMETRY_ARCHIVE; }
    void setArchive(bool on) { flags = on ? (flags | RM_TELEMETRY_ARCHIVE) : (flags & ~RM_TELEMETRY_ARCHIVE); }
    bool hasTime() const { return flags & RM_TELEMETRY_TIME; }
    bool wantsTime() const { return flags & RM_TELEMETRY_WANTS_TIME; }
    void setWantsTime(bool on) {
        flags = on ? (flags | RM_TELEMETRY_WANTS_TIME) : (flags & ~RM_TELEMETRY_WANTS_TIME);
    }
    void setTime(uint32_t utc, uint8_t stratum) {
        if (!utc || !stratum) return;
        unixTime = utc;
        timeStratum = stratum;
        flags |= RM_TELEMETRY_TIME;
        flags &= ~RM_TELEMETRY_WANTS_TIME;
    }
    bool empty() const { return flags == 0; }

    void setBattery(uint32_t mv, uint8_t percent) {
        millivolts = mv > 0xFFFF ? 0xFFFF : (uint16_t)mv;
        batteryPercent = percent > 100 ? 100 : percent;
        flags |= RM_TELEMETRY_BATTERY;
    }
    void setTemperature(float celsius) {
        if (celsius != celsius || celsius < -100.0f || celsius > 200.0f) return;   // NaN or nonsense
        temperatureTenths = (int16_t)(celsius * 10.0f + (celsius < 0 ? -0.5f : 0.5f));
        flags |= RM_TELEMETRY_TEMPERATURE;
    }
    // false for a position outside the globe (or exactly 0,0: never set)
    bool setPosition(double lat, double lon) {
        if (!(lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0)) return false;
        if (lat == 0.0 && lon == 0.0) return false;
        latitudeE7 = (int32_t)(lat * 1e7 + (lat < 0 ? -0.5 : 0.5));
        longitudeE7 = (int32_t)(lon * 1e7 + (lon < 0 ? -0.5 : 0.5));
        flags |= RM_TELEMETRY_POSITION;
        return true;
    }
    double latitude() const { return latitudeE7 / 1e7; }
    double longitude() const { return longitudeE7 / 1e7; }
    float temperature() const { return temperatureTenths / 10.0f; }
};

namespace RealMeshTelemetry {

inline void put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
inline void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
inline uint16_t get16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t get32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Writes the telemetry; returns the bytes used (0 when there is nothing to
// say or it doesn't fit)
inline size_t encode(const NodeTelemetry& t, uint8_t* out, size_t room) {
    uint8_t flags = t.flags & (RM_TELEMETRY_BATTERY | RM_TELEMETRY_TEMPERATURE | RM_TELEMETRY_POSITION | RM_TELEMETRY_BBS |
                                RM_TELEMETRY_ARCHIVE | RM_TELEMETRY_TIME | RM_TELEMETRY_WANTS_TIME);
    if (!flags) return 0;
    size_t need = 1 + ((flags & RM_TELEMETRY_BATTERY) ? 3 : 0) +
                  ((flags & RM_TELEMETRY_TEMPERATURE) ? 2 : 0) + ((flags & RM_TELEMETRY_POSITION) ? 8 : 0) +
                  ((flags & RM_TELEMETRY_TIME) ? 5 : 0);
    if (need > room) return 0;
    size_t n = 0;
    out[n++] = flags;
    if (flags & RM_TELEMETRY_BATTERY) {
        put16(out + n, t.millivolts); n += 2;
        out[n++] = t.batteryPercent;
    }
    if (flags & RM_TELEMETRY_TEMPERATURE) {
        put16(out + n, (uint16_t)t.temperatureTenths); n += 2;
    }
    if (flags & RM_TELEMETRY_POSITION) {
        put32(out + n, (uint32_t)t.latitudeE7); n += 4;
        put32(out + n, (uint32_t)t.longitudeE7); n += 4;
    }
    if (flags & RM_TELEMETRY_TIME) {
        put32(out + n, t.unixTime); n += 4;
        out[n++] = t.timeStratum;
    }
    return n;
}

// Reads what encode() wrote. Unknown flag bits are ignored; a part cut
// short is dropped with everything after it.
inline bool decode(const uint8_t* in, size_t length, NodeTelemetry& t) {
    t = NodeTelemetry();
    if (length < 1) return false;
    uint8_t flags = in[0];
    size_t n = 1;
    if (flags & RM_TELEMETRY_BBS) t.flags |= RM_TELEMETRY_BBS;
    if (flags & RM_TELEMETRY_ARCHIVE) t.flags |= RM_TELEMETRY_ARCHIVE;
    if ((flags & RM_TELEMETRY_WANTS_TIME) && !(flags & RM_TELEMETRY_TIME)) t.flags |= RM_TELEMETRY_WANTS_TIME;
    if (flags & RM_TELEMETRY_BATTERY) {
        if (n + 3 > length) return !t.empty();
        uint16_t mv = get16(in + n);
        uint8_t percent = in[n + 2];
        n += 3;
        if (percent <= 100) t.setBattery(mv, percent);
    }
    if (flags & RM_TELEMETRY_TEMPERATURE) {
        if (n + 2 > length) return !t.empty();
        t.temperatureTenths = (int16_t)get16(in + n);
        n += 2;
        t.flags |= RM_TELEMETRY_TEMPERATURE;
    }
    if (flags & RM_TELEMETRY_POSITION) {
        if (n + 8 > length) return !t.empty();
        int32_t lat = (int32_t)get32(in + n);
        int32_t lon = (int32_t)get32(in + n + 4);
        n += 8;
        if (lat >= -900000000 && lat <= 900000000 && lon >= -1800000000 && lon <= 1800000000 &&
            (lat != 0 || lon != 0)) {
            t.latitudeE7 = lat;
            t.longitudeE7 = lon;
            t.flags |= RM_TELEMETRY_POSITION;
        }
    }
    if (flags & RM_TELEMETRY_TIME) {
        if (n + 5 > length) return !t.empty();
        uint32_t utc = get32(in + n);
        uint8_t stratum = in[n + 4];
        n += 5;
        if (utc && stratum) t.setTime(utc, stratum);
    }
    return !t.empty();
}

}  // namespace RealMeshTelemetry
