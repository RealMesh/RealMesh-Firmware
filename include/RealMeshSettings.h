#pragma once

// Settings the user can change from the app, kept in flash (NVS) so they
// survive a restart, plus the phone's last known position for SOS.

#include <Arduino.h>
#include "RealMeshConfig.h"
#include "RealMeshRegion.h"

// Radio profiles. Every node in a network must use the same one, otherwise
// they can't hear each other. Slower profiles reach further.
enum RadioProfile : uint8_t {
    RADIO_PROFILE_LONG = 0,     // SF12, BW125: furthest, slowest (default)
    RADIO_PROFILE_MEDIUM = 1,   // SF10, BW125: about 4x less airtime
    RADIO_PROFILE_FAST = 2,     // SF9,  BW125: about 8x less airtime
    RADIO_PROFILE_COUNT
};

inline uint8_t radioProfileSpreadingFactor(uint8_t profile) {
    switch (profile) {
        case RADIO_PROFILE_MEDIUM: return 10;
        case RADIO_PROFILE_FAST: return 9;
        default: return 12;
    }
}

// The phone must enter this 6-digit PIN once when it pairs with the node.
// Shown on the node's info screen and printed on the serial console.
inline bool isValidBlePin(uint32_t pin) { return pin >= 100000 && pin <= 999999; }
inline uint32_t blePinFromRandom(uint32_t random) { return 100000 + random % 900000; }

inline const char* radioProfileName(uint8_t profile) {
    switch (profile) {
        case RADIO_PROFILE_MEDIUM: return "medium";
        case RADIO_PROFILE_FAST: return "fast";
        default: return "long";
    }
}

class RealMeshSettings {
public:
    static RealMeshSettings& instance();

    void load();

    // Radio: applied at the next start (the radio is set up once at boot)
    uint8_t radioProfile() const { return radioProfile_; }
    uint8_t activeRadioProfile() const { return activeRadioProfile_; }
    bool setRadioProfile(uint8_t profile);
    // Power as stored; the radio uses it capped to the region's limit
    int8_t txPower() const { return txPower_; }
    int8_t effectiveTxPower() const { return clampTxPowerToRegion(txPower_, activeRegion_); }

    // Region: frequency, power limit and duty cycle. Applied at the next
    // start, like the radio profile.
    uint8_t region() const { return region_; }
    uint8_t activeRegion() const { return activeRegion_; }
    bool setRegion(uint8_t region);
    bool setTxPower(int8_t dbm);
    // Call once the radio has been set up with the stored profile
    void markRadioProfileActive() { activeRadioProfile_ = radioProfile_; activeRegion_ = region_; }

    // Stationary nodes (on a roof, at home) relay more and announce themselves as hubs
    bool stationary() const { return stationary_; }
    bool setStationary(bool stationary);

    // Last position the phone sent. Kept across restarts; the age is only
    // known for a position set since this start.
    bool hasPosition() const { return hasPosition_; }
    double latitude() const { return lat_; }
    double longitude() const { return lon_; }
    bool positionAgeKnown() const { return positionSetMs_ != 0; }
    uint32_t positionAgeSeconds() const { return positionAgeKnown() ? (millis() - positionSetMs_) / 1000 : 0; }
    bool setPosition(double lat, double lon);
    // Put that position in this node's announces, so others see it on the
    // map. Off unless the owner turns it on.
    bool sharePosition() const { return sharePosition_; }
    bool setSharePosition(bool on);

    // Pairing PIN for the phone. Made up once on first start, then kept.
    uint32_t blePin() const { return blePin_; }
    bool setBlePin(uint32_t pin);

    // Direct messages are encrypted unless the owner turns it off
    bool encryptDirect() const { return encryptDirect_; }
    bool setEncryptDirect(bool on);

    // Power saving on client nodes: slower CPU, slower Bluetooth
    // advertising, no LED blink. Backbone nodes always run at full power.
    bool powerSave() const { return powerSave_; }
    bool setPowerSave(bool on);

    static constexpr int8_t MIN_TX_POWER = 2;
    static constexpr int8_t MAX_TX_POWER = 22;

private:
    RealMeshSettings() {}
    uint8_t radioProfile_ = RADIO_PROFILE_LONG;
    uint8_t activeRadioProfile_ = RADIO_PROFILE_LONG;
    uint8_t region_ = REGION_EU_868;
    uint8_t activeRegion_ = REGION_EU_868;
    int8_t txPower_ = RM_TX_POWER_DBM;
    bool stationary_ = false;
    bool hasPosition_ = false;
    double lat_ = 0;
    double lon_ = 0;
    uint32_t positionSetMs_ = 0;
    uint32_t blePin_ = 0;
    bool encryptDirect_ = true;
    bool powerSave_ = true;
    bool sharePosition_ = false;
};
