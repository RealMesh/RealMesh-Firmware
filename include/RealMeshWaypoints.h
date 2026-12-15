#pragma once

// Waypoints (0.15.0): a named point on the map that anyone can share with
// the mesh, such as a meeting place, a water source or a closed road.
//
// A waypoint rides on an ordinary message, public, on a private channel or
// direct, so it gets the same delivery, priorities and encryption as chat
// and needs no new packet type. Its text starts with ESC 'W', which typed
// text never does, and is never shown as chat:
//
//   ESC 'W' <id> ';' <lat> ';' <lon> ';' <expires> ';' <icon> ';' <name> ';' <note>
//   ESC 'W' <id> ';' "del"
//
//   id       4 hex digits, picked by the author; (author, id) names a waypoint,
//            so sending the same id again moves or renames it
//   lat/lon  whole numbers, degrees * 10^7 (no rounding on the way)
//   expires  unix seconds after which the point is gone, 0 = kept until deleted
//   icon     one letter a-z, or '-' for none (the app picks the picture)
//   name     1-30 bytes, no ';'
//   note     0-100 bytes, may hold ';' (it is the last field)
//
// Only the author can move or delete a waypoint. Each node keeps up to 32,
// at most 8 from any one author, so one sender cannot crowd out the rest.
// Everything here is plain data so the host tests can run it.

#include <Arduino.h>
#include <stdint.h>
#include <vector>

struct RealMeshWaypoint {
    uint16_t id = 0;
    String author;          // name@subdomain of whoever made it
    int32_t lat = 0;        // degrees * 10^7
    int32_t lon = 0;
    uint32_t expires = 0;   // unix seconds, 0 = no end
    char icon = '-';
    String name;
    String note;
    String to;              // where it was sent: "" for svet, "#channel" or an address
    uint32_t heardAtMs = 0; // millis() when this node got it (or made it)
};

namespace RealMeshWaypointText {
    const char PREFIX = 0x1B;
    const char KIND = 'W';
    const size_t MAX_NAME = 30;
    const size_t MAX_NOTE = 100;
    const int32_t MAX_LAT = 900000000;
    const int32_t MAX_LON = 1800000000;
    const uint32_t EARLIEST_EXPIRY = 1767225600UL;   // 2026-01-01: anything earlier is a mistake

    enum Kind : uint8_t { NOT_WAYPOINT = 0, BAD = 1, ADD = 2, DELETE = 3 };

    inline bool isWaypointText(const String& text) {
        return text.length() >= 2 && text[0] == PREFIX && text[1] == KIND;
    }

    inline String hex4(uint16_t v) {
        const char* digits = "0123456789abcdef";
        String s;
        for (int shift = 12; shift >= 0; shift -= 4) s += digits[(v >> shift) & 0xF];
        return s;
    }

    // Strict: optional '-', then 1-10 digits, nothing else, and it must fit
    inline bool parseInt(const String& s, int64_t& out) {
        size_t i = 0;
        bool negative = false;
        if (s.length() && s[0] == '-') { negative = true; i = 1; }
        if (i >= s.length() || s.length() - i > 10) return false;
        int64_t v = 0;
        for (; i < s.length(); i++) {
            char c = s[i];
            if (c < '0' || c > '9') return false;
            v = v * 10 + (c - '0');
        }
        out = negative ? -v : v;
        return true;
    }

    inline bool parseHex4(const String& s, uint16_t& out) {
        if (s.length() != 4) return false;
        uint16_t v = 0;
        for (size_t i = 0; i < 4; i++) {
            char c = s[i];
            uint8_t d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return false;
            v = (uint16_t)((v << 4) | d);
        }
        out = v;
        return true;
    }

    inline bool hasControl(const String& s) {
        for (size_t i = 0; i < s.length(); i++) {
            uint8_t c = (uint8_t)s[i];
            if (c < 0x20 || c == 0x7F) return true;
        }
        return false;
    }

