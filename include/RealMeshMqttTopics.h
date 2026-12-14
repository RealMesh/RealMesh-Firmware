#pragma once
#include <Arduino.h>

// Topic names for the MQTT bridge (no Wi-Fi or MQTT code here, so the host
// tests can check them).
//
//   <prefix>/<node>/status      "online" / "offline" (retained, last will)
//   <prefix>/<node>/message     every message the node receives (JSON)
//   <prefix>/<node>/telemetry   battery, known nodes, airtime (JSON, every 5 min)
//   <prefix>/<node>/send        publish {"to":"svet|#channel|name@subdomain","text":"..."}
//   <prefix>/<node>/send/svet   publish plain text to everyone
//
// <node> is the node's address with '@' turned into '_' (ana_beograd).
// Home Assistant finds the sensors by itself (MQTT discovery).
namespace RealMeshMqttTopics {

// ana@beograd -> ana_beograd; anything outside [a-z0-9_-] becomes '_'
inline String nodeKey(const String& address) {
    String out;
    for (size_t i = 0; i < address.length(); i++) {
        char c = address[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        out += ok ? c : '_';
    }
    return out;
}

// MQTT wildcards and separators are not allowed in a prefix
inline bool isValidPrefix(const String& prefix) {
    if (prefix.length() < 1 || prefix.length() > 32) return false;
    for (size_t i = 0; i < prefix.length(); i++) {
        char c = prefix[i];
        if (c == '#' || c == '+' || c == ' ' || c == '/') return false;
    }
    return true;
}

inline String base(const String& prefix, const String& address) {
    return prefix + "/" + nodeKey(address);
}

inline String topic(const String& prefix, const String& address, const char* leaf) {
    return base(prefix, address) + "/" + leaf;
}

// JSON string escaping for values put into hand-built payloads
inline String jsonEscape(const String& text) {
    String out;
    for (size_t i = 0; i < text.length(); i++) {
        char c = text[i];
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if ((unsigned char)c < 0x20) out += ' ';
        else out += c;
    }
    return out;
}

}  // namespace RealMeshMqttTopics
