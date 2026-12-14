#include <Arduino.h>
#include "RealMeshBattery.h"
#include "RealMeshConfig.h"

#ifndef ADC_MULTIPLIER
#define ADC_MULTIPLIER 2
#endif

RealMeshBattery& RealMeshBattery::instance() {
    static RealMeshBattery battery;
    return battery;
}

const char* RealMeshBattery::levelName() const {
    switch (level_) {
        case BATTERY_LOW: return "low";
        case BATTERY_CRITICAL: return "critical";
        default: return "ok";
    }
}

uint32_t RealMeshBattery::readMv(bool ctrlLevel) {
#if defined(BATTERY_PIN) && defined(ADC_CTRL)
    pinMode(ADC_CTRL, OUTPUT);
    digitalWrite(ADC_CTRL, ctrlLevel ? HIGH : LOW);
    delay(10);  // let the divider settle
    uint32_t sum = 0;
    const int samples = 8;
    for (int i = 0; i < samples; i++) {
        sum += analogReadMilliVolts(BATTERY_PIN);
    }
    // Leave the divider off between readings so it doesn't drain the cell
    digitalWrite(ADC_CTRL, ctrlActiveHigh_ ? LOW : HIGH);
    return (uint32_t)((sum / samples) * ADC_MULTIPLIER);
#else
    (void)ctrlLevel;
    return 0;
#endif
}

void RealMeshBattery::detect() {
    lastDetect_ = millis();
    uint32_t high = readMv(true);
    uint32_t low = readMv(false);
    bool highOk = high >= RM_BATTERY_MIN_VALID_MV && high <= RM_BATTERY_MAX_VALID_MV;
    bool lowOk = low >= RM_BATTERY_MIN_VALID_MV && low <= RM_BATTERY_MAX_VALID_MV;

    Serial.printf("[BATTERY] ADC_CTRL high: %u mV, low: %u mV\n", (unsigned)high, (unsigned)low);
    if (!highOk && !lowOk) {
        present_ = false;
        Serial.println("[BATTERY] No battery found (running from USB?)");
        return;
    }
    // When both look valid, the switched-on divider gives the higher reading
    ctrlActiveHigh_ = highOk && (!lowOk || high >= low);
    present_ = true;
    filter_.reset();
    Serial.printf("[BATTERY] Divider switched on with ADC_CTRL %s\n", ctrlActiveHigh_ ? "HIGH" : "LOW");
}

void RealMeshBattery::begin() {
#if defined(BATTERY_PIN)
    analogSetPinAttenuation(BATTERY_PIN, ADC_11db);
#endif
    detect();
    if (present_) measure();
}

void RealMeshBattery::measure() {
    lastRead_ = millis();
    uint32_t mv = readMv(ctrlActiveHigh_);
    if (mv < RM_BATTERY_MIN_VALID_MV || mv > RM_BATTERY_MAX_VALID_MV) {
        // The cell was removed, or the board runs from USB only
        present_ = false;
        return;
    }
    percent_ = lipoPercentFromMv(filter_.add(mv));
    BatteryLevel next = nextBatteryLevel(level_, percent_);
    if (next != level_) {
        level_ = next;
        Serial.printf("[BATTERY] %u%% (%u mV), level %s\n", percent_, (unsigned)filter_.value(), levelName());
        if (callback_) callback_(level_, percent_, filter_.value());
    }
}

void RealMeshBattery::loop() {
    unsigned long now = millis();
    if (!present_) {
        if (now - lastDetect_ >= RM_BATTERY_REDETECT_MS) {
            detect();
            if (present_) measure();
        }
        return;
    }
    if (now - lastRead_ >= RM_BATTERY_READ_INTERVAL_MS) {
        measure();
    }
}
