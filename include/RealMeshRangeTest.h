#pragma once

// Range test: a series of traceroutes to one node at a fixed interval, to see
// how far a link reaches and how many packets get through. Runs only when
// asked (from the app or the 'range' command), so the air stays quiet
// otherwise. Each probe is an ordinary trace; see RealMeshRouter::sendTrace.

#include <Arduino.h>
#include <stdint.h>
#include <vector>
#include <algorithm>

struct RangeTestStats {
    uint16_t sent = 0;
    uint16_t answered = 0;
    int16_t minRssi = 0;
    int16_t maxRssi = 0;
    int32_t sumRssi = 0;
    float sumSnr = 0;

    void record(bool ok, int16_t rssi, float snr) {
        sent++;
        if (!ok) return;
        if (answered == 0) {
            minRssi = maxRssi = rssi;
        } else {
            minRssi = std::min(minRssi, rssi);
            maxRssi = std::max(maxRssi, rssi);
        }
        answered++;
        sumRssi += rssi;
        sumSnr += snr;
    }
    uint8_t lossPercent() const {
        return sent == 0 ? 0 : (uint8_t)((uint32_t)(sent - answered) * 100 / sent);
    }
    int16_t avgRssi() const { return answered ? (int16_t)(sumRssi / answered) : 0; }
    float avgSnr() const { return answered ? sumSnr / answered : 0; }
};

class RealMeshRangeTest {
public:
    static constexpr uint16_t MAX_COUNT = 100;
    static constexpr uint32_t MIN_INTERVAL_MS = 10000;
    static constexpr uint32_t MAX_INTERVAL_MS = 600000;

    // Starts a new test (replacing one that runs). Count and interval are
    // clamped to sensible limits; the first probe goes out at once.
    void start(const String& target, uint16_t count, uint32_t intervalMs, uint32_t nowMs) {
        target_ = target;
        count_ = std::max<uint16_t>(1, std::min<uint16_t>(count, MAX_COUNT));
        intervalMs_ = std::max(MIN_INTERVAL_MS, std::min(intervalMs, MAX_INTERVAL_MS));
        stats_ = RangeTestStats();
        probesStarted_ = 0;
        outstanding_.clear();
        nextAtMs_ = nowMs;
        active_ = true;
    }
    void stop() {
        active_ = false;
        outstanding_.clear();
    }

    bool active() const { return active_; }
    const String& target() const { return target_; }
    uint16_t count() const { return count_; }
    uint32_t intervalMs() const { return intervalMs_; }
    uint16_t probesStarted() const { return probesStarted_; }
    const RangeTestStats& stats() const { return stats_; }

    // True when the next probe should be sent now
    bool due(uint32_t nowMs) const {
        return active_ && probesStarted_ < count_ && (int32_t)(nowMs - nextAtMs_) >= 0;
    }

    // A probe went out as trace `traceId` (0 = it could not be sent, which
    // counts as lost). Returns the probe's number, from 1.
    uint16_t probeStarted(uint32_t traceId, uint32_t nowMs) {
        probesStarted_++;
        nextAtMs_ = nowMs + intervalMs_;
        if (traceId) {
            outstanding_.push_back(traceId);
        } else {
            stats_.record(false, 0, 0);
        }
        return probesStarted_;
    }

    bool owns(uint32_t traceId) const {
        return std::find(outstanding_.begin(), outstanding_.end(), traceId) != outstanding_.end();
    }

    // Result of a probe. Returns false if the trace wasn't one of ours.
    bool probeFinished(uint32_t traceId, bool ok, int16_t rssi, float snr) {
        auto it = std::find(outstanding_.begin(), outstanding_.end(), traceId);
        if (it == outstanding_.end()) return false;
        outstanding_.erase(it);
        stats_.record(ok, rssi, snr);
        return true;
    }

    // All probes sent and answered (or timed out)
    bool finished() const {
        return active_ && probesStarted_ >= count_ && outstanding_.empty();
    }

private:
    bool active_ = false;
    String target_;
    uint16_t count_ = 0;
    uint32_t intervalMs_ = 30000;
    uint16_t probesStarted_ = 0;
    uint32_t nextAtMs_ = 0;
    std::vector<uint32_t> outstanding_;
    RangeTestStats stats_;
};
