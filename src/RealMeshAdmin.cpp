#include "RealMeshAdmin.h"

namespace RealMeshAdmin {

bool isAdminText(const String& text) {
    return text.length() > 0 && text[0] == PREFIX;
}

static String build(char kind, uint16_t tag, const String& body) {
    String out;
    out += PREFIX;
    out += kind;
    out += String((unsigned)tag);
    out += ' ';
    out += body;
    return out;
}

String buildRequest(uint16_t tag, const String& command) { return build(REQUEST, tag, command); }
String buildReply(uint16_t tag, const String& json) { return build(REPLY, tag, json); }

bool parse(const String& text, char& kind, uint16_t& tag, String& body) {
    if (text.length() < 4 || text[0] != PREFIX) return false;
    kind = text[1];
    if (kind != REQUEST && kind != REPLY) return false;
    size_t i = 2;
    uint32_t value = 0;
    size_t digits = 0;
    while (i < text.length() && text[i] >= '0' && text[i] <= '9' && digits < 5) {
        value = value * 10 + (uint32_t)(text[i] - '0');
        i++;
        digits++;
    }
    if (digits == 0 || value == 0 || value > 65535) return false;
    if (i >= text.length() || text[i] != ' ') return false;
    tag = (uint16_t)value;
    body = text.substring(i + 1);
    return true;
}

}  // namespace RealMeshAdmin

static bool nameChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool RealMeshAddressList::isValidAddress(const String& address) {
    int at = address.indexOf('@');
    if (at < 1 || at > 20) return false;
    size_t sub = address.length() - (size_t)at - 1;
    if (sub < 1 || sub > 20) return false;
    for (size_t i = 0; i < address.length(); i++) {
        if ((int)i == at) continue;
        if (!nameChar(address[i])) return false;
    }
    return true;
}

bool RealMeshAddressList::add(const String& address) {
    String a = address;
    a.trim();
    a.toLowerCase();
    if (!isValidAddress(a)) return false;
    if (contains(a)) return true;
    if (count_ >= limit_) return false;
    list_[count_++] = a;
    return true;
}

bool RealMeshAddressList::remove(const String& address) {
    String a = address;
    a.trim();
    a.toLowerCase();
    for (size_t i = 0; i < count_; i++) {
        if (list_[i] == a) {
            for (size_t j = i + 1; j < count_; j++) list_[j - 1] = list_[j];
            count_--;
            list_[count_] = "";
            return true;
        }
    }
    return false;
}

bool RealMeshAddressList::contains(const String& address) const {
    String a = address;
    a.toLowerCase();
    for (size_t i = 0; i < count_; i++) {
        if (list_[i] == a) return true;
    }
    return false;
}

String RealMeshAddressList::save() const {
    String out;
    for (size_t i = 0; i < count_; i++) {
        if (i) out += ',';
        out += list_[i];
    }
    return out;
}

void RealMeshAddressList::load(const String& text) {
    for (size_t i = 0; i < count_; i++) list_[i] = "";
    count_ = 0;
    int start = 0;
    while (start <= (int)text.length()) {
        int comma = text.indexOf(',', start);
        if (comma < 0) comma = text.length();
        add(text.substring(start, comma));
        start = comma + 1;
    }
}

void RealMeshAdminRequests::remember(uint16_t tag, const String& target, uint32_t nowMs) {
    Slot& s = slots_[next_];
    s.tag = tag;
    s.target = target;
    s.atMs = nowMs;
    next_ = (next_ + 1) % SLOTS;
}

bool RealMeshAdminRequests::take(uint16_t tag, const String& from, uint32_t nowMs) {
    for (Slot& s : slots_) {
        if (s.tag == 0 || s.tag != tag) continue;
        if (nowMs - s.atMs > TIMEOUT_MS) continue;
        if (!s.target.equalsIgnoreCase(from)) continue;
        s.tag = 0;
        s.target = "";
        return true;
    }
    return false;
}
