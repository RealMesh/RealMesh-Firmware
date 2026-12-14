#ifndef REALMESH_OTA_H
#define REALMESH_OTA_H

#include <Arduino.h>
#include <mutex>

// Firmware update over Bluetooth.
//
// The app sends "otaBegin" {size, md5} on the command characteristic, then
// writes the firmware image in order to the OTA characteristic (write with
// response, so every chunk is in flash before the next one is sent), and
// finishes with "otaEnd". The image goes to the unused OTA partition; the
// node only boots it when every byte arrived and the MD5 matches.
// The current firmware keeps running until then.

#define RM_OTA_IDLE_TIMEOUT_MS 60000UL   // abort when no data comes for this long

class RealMeshOta {
public:
    static RealMeshOta& instance();

    // Called from the main loop (command handlers)
    bool begin(size_t size, const String& md5, String& error);
    bool end(String& error);
    void abort(const char* reason);
    void loop();

    // Called from the Bluetooth task for each chunk
    void write(const uint8_t* data, size_t length);

    bool active() const { return active_; }
    size_t received() const { return received_; }
    size_t size() const { return size_; }
    const String& lastError() const { return lastError_; }
    // Largest image that fits in the update partition
    static size_t maxSize();

private:
    RealMeshOta() {}
    std::mutex mutex_;
    volatile bool active_ = false;
    volatile size_t received_ = 0;
    size_t size_ = 0;
    volatile unsigned long lastData_ = 0;
    String lastError_;
};

#endif
