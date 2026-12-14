#include "RealMeshOta.h"
#include <Update.h>
#include <esp_ota_ops.h>

RealMeshOta& RealMeshOta::instance() {
    static RealMeshOta ota;
    return ota;
}

size_t RealMeshOta::maxSize() {
    const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
    return next ? next->size : 0;
}

bool RealMeshOta::begin(size_t size, const String& md5, String& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_) {
        Update.abort();
        active_ = false;
    }
    if (size == 0 || size > maxSize()) {
        error = "Image size " + String((unsigned)size) + " does not fit (max " + String((unsigned)maxSize()) + ")";
        return false;
    }
    if (md5.length() != 32) {
        error = "md5 must be 32 hex characters";
        return false;
    }
    if (!Update.begin(size, U_FLASH)) {
        error = String("Update.begin failed: ") + Update.errorString();
        return false;
    }
    if (!Update.setMD5(md5.c_str())) {
        Update.abort();
        error = "Invalid md5";
        return false;
    }
    size_ = size;
    received_ = 0;
    lastData_ = millis();
    lastError_ = "";
    active_ = true;
    Serial.printf("[OTA] Started, %u bytes expected\n", (unsigned)size);
    return true;
}

void RealMeshOta::write(const uint8_t* data, size_t length) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_ || length == 0) return;
    if (received_ + length > size_) {
        Update.abort();
        active_ = false;
        lastError_ = "More data than announced";
        Serial.println("[OTA] Aborted: more data than announced");
        return;
    }
    size_t written = Update.write(const_cast<uint8_t*>(data), length);
    if (written != length) {
        lastError_ = String("Flash write failed: ") + Update.errorString();
        Update.abort();
        active_ = false;
        Serial.println("[OTA] " + lastError_);
        return;
    }
    received_ += length;
    lastData_ = millis();
}

bool RealMeshOta::end(String& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_) {
        error = lastError_.length() ? lastError_ : String("No update in progress");
        return false;
    }
    if (received_ != size_) {
        error = "Only " + String((unsigned)received_) + " of " + String((unsigned)size_) + " bytes arrived";
        Update.abort();
        active_ = false;
        lastError_ = error;
        return false;
    }
    active_ = false;
    // end() checks the MD5 and marks the new partition for the next boot
    if (!Update.end()) {
        error = String("Verification failed: ") + Update.errorString();
        lastError_ = error;
        return false;
    }
    Serial.println("[OTA] Image verified, boots after restart");
    return true;
}

void RealMeshOta::abort(const char* reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_) return;
    Update.abort();
    active_ = false;
    lastError_ = reason;
    Serial.printf("[OTA] Aborted: %s\n", reason);
}

void RealMeshOta::loop() {
    if (active_ && millis() - lastData_ > RM_OTA_IDLE_TIMEOUT_MS) {
        abort("No data for 60 seconds");
    }
}
