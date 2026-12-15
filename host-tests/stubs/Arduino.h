// Minimal Arduino stand-ins so protocol code can be compiled and tested on a PC.
// Only what RealMeshPacket and RealMeshRouter use is provided.
#pragma once
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <string>
#include <algorithm>
#include <stdlib.h>
#include <ctype.h>

#define HEX 16
#define DEC 10

class String {
public:
    String() {}
    String(const char* s) : s_(s ? s : "") {}
    String(const std::string& s) : s_(s) {}
    String(const char* s, size_t n) : s_(s, n) {}
    String(char c) : s_(1, c) {}
    String(int v, int base = DEC) { fromNum((long long)v, base); }
    String(unsigned int v, int base = DEC) { fromNum((long long)v, base); }
    String(long v, int base = DEC) { fromNum((long long)v, base); }
    String(unsigned long v, int base = DEC) { fromNum((long long)v, base); }
    String(unsigned char v, int base = DEC) { fromNum((long long)v, base); }
    String(float v) { s_ = std::to_string(v); }
    String(double v) { s_ = std::to_string(v); }

    size_t length() const { return s_.size(); }
    bool isEmpty() const { return s_.empty(); }
    const char* c_str() const { return s_.c_str(); }
    char operator[](size_t i) const { return s_[i]; }
    char charAt(size_t i) const { return s_[i]; }
    int indexOf(char c) const { auto p = s_.find(c); return p == std::string::npos ? -1 : (int)p; }
    int indexOf(const char* t) const { auto p = s_.find(t); return p == std::string::npos ? -1 : (int)p; }
    int indexOf(const String& t) const { return indexOf(t.c_str()); }
    int lastIndexOf(char c) const { auto p = s_.rfind(c); return p == std::string::npos ? -1 : (int)p; }
    int indexOf(char c, size_t from) const { auto p = s_.find(c, from); return p == std::string::npos ? -1 : (int)p; }
    bool equalsIgnoreCase(const String& o) const {
        if (o.s_.size() != s_.size()) return false;
        for (size_t i = 0; i < s_.size(); i++) if (tolower((unsigned char)s_[i]) != tolower((unsigned char)o.s_[i])) return false;
        return true;
    }
    String substring(size_t from) const { return from >= s_.size() ? String() : String(s_.substr(from)); }
    String substring(size_t from, size_t to) const { return String(s_.substr(from, to - from)); }
    void getBytes(uint8_t* buf, size_t bufsize) const {
        if (!bufsize) return;
        size_t n = std::min(bufsize - 1, s_.size());
        memcpy(buf, s_.data(), n);
        buf[n] = 0;
    }
    void trim() {
        size_t a = s_.find_first_not_of(" \t\r\n");
        size_t b = s_.find_last_not_of(" \t\r\n");
        s_ = (a == std::string::npos) ? "" : s_.substr(a, b - a + 1);
    }
    bool concat(const char* p, size_t n) { s_.append(p, n); return true; }
    bool concat(const char* p) { s_ += p; return true; }
    bool concat(char c) { s_ += c; return true; }
    void remove(size_t index, size_t count = 1) { if (index < s_.size()) s_.erase(index, count); }
    void toLowerCase() { for (auto& c : s_) c = (char)tolower((unsigned char)c); }
    long toInt() const { return atol(s_.c_str()); }
    bool startsWith(const String& p) const { return s_.compare(0, p.s_.size(), p.s_) == 0; }
    String& operator+=(const String& o) { s_ += o.s_; return *this; }
    String& operator+=(const char* o) { s_ += o; return *this; }
    String& operator+=(char c) { s_ += c; return *this; }
    bool operator==(const String& o) const { return s_ == o.s_; }
    bool operator==(const char* o) const { return s_ == o; }
    bool operator!=(const String& o) const { return s_ != o.s_; }
    bool operator<(const String& o) const { return s_ < o.s_; }
    friend String operator+(const String& a, const String& b) { return String(a.s_ + b.s_); }
    friend String operator+(const String& a, const char* b) { return String(a.s_ + b); }
    friend String operator+(const char* a, const String& b) { return String(std::string(a) + b.s_); }
    const std::string& str() const { return s_; }

private:
    void fromNum(long long v, int base) {
        char buf[40];
        if (base == HEX) snprintf(buf, sizeof(buf), "%llx", v);
        else snprintf(buf, sizeof(buf), "%lld", v);
        s_ = buf;
    }
    std::string s_;
};

// Test clock: tests move time forward by assigning to fakeMillis.
extern uint32_t fakeMillis;
inline uint32_t millis() { return fakeMillis; }

struct FakeSerial {
    bool quiet = true;
    void printf(const char* fmt, ...) {
        if (quiet) return;
        va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    }
    void println(const String& s) { if (!quiet) puts(s.c_str()); }
    void println(const char* s = "") { if (!quiet) puts(s); }
    void print(const String& s) { if (!quiet) fputs(s.c_str(), stdout); }
    // Enough for the firmware's console code to compile in syntax checks
    template <class T> void println(const T&) {}
    template <class T> void print(const T&) {}
    void begin(unsigned long) {}
    int available() { return 0; }
    int read() { return -1; }
    size_t write(uint8_t) { return 1; }
    size_t write(const char*) { return 0; }
};
extern FakeSerial Serial;

using std::min;
using std::max;

// Deterministic stand-in for Arduino random(max)
inline long random(long upper) {
    static uint32_t state = 12345;
    state = state * 1103515245u + 12345u;
    return upper > 0 ? (long)((state >> 8) % (uint32_t)upper) : 0;
}
