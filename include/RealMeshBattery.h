#ifndef REALMESH_BATTERY_H
#define REALMESH_BATTERY_H

#include <stdint.h>

// Battery level of the node's LiPo cell.
//
// The Heltec Wireless Paper measures the cell through a divider on
// BATTERY_PIN that is switched on with ADC_CTRL. Board revisions differ in
// which level of ADC_CTRL switches the divider on, so begin() tries both
// and keeps the one that gives a believable cell voltage.

#define RM_BATTERY_READ_INTERVAL_MS   30000UL   // how often the cell is measured
#define RM_BATTERY_REDETECT_MS        300000UL  // look for a cell again when none was found
#define RM_BATTERY_MIN_VALID_MV       2500      // below this there is no cell (or the divider is off)
#define RM_BATTERY_MAX_VALID_MV       4600      // above this the reading is not a LiPo cell
#define RM_BATTERY_LOW_PERCENT        20        // warn the user
#define RM_BATTERY_CRITICAL_PERCENT   8         // warn again, the node will stop soon
#define RM_BATTERY_HYSTERESIS_PERCENT 5         // level must rise this much to clear a warning

enum BatteryLevel : uint8_t {
    BATTERY_OK = 0,
    BATTERY_LOW = 1,
    BATTERY_CRITICAL = 2,
};

// State of charge of a resting single LiPo cell, from its voltage.
inline uint8_t lipoPercentFromMv(uint32_t mv) {
    static const uint16_t curve[][2] = {
        {4200, 100}, {4100, 90}, {4000, 80}, {3920, 70}, {3850, 60}, {3800, 50},
        {3750, 40},  {3710, 30}, {3670, 20}, {3610, 10}, {3500, 5},  {3300, 0},
    };
    const int n = sizeof(curve) / sizeof(curve[0]);
    if (mv >= curve[0][0]) return 100;
    if (mv <= curve[n - 1][0]) return 0;
    for (int i = 1; i < n; i++) {
        if (mv >= curve[i][0]) {
            uint32_t hiMv = curve[i - 1][0], loMv = curve[i][0];
            uint32_t hiP = curve[i - 1][1], loP = curve[i][1];
            return (uint8_t)(loP + (mv - loMv) * (hiP - loP) / (hiMv - loMv));
        }
    }
    return 0;
}

// Next warning level for a new percentage. Warnings clear only after the
// level climbs RM_BATTERY_HYSTERESIS_PERCENT above the threshold, so a
// reading that wobbles around 20% doesn't warn over and over.
inline BatteryLevel nextBatteryLevel(BatteryLevel current, uint8_t percent) {
    if (percent <= RM_BATTERY_CRITICAL_PERCENT) return BATTERY_CRITICAL;
    if (percent <= RM_BATTERY_LOW_PERCENT) {
        if (current == BATTERY_CRITICAL &&
            percent <= RM_BATTERY_CRITICAL_PERCENT + RM_BATTERY_HYSTERESIS_PERCENT) {
            return BATTERY_CRITICAL;
        }
        return BATTERY_LOW;
    }
    if (current != BATTERY_OK && percent <= RM_BATTERY_LOW_PERCENT + RM_BATTERY_HYSTERESIS_PERCENT) {
        return BATTERY_LOW;
    }
    return BATTERY_OK;
}

// Smooths readings: the first one is taken as is, later ones move a quarter
// of the way, so one noisy sample can't trigger a warning.
class BatteryFilter {
public:
    uint32_t add(uint32_t mv) {
        if (value_ == 0) value_ = mv;
        else value_ = (value_ * 3 + mv + 2) / 4;
        return value_;
    }
    void reset() { value_ = 0; }
    uint32_t value() const { return value_; }

private:
    uint32_t value_ = 0;
};

#ifdef ARDUINO
#include <functional>

class RealMeshBattery {
public:
    // Called when the warning level changes (also back to BATTERY_OK).
    typedef std::function<void(BatteryLevel level, uint8_t percent, uint32_t mv)> LevelCallback;

    static RealMeshBattery& instance();

    void begin();
    void loop();
    void onLevelChange(LevelCallback cb) { callback_ = cb; }

    bool present() const { return present_; }
    uint32_t millivolts() const { return filter_.value(); }
    uint8_t percent() const { return percent_; }
    BatteryLevel level() const { return level_; }
    const char* levelName() const;

private:
    RealMeshBattery() {}
    uint32_t readMv(bool ctrlOn);
    void detect();
    void measure();

    bool present_ = false;
    bool ctrlActiveHigh_ = true;
    uint8_t percent_ = 0;
    BatteryLevel level_ = BATTERY_OK;
    BatteryFilter filter_;
    unsigned long lastRead_ = 0;
    unsigned long lastDetect_ = 0;
    LevelCallback callback_;
};
#endif

#endif
