#ifndef REALMESH_AIRTIME_H
#define REALMESH_AIRTIME_H

#include <stdint.h>
#include <stddef.h>
#include <math.h>
#include "RealMeshConfig.h"

// ============================================================================
// LoRa airtime and duty-cycle budget
// ============================================================================

// Time on air of one LoRa packet, in milliseconds (Semtech AN1200.13 / SX1262
// datasheet formula). Explicit header, low data rate optimisation switched on
// automatically when a symbol lasts 16 ms or more, as RadioLib does.
inline uint32_t loraAirtimeMs(size_t payloadBytes,
                              uint8_t spreadingFactor = RM_SPREADING_FACTOR,
                              float bandwidthKHz = RM_BANDWIDTH_KHZ,
                              uint8_t codingRate = RM_CODING_RATE,      // 5..8 for 4/5..4/8
                              uint16_t preambleSymbols = RM_PREAMBLE_LENGTH,
                              bool crcOn = true) {
    const double symbolMs = (double)(1UL << spreadingFactor) / bandwidthKHz;
    const int lowDataRate = symbolMs >= 16.0 ? 1 : 0;
    const int crc = crcOn ? 1 : 0;
    const int header = 0;  // 0 = explicit header

    double numerator = 8.0 * payloadBytes - 4.0 * spreadingFactor + 28 + 16 * crc - 20 * header;
    double denominator = 4.0 * (spreadingFactor - 2 * lowDataRate);
    double payloadSymbols = 8 + fmax(ceil(numerator / denominator) * codingRate, 0.0);
    double preambleMs = (preambleSymbols + 4.25) * symbolMs;

    return (uint32_t)ceil(preambleMs + payloadSymbols * symbolMs);
}

// How much of the last hour this node has spent transmitting. Time is kept
// in one-minute buckets, so the budget is enforced over a sliding window with
// one-minute resolution using a fixed, small amount of memory.
class RealMeshDutyCycle {
public:
    static const uint8_t BUCKETS = 60;

    explicit RealMeshDutyCycle(uint8_t percent = RM_DUTY_CYCLE_PERCENT,
                               uint32_t windowMs = RM_DUTY_CYCLE_WINDOW_MS)
        : percent(percent), windowMs(windowMs) {
        clear();
    }

    // The region decides the share (see RealMeshRegion.h)
    void setPercent(uint8_t p) { percent = p > 100 ? 100 : p; }
    uint8_t getPercent() const { return percent; }

    void clear() {
        for (uint8_t i = 0; i < BUCKETS; i++) {
            bucketStart[i] = 0;
            bucketUsedMs[i] = 0;
            bucketValid[i] = false;
        }
    }

    // Total airtime the window allows (e.g. 9% of an hour = 324 s)
    uint32_t budgetMs() const {
        return (uint32_t)((uint64_t)windowMs * percent / 100);
    }

    uint32_t usedMs(uint32_t nowMs) const {
        uint32_t used = 0;
        for (uint8_t i = 0; i < BUCKETS; i++) {
            if (bucketValid[i] && (nowMs - bucketStart[i]) < windowMs) {
                used += bucketUsedMs[i];
            }
        }
        return used;
    }

    // Percent of the budget already spent, 0-100
    uint8_t loadPercent(uint32_t nowMs) const {
        uint32_t budget = budgetMs();
        if (budget == 0) return 100;
        uint32_t used = usedMs(nowMs);
        return used >= budget ? 100 : (uint8_t)((uint64_t)used * 100 / budget);
    }

    bool canTransmit(uint32_t nowMs, uint32_t airtimeMs) const {
        return usedMs(nowMs) + airtimeMs <= budgetMs();
    }

    void record(uint32_t nowMs, uint32_t airtimeMs) {
        uint32_t bucketLen = windowMs / BUCKETS;
        uint32_t slotStart = nowMs - (nowMs % bucketLen);
        uint8_t index = (uint8_t)((nowMs / bucketLen) % BUCKETS);
        if (!bucketValid[index] || bucketStart[index] != slotStart) {
            bucketStart[index] = slotStart;
            bucketUsedMs[index] = 0;
            bucketValid[index] = true;
        }
        bucketUsedMs[index] += airtimeMs;
    }

private:
    uint8_t percent;
    uint32_t windowMs;
    uint32_t bucketStart[BUCKETS];
    uint32_t bucketUsedMs[BUCKETS];
    bool bucketValid[BUCKETS];
};

#endif // REALMESH_AIRTIME_H
