#pragma once
// Quick messages: a short list of ready texts a node can send with its
// one button, without a phone. On the "Brza poruka" screen a short press
// shows the next text (after the last one it moves on to the next screen)
// and a long press sends the text shown: to the public channel, or as a
// reply to the person whose direct message was picked on the messages
// screen. The list is kept on the node and can be changed from the app or
// the console.
#include <Arduino.h>
#include <vector>

struct RealMeshQuickMessages {
    static const size_t MAX_TEXTS = 8;
    static const size_t MAX_BYTES = 60;    // UTF-8 bytes per text

    std::vector<String> texts;

    RealMeshQuickMessages() : texts(defaults()) {}

    // Plain Latin, so they read well on the e-ink screen
    static std::vector<String> defaults() {
        return {"OK", "Stizem uskoro", "Gde si?", "Sve je u redu", "Javi se kad mozes",
                "Treba mi pomoc", "Kasnim malo", "Hvala!"};
    }

    bool isDefault() const { return texts == defaults(); }
    size_t size() const { return texts.size(); }

    // Trims one text and checks it: not empty, at most MAX_BYTES, no line
    // breaks or other control characters
    static bool clean(String& text, String& error) {
        text.trim();
        if (text.isEmpty()) { error = "Empty text"; return false; }
        if (text.length() > MAX_BYTES) { error = "Text longer than 60 bytes"; return false; }
        for (size_t i = 0; i < text.length(); i++) {
            uint8_t c = (uint8_t)text[i];
            if (c < 0x20 || c == 0x7F) { error = "Text has a line break or control character"; return false; }
        }
        return true;
    }

    // Replaces the whole list (1 to MAX_TEXTS texts); nothing changes on error
    bool setAll(const std::vector<String>& list, String& error) {
        if (list.empty()) { error = "At least one text is needed"; return false; }
        if (list.size() > MAX_TEXTS) { error = "At most 8 texts"; return false; }
        std::vector<String> next;
        for (String t : list) {
            if (!clean(t, error)) return false;
            next.push_back(t);
        }
        texts = next;
        return true;
    }

    // Changes text number `index` (0-based); index == size() adds one
    bool setAt(size_t index, String text, String& error) {
        if (index > texts.size() || index >= MAX_TEXTS) { error = "No such text"; return false; }
        if (!clean(text, error)) return false;
        if (index == texts.size()) texts.push_back(text);
        else texts[index] = text;
        return true;
    }

    // Removes one text; the list never becomes empty
    bool remove(size_t index, String& error) {
        if (index >= texts.size()) { error = "No such text"; return false; }
        if (texts.size() == 1) { error = "The last text can't be removed"; return false; }
        texts.erase(texts.begin() + index);
        return true;
    }

    // Texts joined by line breaks, as kept in NVS
    String serialize() const {
        String out;
        for (size_t i = 0; i < texts.size(); i++) {
            if (i) out += '\n';
            out += texts[i];
        }
        return out;
    }

    // Anything unreadable gives the defaults back
    static RealMeshQuickMessages deserialize(const String& stored) {
        RealMeshQuickMessages q;
        if (stored.isEmpty()) return q;
        std::vector<String> list;
        size_t start = 0;
        for (size_t i = 0; i <= stored.length(); i++) {
            if (i == stored.length() || stored[i] == '\n') {
                list.push_back(stored.substring(start, i));
                start = i + 1;
            }
        }
        String error;
        RealMeshQuickMessages read;
        if (!read.setAll(list, error)) return q;
        return read;
    }
};

// What the one button does on the quick message screen
class RealMeshQuickMenu {
public:
    enum Action { NONE, SHOW, LEAVE, SEND };

    static const uint32_t REPLY_TTL_MS = 15UL * 60000UL;   // a picked reply target is kept this long
    static const uint32_t REPEAT_GUARD_MS = 10000;         // the same text to the same place is not sent twice this fast

    // Coming onto the screen shows the first text
    void enter() { position = 0; }

    // Short press: next text, or LEAVE after the last one (back at the first)
    Action shortPress(size_t count) {
        if (count == 0) return LEAVE;
        position++;
        if (position >= count) {
            position = 0;
            return LEAVE;
        }
        return SHOW;
    }

    // Long press: the text shown and where it goes ("" = public channel).
    // NONE when the same text just went to the same place.
    Action longPress(uint32_t now, const RealMeshQuickMessages& list, String& text, String& to) {
        if (list.size() == 0) return NONE;
        if (position >= list.size()) position = 0;
        text = list.texts[position];
        to = target(now);
        if (haveSent && text == lastText && to == lastTo && now - lastSentAt < REPEAT_GUARD_MS) {
            repeatsStopped++;
            return NONE;
        }
        return SEND;
    }

    // Records a send that was handed to the mesh
    void sent(uint32_t now, const String& text, const String& to) {
        haveSent = true;
        lastSentAt = now;
        lastText = text;
        lastTo = to;
        sentCount++;
    }

    // Replies go to this address for a while; "" goes back to the public channel
    void setReplyTarget(const String& address, uint32_t now) {
        replyTo = address;
        replyPickedAt = now;
    }

    String target(uint32_t now) const {
        if (replyTo.isEmpty() || now - replyPickedAt >= REPLY_TTL_MS) return String();
        return replyTo;
    }

    size_t index(size_t count) const { return count == 0 || position >= count ? 0 : position; }
    uint32_t sentTotal() const { return sentCount; }
    uint32_t repeatsBlocked() const { return repeatsStopped; }

private:
    size_t position = 0;
    String replyTo;
    uint32_t replyPickedAt = 0;
    bool haveSent = false;
    uint32_t lastSentAt = 0;
    String lastText;
    String lastTo;
    uint32_t sentCount = 0;
    uint32_t repeatsStopped = 0;
};
