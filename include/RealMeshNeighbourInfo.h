#pragma once

// Neighbour info (0.15.0): "which nodes do you hear directly, and how well?"
// asked of any node, so the app can draw the mesh as a map of links.
//
// Like waypoints it rides on a direct message, so it reaches nodes many hops
// away with the usual delivery and encryption. The texts start with ESC 'N',
// which typed text never does, and are never shown as chat:
//
//   ESC 'N' '?'                                     the question
//   ESC 'N' '=' <role> ';' <entry> ',' <entry> ...  the answer
//   entry: <address> ':' <snr in tenths of dB> ':' <rssi> ':' <minutes since heard>
//
// role is 'c' (client) or 'b' (backbone). A node answers with at most 16
// neighbours heard in the last two hours, best signal first, and never more
// than 300 bytes. It answers the same asker at most once a minute, and never
// answers an answer, so two nodes cannot keep each other talking. The owner
// can turn answering off (CLI "nbinfo off"); the question is then ignored.

#include <Arduino.h>
#include <stdint.h>
#include <algorithm>
#include <vector>

namespace RealMeshNeighbourInfo {
    const char PREFIX = 0x1B;
    const char KIND = 'N';
    const char ASK = '?';
    const char ANSWER = '=';
    const size_t MAX_ENTRIES = 16;
    const size_t MAX_BYTES = 300;
    const uint32_t MAX_AGE_MS = 2UL * 3600UL * 1000UL;
    const uint32_t ANSWER_GAP_MS = 60UL * 1000UL;
    const size_t MAX_ASKERS = 8;

    struct Entry {
        String address;
        int16_t snrTenths = 0;   // dB * 10
        int16_t rssi = 0;
        uint16_t ageMin = 0;
    };

    struct Answer {
        bool backbone = false;
        std::vector<Entry> entries;
    };

    inline bool isNeighbourText(const String& text) {
        return text.length() >= 3 && text[0] == PREFIX && text[1] == KIND;
    }

    inline bool isQuestion(const String& text) {
        return text.length() == 3 && isNeighbourText(text) && text[2] == ASK;
    }

    inline String question() {
        String s;
        s += PREFIX;
        s += KIND;
        s += ASK;
        return s;
    }

    // `entries` in any order; the best signal goes first and the list is cut
    // to what fits
    inline String answer(bool backbone, std::vector<Entry> entries) {
        std::stable_sort(entries.begin(), entries.end(),
                         [](const Entry& a, const Entry& b) { return a.snrTenths > b.snrTenths; });
        String s;
        s += PREFIX;
        s += KIND;
        s += ANSWER;
        s += backbone ? 'b' : 'c';
        s += ';';
        size_t count = 0;
        for (const Entry& e : entries) {
            if (count >= MAX_ENTRIES) break;
            if (e.address.isEmpty() || e.address.indexOf(':') >= 0 || e.address.indexOf(',') >= 0) continue;
            String item;
            if (count) item += ',';
            item += e.address;
            item += ':';
            item += String((int)e.snrTenths);
            item += ':';
            item += String((int)e.rssi);
            item += ':';
            item += String((unsigned)e.ageMin);
            if (s.length() + item.length() > MAX_BYTES) break;
            s += item;
            count++;
        }
        return s;
    }

    inline bool parseNumber(const String& s, long minimum, long maximum, long& out) {
        size_t i = 0;
        bool negative = false;
        if (s.length() && s[0] == '-') { negative = true; i = 1; }
        if (i >= s.length() || s.length() - i > 6) return false;
        long v = 0;
        for (; i < s.length(); i++) {
            if (s[i] < '0' || s[i] > '9') return false;
            v = v * 10 + (s[i] - '0');
        }
        if (negative) v = -v;
        if (v < minimum || v > maximum) return false;
        out = v;
        return true;
    }

    // False when the text is not a well formed answer
    inline bool parseAnswer(const String& text, Answer& out) {
        if (!isNeighbourText(text) || text[2] != ANSWER || text.length() < 5 || text[4] != ';') return false;
        Answer a;
        if (text[3] == 'b') a.backbone = true;
        else if (text[3] != 'c') return false;
        String body = text.substring(5);
        if (body.length() && body[body.length() - 1] == ',') return false;
        size_t from = 0;
        while (from < body.length()) {
            int end = body.indexOf(',', from);
            if (end < 0) end = (int)body.length();
            String item = body.substring(from, (size_t)end);
            from = (size_t)end + 1;
            int c1 = item.indexOf(':');
            int c2 = c1 < 0 ? -1 : item.indexOf(':', (size_t)c1 + 1);
            int c3 = c2 < 0 ? -1 : item.indexOf(':', (size_t)c2 + 1);
            if (c3 < 0 || item.indexOf(':', (size_t)c3 + 1) >= 0) return false;
            Entry e;
            e.address = item.substring(0, (size_t)c1);
            long snr, rssi, age;
            if (e.address.indexOf('@') <= 0) return false;
            if (!parseNumber(item.substring((size_t)c1 + 1, (size_t)c2), -500, 500, snr)) return false;
            if (!parseNumber(item.substring((size_t)c2 + 1, (size_t)c3), -200, 0, rssi)) return false;
            if (!parseNumber(item.substring((size_t)c3 + 1), 0, 65535, age)) return false;
            e.snrTenths = (int16_t)snr;
            e.rssi = (int16_t)rssi;
            e.ageMin = (uint16_t)age;
            a.entries.push_back(e);
            if (a.entries.size() > MAX_ENTRIES) return false;
        }
        out = a;
        return true;
    }

    // Decides whether a question gets an answer: off, or the same asker
    // again within a minute, stays silent
    class Guard {
    public:
        bool enabled = true;
        uint32_t answered = 0;
        uint32_t refused = 0;

        bool allow(const String& asker, uint32_t nowMs) {
            if (!enabled) { refused++; return false; }
            for (auto& a : askers) {
                if (a.address == asker) {
                    if (nowMs - a.atMs < ANSWER_GAP_MS) { refused++; return false; }
                    a.atMs = nowMs;
                    answered++;
                    return true;
                }
            }
            if (askers.size() >= MAX_ASKERS) {
                // Forget whoever asked longest ago
                size_t oldest = 0;
                for (size_t i = 1; i < askers.size(); i++) {
                    if ((int32_t)(askers[i].atMs - askers[oldest].atMs) < 0) oldest = i;
                }
                askers.erase(askers.begin() + oldest);
            }
            askers.push_back({asker, nowMs});
            answered++;
            return true;
        }

    private:
        struct Asker {
            String address;
            uint32_t atMs;
        };
        std::vector<Asker> askers;
    };
}
