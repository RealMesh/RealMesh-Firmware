#pragma once

// Radio regions: where the node may transmit, how strongly and how often.
// Every node in a network must use the same region (and radio profile).
// The Heltec Wireless Paper sold for 868/915 MHz covers all of these.
//
// EU_868 follows ETSI EN 300 220 sub-band 869.40-869.65 MHz: up to 500 mW
// ERP and 10% duty cycle; the node keeps 9% to stay clear of the edge. The
// others have no duty limit in law; the node keeps a fair share of the
// channel anyway. Owners should still check their local rules.

#include <stdint.h>
#include <string.h>
#include <strings.h>

enum RadioRegion : uint8_t {
    REGION_EU_868 = 0,
    REGION_US_915 = 1,
    REGION_ANZ_915 = 2,
    REGION_IN_865 = 3,
    REGION_COUNT
};

struct RegionInfo {
    const char* name;
    float frequencyMHz;
    int8_t maxTxPowerDbm;   // conducted, at the chip; antenna gain adds to it
    uint8_t dutyPercent;    // share of every hour the node may transmit
    bool legalDutyLimit;    // the percent above comes from law, not fair use
};

inline const RegionInfo& regionInfo(uint8_t region) {
    static const RegionInfo table[REGION_COUNT] = {
        {"EU_868", 869.525f, 22, 9, true},
        {"US_915", 906.875f, 22, 25, false},
        {"ANZ_915", 919.875f, 22, 25, false},
        {"IN_865", 866.375f, 22, 25, false},
    };
    return table[region < REGION_COUNT ? region : (uint8_t)REGION_EU_868];
}

inline const char* regionName(uint8_t region) { return regionInfo(region).name; }

// -1 when the name is not a known region
inline int regionFromName(const char* name) {
    if (!name) return -1;
    for (uint8_t r = 0; r < REGION_COUNT; r++) {
        if (strcasecmp(name, regionInfo(r).name) == 0) return r;
    }
    return -1;
}

// The power the radio may actually use in a region
inline int8_t clampTxPowerToRegion(int8_t dbm, uint8_t region) {
    int8_t max = regionInfo(region).maxTxPowerDbm;
    return dbm > max ? max : dbm;
}