    // Why a waypoint cannot be sent, or "" when it can
    inline String problem(const RealMeshWaypoint& w) {
        if (w.lat < -MAX_LAT || w.lat > MAX_LAT) return "Latitude must be between -90 and 90";
        if (w.lon < -MAX_LON || w.lon > MAX_LON) return "Longitude must be between -180 and 180";
        if (w.lat == 0 && w.lon == 0) return "No position (0, 0)";
        if (w.name.isEmpty()) return "A waypoint needs a name";
        if (w.name.length() > MAX_NAME) return "Name longer than 30 bytes";
        if (w.name.indexOf(';') >= 0) return "Name cannot hold ';'";
        if (w.note.length() > MAX_NOTE) return "Note longer than 100 bytes";
        if (hasControl(w.name) || hasControl(w.note)) return "Line breaks are not allowed";
        if (w.expires != 0 && w.expires < EARLIEST_EXPIRY) return "Expiry is not a real time";
        if (!((w.icon >= 'a' && w.icon <= 'z') || w.icon == '-')) return "Icon must be a letter a-z";
        return "";
    }

    inline String encode(const RealMeshWaypoint& w) {
        String s;
        s += PREFIX;
        s += KIND;
        s += hex4(w.id);
        s += ';';
        s += String((long)w.lat);
        s += ';';
        s += String((long)w.lon);
        s += ';';
        s += String((unsigned long)w.expires);
        s += ';';
        s += w.icon;
        s += ';';
        s += w.name;
        s += ';';
        s += w.note;
        return s;
    }

    inline String encodeDelete(uint16_t id) {
        String s;
        s += PREFIX;
        s += KIND;
        s += hex4(id);
        s += ";del";
        return s;
    }

    // Reads a waypoint text into `w` (id, position, expiry, icon, name, note;
    // the caller fills author, to and heardAtMs)
    inline Kind parse(const String& text, RealMeshWaypoint& w) {
        if (!isWaypointText(text)) return NOT_WAYPOINT;
        String body = text.substring(2);
        int semi = body.indexOf(';');
        if (semi != 4) return BAD;
        RealMeshWaypoint out;
        if (!parseHex4(body.substring(0, 4), out.id)) return BAD;
        String rest = body.substring(5);
        if (rest == "del") {
            w = out;
            return DELETE;
        }
        // Six fields; the note is the rest and may hold ';'
        String field[5];
        size_t from = 0;
        for (int f = 0; f < 5; f++) {
            int at = rest.indexOf(';', from);
            if (at < 0) return BAD;
            field[f] = rest.substring(from, (size_t)at);
            from = (size_t)at + 1;
        }
        out.note = rest.substring(from);
        int64_t lat, lon, expires;
        if (!parseInt(field[0], lat) || !parseInt(field[1], lon) || !parseInt(field[2], expires)) return BAD;
        if (lat < -MAX_LAT || lat > MAX_LAT || lon < -MAX_LON || lon > MAX_LON) return BAD;
        if (expires < 0 || expires > 0xFFFFFFFFLL) return BAD;
        if (field[3].length() != 1) return BAD;
        out.lat = (int32_t)lat;
        out.lon = (int32_t)lon;
        out.expires = (uint32_t)expires;
        out.icon = field[3][0];
        out.name = field[4];
        if (problem(out).length()) return BAD;
        w = out;
        return ADD;
    }
}

class RealMeshWaypointStore {
public:
    static const size_t MAX_POINTS = 32;
    static const size_t MAX_PER_AUTHOR = 8;

    enum Result : uint8_t {
        ADDED = 0,
        UPDATED = 1,
        DELETED = 2,
        IGNORED = 3,      // expired already, or a delete of something we don't have
        REFUSED = 4,      // the author already has MAX_PER_AUTHOR, or everything kept is our own
    };

