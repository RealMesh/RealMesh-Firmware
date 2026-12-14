#pragma once

// Node mailbox: the last few events meant for the app (received messages,
// delivery reports, ...) kept on the node, so a phone that was away or out
// of Bluetooth range can fetch what it missed when it connects again.
//
// Every event gets a sequence number that only grows. The app remembers the
// last number it has seen and asks for "everything after N". The "boot" id
// changes on every restart (the mailbox lives in RAM), so the app knows when
// its remembered number no longer means anything and starts from 0.

#include <Arduino.h>
#include <vector>

class RealMeshInbox {
public:
    explicit RealMeshInbox(uint32_t bootId, size_t capacity = 32)
        : bootId_(bootId), capacity_(capacity ? capacity : 1) {}

    uint32_t boot() const { return bootId_; }
    uint32_t lastSeq() const { return nextSeq_ - 1; }
    size_t size() const { return items_.size(); }
    // Oldest sequence number still stored (0 when empty)
    uint32_t oldestSeq() const { return items_.empty() ? 0 : items_.front().seq; }

    // Number for the next event. Call push() with it once the event is built.
    uint32_t reserveSeq() { return nextSeq_++; }

    void push(uint32_t seq, const String& json) {
        if (items_.size() >= capacity_) {
            items_.erase(items_.begin());
        }
        items_.push_back({seq, json});
    }

    // The oldest event with a number above `since`. `remaining` is how many
    // more come after it. `missed` is true when events after `since` were
    // already pushed out of the mailbox before the app asked.
    bool next(uint32_t since, uint32_t& seq, String& json, size_t& remaining, bool& missed) const {
        // An app asking from 0 has never seen anything, so nothing counts as missed
        missed = since > 0 && !items_.empty() && since + 1 < items_.front().seq && since < lastSeq();
        for (size_t i = 0; i < items_.size(); i++) {
            if (items_[i].seq > since) {
                seq = items_[i].seq;
                json = items_[i].json;
                remaining = items_.size() - i - 1;
                return true;
            }
        }
        remaining = 0;
        return false;
    }

private:
    struct Item {
        uint32_t seq;
        String json;
    };
    uint32_t bootId_;
    size_t capacity_;
    uint32_t nextSeq_ = 1;
    std::vector<Item> items_;
};

// Splits a long BLE notification into frames that each fit one notification.
// A frame looks like "~2/5|<bytes>" (part 2 of 5). Anything that does not
// start with "~" is a whole JSON document, so short answers stay unchanged
// and an app that knows nothing about frames still works for them. Parts are
// cut by bytes, so the app joins the bytes before decoding UTF-8.
inline std::vector<String> realMeshFrames(const String& json, size_t maxBytes) {
    std::vector<String> frames;
    if (json.length() <= maxBytes) {
        frames.push_back(json);
        return frames;
    }
    const size_t header = 10;   // "~99/99|" plus room
    size_t chunk = maxBytes > header + 8 ? maxBytes - header : 8;
    size_t total = (json.length() + chunk - 1) / chunk;
    for (size_t i = 0; i < total; i++) {
        size_t from = i * chunk;
        size_t to = from + chunk < json.length() ? from + chunk : json.length();
        String frame = "~";
        frame += String((unsigned)(i + 1));
        frame += "/";
        frame += String((unsigned)total);
        frame += "|";
        frame += json.substring(from, to);
        frames.push_back(frame);
    }
    return frames;
}
