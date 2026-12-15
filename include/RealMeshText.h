#pragma once
// Text for the e-ink screen. Its fonts hold plain ASCII, so a Serbian
// message such as "Ћао, стижем за 5 минута" would show as boxes. Here
// Cyrillic is written in Latin letters and accents are dropped:
// "Cao, stizem za 5 minuta". Anything else that can't be drawn (emoji,
// broken bytes) shows as "?". Messages themselves are never changed; this
// is only how the screen spells them.
#include <Arduino.h>
#include <vector>

namespace RealMeshText {

// Latin letters for U+0400..U+045F (Cyrillic), "" = left out
static const char* const CYRILLIC[96] = {
    // U+0400 Ѐ Ё Ђ Ѓ Є Ѕ І Ї Ј Љ Њ Ћ Ќ Ѝ Ў Џ
    "E", "E", "Dj", "Gj", "Je", "Dz", "I", "Ji", "J", "Lj", "Nj", "C", "Kj", "I", "U", "Dz",
    // U+0410 А Б В Г Д Е Ж З И Й К Л М Н О П
    "A", "B", "V", "G", "D", "E", "Z", "Z", "I", "J", "K", "L", "M", "N", "O", "P",
    // U+0420 Р С Т У Ф Х Ц Ч Ш Щ Ъ Ы Ь Э Ю Я
    "R", "S", "T", "U", "F", "H", "C", "C", "S", "Sc", "", "Y", "", "E", "Ju", "Ja",
    // U+0430 а б в г д е ж з и й к л м н о п
    "a", "b", "v", "g", "d", "e", "z", "z", "i", "j", "k", "l", "m", "n", "o", "p",
    // U+0440 р с т у ф х ц ч ш щ ъ ы ь э ю я
    "r", "s", "t", "u", "f", "h", "c", "c", "s", "sc", "", "y", "", "e", "ju", "ja",
    // U+0450 ѐ ё ђ ѓ є ѕ і ї ј љ њ ћ ќ ѝ ў џ
    "e", "e", "dj", "gj", "je", "dz", "i", "ji", "j", "lj", "nj", "c", "kj", "i", "u", "dz",
};

// Base letters for U+00C0..U+017F (Latin-1 and Latin Extended-A); '*'
// marks the few that need more than one letter (handled below)
static const char LATIN[193] =
    // U+00C0 ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏ
    "AAAAAA*CEEEEIIII"
    // U+00D0 ÐÑÒÓÔÕÖ×ØÙÚÛÜÝÞß
    "*NOOOOOxOUUUUY**"
    // U+00E0 àáâãäåæçèéêëìíîï
    "aaaaaa*ceeeeiiii"
    // U+00F0 ðñòóôõö÷øùúûüýþÿ
    "*nooooo/ouuuuy*y"
    // U+0100 ĀāĂăĄąĆćĈĉĊċČčĎď
    "AaAaAaCcCcCcCcDd"
    // U+0110 ĐđĒēĔĕĖėĘęĚěĜĝĞğ
    "**EeEeEeEeEeGgGg"
    // U+0120 ĠġĢģĤĥĦħĨĩĪīĬĭĮį
    "GgGgHhHhIiIiIiIi"
    // U+0130 İıĲĳĴĵĶķĸĹĺĻļĽľĿ
    "Ii**JjKkkLlLlLlL"
    // U+0140 ŀŁłŃńŅņŇňŉŊŋŌōŎŏ
    "lLlNnNnNnnNnOoOo"
    // U+0150 ŐőŒœŔŕŖŗŘřŚśŜŝŞş
    "Oo**RrRrRrSsSsSs"
    // U+0160 ŠšŢţŤťŦŧŨũŪūŬŭŮů
    "SsTtTtTtUuUuUuUu"
    // U+0170 ŰűŲųŴŵŶŷŸŹźŻżŽžſ
    "UuUuWwYyYZzZzZzs";

inline const char* latinSpecial(uint32_t cp) {
    switch (cp) {
        case 0x00C6: return "AE";
        case 0x00E6: return "ae";
        case 0x00D0: return "Dj";
        case 0x00F0: return "dj";
        case 0x0110: return "Dj";   // Đ
        case 0x0111: return "dj";   // đ
        case 0x00DE: return "Th";
        case 0x00FE: return "th";
        case 0x00DF: return "ss";
        case 0x0132: return "IJ";
        case 0x0133: return "ij";
        case 0x0152: return "OE";
        case 0x0153: return "oe";
        default: return "?";
    }
}

// Reads one UTF-8 character at `i` and moves past it. Returns false (and
// moves one byte) when the bytes there are not valid UTF-8.
inline bool nextCodePoint(const String& s, size_t& i, uint32_t& cp) {
    uint8_t b = (uint8_t)s[i];
    size_t extra;
    if (b < 0x80) { cp = b; i++; return true; }
    if ((b & 0xE0) == 0xC0) { cp = b & 0x1F; extra = 1; }
    else if ((b & 0xF0) == 0xE0) { cp = b & 0x0F; extra = 2; }
    else if ((b & 0xF8) == 0xF0) { cp = b & 0x07; extra = 3; }
    else { i++; return false; }
    if (i + extra >= s.length()) { i++; return false; }   // cut short
    for (size_t k = 1; k <= extra; k++) {
        uint8_t c = (uint8_t)s[i + k];
        if ((c & 0xC0) != 0x80) { i++; return false; }
        cp = (cp << 6) | (c & 0x3F);
    }
    // Overlong forms and surrogates are not valid characters
    static const uint32_t LOWEST[4] = {0, 0x80, 0x800, 0x10000};
    if (cp < LOWEST[extra] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { i++; return false; }
    i += extra + 1;
    return true;
}

// How the screen spells `text`: printable ASCII only
inline String forDisplay(const String& text) {
    String out;
    size_t i = 0;
    while (i < text.length()) {
        uint32_t cp = 0;
        if (!nextCodePoint(text, i, cp)) {
            out += '?';
            continue;
        }
        if (cp >= 0x20 && cp < 0x7F) {
            out += (char)cp;
        } else if (cp == '\n' || cp == '\r' || cp == '\t') {
            out += ' ';
        } else if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0) || cp == 0xFE0F || cp == 0x200D) {
            // control characters and emoji joiners take no room
        } else if (cp >= 0x400 && cp < 0x460) {
            out += CYRILLIC[cp - 0x400];
        } else if (cp >= 0xC0 && cp < 0x180) {
            char base = LATIN[cp - 0xC0];
            if (base == '*') out += latinSpecial(cp);
            else out += base;
        } else if (cp == 0xA0) {
            out += ' ';
        } else if (cp == 0x2018 || cp == 0x2019) {
            out += '\'';
        } else if (cp == 0x201C || cp == 0x201D || cp == 0x201E) {
            out += '"';
        } else if (cp == 0x2013 || cp == 0x2014) {
            out += '-';
        } else if (cp == 0x2026) {
            out += "...";
        } else if (cp == 0x00B0) {
            out += "o";
        } else {
            out += '?';
        }
    }
    return out;
}

