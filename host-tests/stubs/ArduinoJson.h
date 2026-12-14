// Tiny ArduinoJson stand-in: flat objects with numeric values, enough for the
// heartbeat payload built in RealMeshPacket. Not a JSON library.
#pragma once
#include "Arduino.h"
#include <map>
#include <sstream>

class JsonDocument {
public:
    struct Slot {
        std::string* out;
        template <typename T> Slot& operator=(T v) { std::ostringstream o; o << +v; *out = o.str(); return *this; }
    };
    Slot operator[](const char* key) { return Slot{&values_[key]}; }
    std::string dump() const {
        std::string r = "{";
        bool first = true;
        for (auto& kv : values_) {
            if (!first) r += ",";
            first = false;
            r += "\"" + kv.first + "\":" + kv.second;
        }
        return r + "}";
    }
private:
    std::map<std::string, std::string> values_;
};

inline size_t serializeJson(const JsonDocument& doc, String& out) {
    out = String(doc.dump());
    return out.length();
}
