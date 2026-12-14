// Minimal Arduino stand-ins so protocol code can be compiled and tested on a PC.
// Only what RealMeshPacket and RealMeshRouter use is provided.
#pragma once
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <string>
#include <algorithm>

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
};
extern FakeSerial Serial;

using std::min;
using std::max;