// Cuts an ASCII line to `maxChars`, ending it with "..." when it was longer
inline String clip(const String& text, size_t maxChars) {
    if (text.length() <= maxChars) return text;
    if (maxChars <= 3) return text.substring(0, maxChars);
    String kept = text.substring(0, maxChars - 3);
    while (kept.length() && kept[kept.length() - 1] == ' ') kept.remove(kept.length() - 1);
    return kept + "...";
}

// Splits ASCII text into at most `maxLines` lines of `width` characters,
// breaking at spaces where it can; the last line ends in "..." when the
// text doesn't fit
inline std::vector<String> wrap(const String& text, size_t width, size_t maxLines) {
    std::vector<String> lines;
    if (width == 0 || maxLines == 0) return lines;
    String rest = text;
    rest.trim();
    while (rest.length() && lines.size() < maxLines) {
        if (rest.length() <= width) {
            lines.push_back(rest);
            rest = "";
            break;
        }
        if (lines.size() + 1 == maxLines) {
            lines.push_back(clip(rest, width));
            rest = "";
            break;
        }
        size_t cut = width;
        for (size_t k = width; k > width / 2; k--) {
            if (rest[k] == ' ') { cut = k; break; }
        }
        String line = rest.substring(0, cut);
        line.trim();
        lines.push_back(line);
        rest = rest.substring(cut);
        rest.trim();
    }
    return lines;
}

}  // namespace RealMeshText
