#ifndef REALMESH_NOISE_FLOOR_H
#define REALMESH_NOISE_FLOOR_H

#include <stddef.h>
#include <stdint.h>

// The radio's background level, from RSSI readings taken while nothing is
// being received. A reading can still catch someone else's packet (LoRa
// sits below the noise), so the floor is a low quantile of the recent
// readings, not their average: a busy channel doesn't lift it, a noisy
// neighbourhood (a bad power supply, a nearby transmitter) does.
class RealMeshNoiseFloor {
public:
    static const size_t SAMPLES = 32;

    // A reading in dBm; impossible ones are ignored
    void add(float dbm) {
        if (dbm < -160.0f || dbm > 0.0f) return;
        samples_[next_] = dbm;
        next_ = (next_ + 1) % SAMPLES;
        if (count_ < SAMPLES) count_++;
    }

    size_t count() const { return count_; }
    bool known() const { return count_ >= 4; }

    // The reading a quarter of the samples are below (dBm), 0 if unknown
    float floor() const {
        if (!known()) return 0.0f;
        float sorted[SAMPLES];
        for (size_t i = 0; i < count_; i++) sorted[i] = samples_[i];
        for (size_t i = 1; i < count_; i++) {   // insertion sort: 32 at most
            float v = sorted[i];
            size_t j = i;
            while (j > 0 && sorted[j - 1] > v) { sorted[j] = sorted[j - 1]; j--; }
            sorted[j] = v;
        }
        return sorted[count_ / 4];
    }

private:
    float samples_[SAMPLES] = {};
    size_t next_ = 0;
    size_t count_ = 0;
};

#endif