    // Puts in a waypoint heard from the mesh or made here. `nowUnix` is 0
    // when the node doesn't know the time; expiry then waits.
    Result put(const RealMeshWaypoint& w, uint32_t nowUnix) {
        if (w.expires && nowUnix && w.expires <= nowUnix) {
            // Moving a point into the past is the same as deleting it
            return remove(w.author, w.id) ? DELETED : IGNORED;
        }
        int at = find(w.author, w.id);
        if (at >= 0) {
            points[at] = w;
            dirty = true;
            return UPDATED;
        }
        if (countBy(w.author) >= MAX_PER_AUTHOR) return REFUSED;
        if (points.size() >= MAX_POINTS) {
            // Make room: the one heard longest ago that isn't ours
            int oldest = -1;
            for (size_t i = 0; i < points.size(); i++) {
                if (points[i].author == owner) continue;
                if (oldest < 0 || (int32_t)(points[i].heardAtMs - points[oldest].heardAtMs) < 0) oldest = (int)i;
            }
            if (oldest < 0) return REFUSED;
            points.erase(points.begin() + oldest);
        }
        points.push_back(w);
        dirty = true;
        return ADDED;
    }

    // Only the author's own delete counts
    bool remove(const String& author, uint16_t id) {
        int at = find(author, id);
        if (at < 0) return false;
        points.erase(points.begin() + at);
        dirty = true;
        return true;
    }

    // Drops points whose time has passed; returns how many
    size_t expire(uint32_t nowUnix) {
        if (!nowUnix) return 0;
        size_t before = points.size();
        for (size_t i = points.size(); i-- > 0;) {
            if (points[i].expires && points[i].expires <= nowUnix) points.erase(points.begin() + i);
        }
        if (points.size() != before) dirty = true;
        return before - points.size();
    }

    void clear() {
        if (!points.empty()) dirty = true;
        points.clear();
    }

    const std::vector<RealMeshWaypoint>& all() const { return points; }
    const RealMeshWaypoint* get(const String& author, uint16_t id) const {
        int at = find(author, id);
        return at < 0 ? nullptr : &points[at];
    }

    // An id this node has not used yet for its own points
    uint16_t freeId(uint32_t seed) const {
        uint16_t id = (uint16_t)(seed ? seed : 1);
        for (size_t tries = 0; tries < 65536; tries++, id++) {
            if (id && find(owner, id) < 0) return id;
        }
        return 1;
    }

    size_t countBy(const String& author) const {
        size_t n = 0;
        for (const auto& p : points) if (p.author == author) n++;
        return n;
    }

    // One line per point: author TAB to TAB the waypoint text without ESC 'W'.
    // How long ago a point was heard is not kept across a restart.
    String serialize() const {
        String out;
        for (const auto& p : points) {
            out += p.author;
            out += '\t';
            out += p.to;
            out += '\t';
            out += RealMeshWaypointText::encode(p).substring(2);
            out += '\n';
        }
        return out;
    }

    void deserialize(const String& data, uint32_t nowMs) {
        points.clear();
        size_t from = 0;
        while (from < data.length() && points.size() < MAX_POINTS) {
            int end = data.indexOf('\n', from);
            if (end < 0) end = (int)data.length();
            String line = data.substring(from, (size_t)end);
            from = (size_t)end + 1;
            int tab1 = line.indexOf('\t');
            int tab2 = tab1 < 0 ? -1 : line.indexOf('\t', (size_t)tab1 + 1);
            if (tab2 < 0) continue;
            String text;
            text += RealMeshWaypointText::PREFIX;
            text += RealMeshWaypointText::KIND;
            text += line.substring((size_t)tab2 + 1);
            RealMeshWaypoint w;
            if (RealMeshWaypointText::parse(text, w) != RealMeshWaypointText::ADD) continue;
            w.author = line.substring(0, (size_t)tab1);
            w.to = line.substring((size_t)tab1 + 1, (size_t)tab2);
            if (w.author.isEmpty() || w.author.indexOf('@') < 0 || find(w.author, w.id) >= 0) continue;
            if (countBy(w.author) >= MAX_PER_AUTHOR) continue;
            w.heardAtMs = nowMs;
            points.push_back(w);
        }
        dirty = false;
    }

    bool changed() const { return dirty; }
    void markSaved() { dirty = false; }

    String owner;   // this node's address: its own points are never pushed out

private:
    std::vector<RealMeshWaypoint> points;
    bool dirty = false;

    int find(const String& author, uint16_t id) const {
        for (size_t i = 0; i < points.size(); i++) {
            if (points[i].id == id && points[i].author == author) return (int)i;
        }
        return -1;
    }
};
