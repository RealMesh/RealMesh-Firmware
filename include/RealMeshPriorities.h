#pragma once
// Per-type priorities (DESIGN.md "Конфигурабилни приоритети"): each node
// can choose how its own kinds of traffic queue against each other, and a
// backbone node chooses how high a priority it carries out of the sender's
// own subdomain. SOS (255) and "important" direct messages (200+, asked
// per message) are not set here: the defaults stay below 200, so an
// ordinary message never looks important to the receiver.
#include <Arduino.h>
#include "RealMeshTypes.h"

struct RealMeshPriorities {
    static const uint8_t TYPE_MIN = 1;
    static const uint8_t TYPE_MAX = 199;          // below PRIORITY_IMPORTANT
    static const uint8_t DIRECT_MIN = PRIORITY_PUBLIC;
    static const uint8_t CAP_MIN = PRIORITY_PUBLIC;
    static const uint8_t CAP_MAX = PRIORITY_USER_MAX;

    uint8_t publicMsg = PRIORITY_PUBLIC;          // svet
    uint8_t channel = PRIORITY_PUBLIC;            // private channels
    uint8_t direct = PRIORITY_DIRECT;             // direct messages not marked important
    uint8_t announce = PRIORITY_CONTROL;          // our announces (telemetry, position)
    uint8_t globalCap = 128;                      // backbone: highest priority carried out of the sender's subdomain

    static uint8_t clampTo(int v, int lo, int hi) { return (uint8_t)(v < lo ? lo : v > hi ? hi : v); }

    // Brings every value into its allowed range
    void clamp() {
        publicMsg = clampTo(publicMsg, TYPE_MIN, TYPE_MAX);
        channel = clampTo(channel, TYPE_MIN, TYPE_MAX);
        direct = clampTo(direct, DIRECT_MIN, TYPE_MAX);
        announce = clampTo(announce, TYPE_MIN, TYPE_MAX);
        globalCap = clampTo(globalCap, CAP_MIN, CAP_MAX);
    }

    bool isDefault() const {
        RealMeshPriorities d;
        return publicMsg == d.publicMsg && channel == d.channel && direct == d.direct &&
               announce == d.announce && globalCap == d.globalCap;
    }

    bool operator==(const RealMeshPriorities& o) const {
        return publicMsg == o.publicMsg && channel == o.channel && direct == o.direct &&
               announce == o.announce && globalCap == o.globalCap;
    }

    // "public,channel,direct,announce,globalCap", as kept in NVS
    String serialize() const {
        char buf[32];
        snprintf(buf, sizeof(buf), "%u,%u,%u,%u,%u", publicMsg, channel, direct, announce, globalCap);
        return String(buf);
    }

    // Anything unreadable leaves the defaults; values are clamped
    static RealMeshPriorities deserialize(const String& text) {
        int v[5] = {0, 0, 0, 0, 0};
        int n = 0, digits = 0;
        for (size_t i = 0; i <= text.length(); i++) {
            char ch = i < text.length() ? text[i] : ',';
            if (ch >= '0' && ch <= '9') {
                if (n >= 5 || ++digits > 3) return RealMeshPriorities();
                v[n] = v[n] * 10 + (ch - '0');
            } else if (ch == ',') {
                if (digits == 0) return RealMeshPriorities();
                n++;
                digits = 0;
            } else {
                return RealMeshPriorities();
            }
        }
        if (n != 5) return RealMeshPriorities();
        RealMeshPriorities p;
        p.publicMsg = clampTo(v[0], 0, 255);
        p.channel = clampTo(v[1], 0, 255);
        p.direct = clampTo(v[2], 0, 255);
        p.announce = clampTo(v[3], 0, 255);
        p.globalCap = clampTo(v[4], 0, 255);
        p.clamp();
        return p;
    }
};
