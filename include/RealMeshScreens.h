#pragma once
// What each e-ink screen says, worked out apart from the drawing so it can
// be checked on a computer. The display manager fills a ScreenState and
// draws the lines it gets back; every line is plain ASCII (RealMeshText.h)
// and fits the 250 px width in its monospaced font.
//
// One button (USR) runs the screens: a short press moves to the next one,
// on the quick message screen it shows the next text first; a long press
// (1-3 s) sends the quick message shown, or on the messages screen picks
// the newest direct message's sender for a reply; holding 3 s sends SOS.
#include <Arduino.h>
#include <vector>
#include "RealMeshText.h"

enum DisplayScreen {
    SCREEN_HOME = 0,
    SCREEN_MESSAGES,
    SCREEN_QUICK,
    SCREEN_NODES,
    SCREEN_NODE_INFO,
    SCREEN_COUNT
};

namespace RealMeshScreens {

enum Font : uint8_t {
    FONT_SMALL = 0,     // FreeMono9pt7b, 11 px per character
    FONT_BOLD = 1,      // FreeMonoBold9pt7b, 11 px
    FONT_LARGE = 2      // FreeMonoBold12pt7b, 14 px
};

static const int16_t PANEL_WIDTH = 250;
static const int16_t X_LEFT = 5;
static const int16_t X_RIGHT = 245;
static const int16_t HEADER_BASELINE = 10;
static const int16_t CONTENT_BOTTOM = 106;   // the footer line is at 107
static const int16_t ROW[5] = {28, 44, 60, 76, 92};

inline int16_t charWidth(Font f) { return f == FONT_LARGE ? 14 : 11; }
inline size_t charsPerLine(Font f) { return (size_t)((X_RIGHT - X_LEFT) / charWidth(f)); }   // 21 or 17

struct ScreenLine {
    int16_t x;
    int16_t y;          // text baseline
    Font font;
    String text;
};

struct ScreenMessage {
    String from;        // "ana@beograd", or "svet: ana@beograd" for public ones
    String text;
    uint32_t ageSec;
    bool unread;
    bool direct;        // a reply can go back to `from`
};

struct ScreenNeighbour {
    String address;
    float snr;
    uint32_t ageSec;
};

struct ScreenState {
    uint8_t screen = SCREEN_HOME;
    String nodeName;
    String address;
    String role;
    String uptime;
    String battery;             // "87%", "!12%" or "USB"
    uint16_t knownNodes = 0;
    uint32_t blePin = 0;
    bool phoneConnected = false;
    std::vector<ScreenMessage> messages;      // oldest first
    size_t quickIndex = 0;
    size_t quickCount = 0;
    String quickText;
    String quickTarget;                       // "" = public channel
    std::vector<ScreenNeighbour> neighbours;  // best first
    bool tempActive = false;                  // a short notice covers the screen
    String tempTitle;
    String tempText;
};

inline String age(uint32_t sec) {
    if (sec < 60) return String((unsigned long)sec) + "s";
    if (sec < 3600) return String((unsigned long)(sec / 60)) + "m";
    if (sec < 86400UL) return String((unsigned long)(sec / 3600)) + "h";
    return String((unsigned long)(sec / 86400UL)) + "d";
}

inline String snrText(float snr) {
    int v = (int)(snr < 0 ? snr - 0.5f : snr + 0.5f);
    return String(v) + "dB";
}

class Builder {
public:
    std::vector<ScreenLine> lines;

