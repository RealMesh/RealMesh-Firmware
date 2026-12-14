#include "RealMeshSettings.h"
#include <Preferences.h>
#include <math.h>
#include <esp_random.h>

namespace {
const char* NS = "rmcfg";
}

RealMeshSettings& RealMeshSettings::instance() {
    static RealMeshSettings settings;
    return settings;
}

void RealMeshSettings::load() {
    Preferences prefs;
    if (!prefs.begin(NS, true)) {
        // Nothing stored yet: defaults, and a new pairing PIN
        setBlePin(blePinFromRandom(esp_random()));
        return;
    }
    blePin_ = prefs.getUInt("pin", 0);
    radioProfile_ = prefs.getUChar("radio", RADIO_PROFILE_LONG);
    if (radioProfile_ >= RADIO_PROFILE_COUNT) radioProfile_ = RADIO_PROFILE_LONG;
    region_ = prefs.getUChar("region", REGION_EU_868);
    if (region_ >= REGION_COUNT) region_ = REGION_EU_868;
    txPower_ = prefs.getChar("txpow", RM_TX_POWER_DBM);
    if (txPower_ < MIN_TX_POWER || txPower_ > MAX_TX_POWER) txPower_ = RM_TX_POWER_DBM;
    stationary_ = prefs.getBool("stat", false);
    hasPosition_ = prefs.getBool("haspos", false);
    lat_ = prefs.getDouble("lat", 0);
    lon_ = prefs.getDouble("lon", 0);
    encryptDirect_ = prefs.getBool("enc", true);
    powerSave_ = prefs.getBool("psave", true);
    sharePosition_ = prefs.getBool("shpos", false);
    prefs.end();
    activeRadioProfile_ = radioProfile_;
    activeRegion_ = region_;
    if (!isValidBlePin(blePin_)) {
        setBlePin(blePinFromRandom(esp_random()));
    }
}

bool RealMeshSettings::setBlePin(uint32_t pin) {
    if (!isValidBlePin(pin)) return false;
    Preferences prefs;
    if (!prefs.begin(NS, false)) {
        blePin_ = pin;   // still use it for this start
        return false;
    }
    prefs.putUInt("pin", pin);
    prefs.end();
    blePin_ = pin;
    return true;
}

bool RealMeshSettings::setEncryptDirect(bool on) {
    Preferences prefs;
    if (!prefs.begin(NS, false)) return false;
    prefs.putBool("enc", on);
    prefs.end();
    encryptDirect_ = on;
    return true;
}

bool RealMeshSettings::setPowerSave(bool on) {
    Preferences prefs;
    if (!prefs.begin(NS, false)) return false;
    prefs.putBool("psave", on);
    prefs.end();
    powerSave_ = on;
    return true;
}

bool RealMeshSettings::setSharePosition(bool on) {
    Preferences prefs;
    if (!prefs.begin(NS, false)) return false;
    prefs.putBool("shpos", on);
    prefs.end();
    sharePosition_ = on;
    return true;
}

bool RealMeshSettings::setRadioProfile(uint8_t profile) {
    if (profile >= RADIO_PROFILE_COUNT) return false;
    Preferences prefs;
    if (!prefs.begin(NS, false)) return false;
    prefs.putUChar("radio", profile);
    prefs.end();
    radioProfile_ = profile;
    return true;
}

bool RealMeshSettings::setRegion(uint8_t region) {
    if (region >= REGION_COUNT) return false;
    Preferences prefs;
    if (!prefs.begin(NS, false)) return false;
    prefs.putUChar("region", region);
    prefs.end();
    region_ = region;
    return true;
}

bool RealMeshSettings::setTxPower(int8_t dbm) {
    if (dbm < MIN_TX_POWER || dbm > MAX_TX_POWER) return false;
    Preferences prefs;
    if (!prefs.begin(NS, false)) return false;
    prefs.putChar("txpow", dbm);
    prefs.end();
    txPower_ = dbm;
    return true;
}

bool RealMeshSettings::setStationary(bool stationary) {
    Preferences prefs;
    if (!prefs.begin(NS, false)) return false;
    prefs.putBool("stat", stationary);
    prefs.end();
    stationary_ = stationary;
    return true;
}

bool RealMeshSettings::setPosition(double lat, double lon) {
    if (lat < -90 || lat > 90 || lon < -180 || lon > 180) return false;
    lat_ = lat;
    lon_ = lon;
    hasPosition_ = true;
    positionSetMs_ = millis();
    if (positionSetMs_ == 0) positionSetMs_ = 1;
    // Flash wears out: only write when the position moved noticeably
    // (about 100 m) since what is stored
    Preferences prefs;
    if (prefs.begin(NS, false)) {
        double storedLat = prefs.getDouble("lat", 1000);
        double storedLon = prefs.getDouble("lon", 1000);
        if (fabs(storedLat - lat) > 0.001 || fabs(storedLon - lon) > 0.001 || !prefs.getBool("haspos", false)) {
            prefs.putDouble("lat", lat);
            prefs.putDouble("lon", lon);
            prefs.putBool("haspos", true);
        }
        prefs.end();
    }
    return true;
}