    void add(int16_t x, int16_t y, Font f, const String& text) {
        String t = RealMeshText::clip(RealMeshText::forDisplay(text), charsPerLine(f));
        if (t.isEmpty()) return;
        lines.push_back({x, y, f, t});
    }
    // Text in several rows; returns how many it used
    size_t wrapped(size_t firstRow, size_t maxRows, Font f, const String& text) {
        auto parts = RealMeshText::wrap(RealMeshText::forDisplay(text), charsPerLine(f), maxRows);
        for (size_t i = 0; i < parts.size() && firstRow + i < 5; i++) lines.push_back({X_LEFT, ROW[firstRow + i], f, parts[i]});
        return parts.size();
    }
    void right(int16_t y, Font f, const String& text) {
        String t = RealMeshText::clip(RealMeshText::forDisplay(text), charsPerLine(f));
        if (t.isEmpty()) return;
        lines.push_back({(int16_t)(X_RIGHT - (int16_t)t.length() * charWidth(f)), y, f, t});
    }
};

inline void header(Builder& b, const ScreenState& s) {
    String battery = RealMeshText::forDisplay(s.battery);
    size_t room = charsPerLine(FONT_SMALL) - battery.length() - 1;
    String name = RealMeshText::clip(RealMeshText::forDisplay(s.nodeName.length() ? s.nodeName : String("RealMesh")), room);
    b.lines.push_back({X_LEFT, HEADER_BASELINE, FONT_SMALL, name});
    if (battery.length()) b.right(HEADER_BASELINE, FONT_SMALL, battery);
}

inline size_t unreadCount(const ScreenState& s) {
    size_t n = 0;
    for (const auto& m : s.messages) if (m.unread) n++;
    return n;
}

inline void home(Builder& b, const ScreenState& s) {
    b.add(X_LEFT, 36, FONT_LARGE, s.address.length() ? s.address : String("RealMesh"));
    b.add(X_LEFT, ROW[2], FONT_SMALL, s.knownNodes == 0 ? String("Jos nikog ne cujem")
                                    : "Cvorova u mrezi: " + String((unsigned)s.knownNodes));
    size_t unread = unreadCount(s);
    if (unread) b.add(X_LEFT, ROW[3], FONT_BOLD, "Nove poruke: " + String((unsigned)unread));
    b.add(X_LEFT, ROW[4], FONT_SMALL, "Dugme: sledeci ekran");
}

inline void messages(Builder& b, const ScreenState& s) {
    bool canReply = false;
    for (const auto& m : s.messages) if (m.direct) canReply = true;
    b.add(X_LEFT, ROW[0], FONT_BOLD, canReply ? "PORUKE  dugo=odgovor" : "PORUKE");
    if (s.messages.empty()) {
        b.add(X_LEFT, ROW[2], FONT_SMALL, "Nema poruka");
        return;
    }
    // The two newest, each as sender and age, then the text
    size_t row = 1;
    for (size_t k = s.messages.size(); k > 0 && row + 1 < 5; k--) {
        const ScreenMessage& m = s.messages[k - 1];
        String ageText = age(m.ageSec);
        String from = RealMeshText::clip(RealMeshText::forDisplay((m.unread ? "*" : "") + m.from),
                                         charsPerLine(FONT_SMALL) - ageText.length() - 1);
        b.lines.push_back({X_LEFT, ROW[row], FONT_BOLD, from});
        b.right(ROW[row], FONT_SMALL, ageText);
        b.add(X_LEFT, ROW[row + 1], FONT_SMALL, m.text);
        row += 2;
    }
}

inline void quick(Builder& b, const ScreenState& s) {
    if (s.quickCount == 0) {
        b.add(X_LEFT, ROW[0], FONT_BOLD, "BRZA PORUKA");
        b.add(X_LEFT, ROW[2], FONT_SMALL, "Nema brzih poruka");
        return;
    }
    b.add(X_LEFT, ROW[0], FONT_BOLD, "BRZA PORUKA " + String((unsigned)(s.quickIndex + 1)) + "/" +
                                   String((unsigned)s.quickCount));
    // Large letters when the text fits two rows of them, else smaller ones
    String shown = RealMeshText::forDisplay(s.quickText);
    Font f = shown.length() <= 2 * charsPerLine(FONT_LARGE) ? FONT_LARGE : FONT_BOLD;
    b.wrapped(1, 2, f, s.quickText);
    b.add(X_LEFT, ROW[3], FONT_SMALL, s.quickTarget.isEmpty() ? String("Za: svet (svima)") : "Za: " + s.quickTarget);
    b.add(X_LEFT, ROW[4], FONT_SMALL, "klik=dalje dugo=salji");
}

inline void nodes(Builder& b, const ScreenState& s) {
    b.add(X_LEFT, ROW[0], FONT_BOLD, "SUSEDI (" + String((unsigned)s.neighbours.size()) + ")");
    if (s.neighbours.empty()) {
        b.add(X_LEFT, ROW[2], FONT_SMALL, "Jos nikog ne cujem");
        return;
    }
    for (size_t i = 0; i < s.neighbours.size() && i < 4; i++) {
        const ScreenNeighbour& n = s.neighbours[i];
        String tail = snrText(n.snr) + " " + age(n.ageSec);
        String addr = RealMeshText::clip(RealMeshText::forDisplay(n.address), charsPerLine(FONT_SMALL) - tail.length() - 1);
        b.lines.push_back({X_LEFT, ROW[i + 1], FONT_SMALL, addr});
        b.right(ROW[i + 1], FONT_SMALL, tail);
    }
}

inline void info(Builder& b, const ScreenState& s) {
    b.add(X_LEFT, ROW[0], FONT_BOLD, "O CVORU");
    b.add(X_LEFT, ROW[1], FONT_SMALL, "Uloga: " + s.role);
    b.add(X_LEFT, ROW[2], FONT_SMALL, "Radi: " + s.uptime);
    if (s.blePin) {
        char pin[16];
        snprintf(pin, sizeof(pin), "PIN %06lu", (unsigned long)s.blePin);
        b.add(X_LEFT, ROW[3] + 2, FONT_LARGE, pin);
    }
    b.add(X_LEFT, ROW[4] + 4, FONT_SMALL, s.phoneConnected ? "Telefon povezan" : "Telefon nije povezan");
}

inline void notice(Builder& b, const ScreenState& s) {
    b.add(X_LEFT, 36, FONT_LARGE, s.tempTitle);
    b.wrapped(2, 3, FONT_SMALL, s.tempText);
}

// The lines to draw for this state
inline std::vector<ScreenLine> layout(const ScreenState& s) {
    Builder b;
    header(b, s);
    if (s.tempActive) {
        notice(b, s);
        return b.lines;
    }
    switch (s.screen) {
        case SCREEN_MESSAGES: messages(b, s); break;
        case SCREEN_QUICK: quick(b, s); break;
        case SCREEN_NODES: nodes(b, s); break;
        case SCREEN_NODE_INFO: info(b, s); break;
        default: home(b, s); break;
    }
    return b.lines;
}

}  // namespace RealMeshScreens
