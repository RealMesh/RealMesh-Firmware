// Tests for 0.14.0: a node used without a phone (screen text, quick messages)
#include "RealMeshText.h"
#include "RealMeshQuickMessages.h"
#include "RealMeshScreens.h"

static void testDisplayTextAscii() {
    using RealMeshText::forDisplay;
    static_assert(sizeof(RealMeshText::LATIN) == 193, "one letter for each of U+00C0..U+017F");
    CHECK(forDisplay("") == "");
    CHECK(forDisplay("Hello, svet 123 !?") == "Hello, svet 123 !?");
    // Line breaks become spaces, other control characters vanish
    CHECK(forDisplay("a\nb\tc\rd") == "a b c d");
    CHECK(forDisplay(String("a") + char(1) + "b" + char(0x7F) + "c") == "abc");
    // Every printable ASCII character passes through untouched
    String all;
    for (int c = 0x20; c < 0x7F; c++) all += (char)c;
    CHECK(forDisplay(all) == all);
}

static void testDisplayTextSerbian() {
    using RealMeshText::forDisplay;
    CHECK(forDisplay("Ћао, стижем за 5 минута") == "Cao, stizem za 5 minuta");
    CHECK(forDisplay("Ђорђе, Љиљана, Његош, Џон, Јован") == "Djordje, Ljiljana, Njegos, Dzon, Jovan");
    CHECK(forDisplay("ђ љ њ ћ џ ј") == "dj lj nj c dz j");
    CHECK(forDisplay("АБВГДЕЖЗИЈКЛМНОПРСТЋУФХЦЧЏШ") == "ABVGDEZZIJKLMNOPRSTCUFHCCDzS");
    CHECK(forDisplay("абвгдежзијклмнопрстћуфхцчџш") == "abvgdezzijklmnoprstcufhccdzs");
    // Serbian Latin with its accents
    CHECK(forDisplay("Čačak, Ćuprija, Šabac, Žabalj, Đakovica") == "Cacak, Cuprija, Sabac, Zabalj, Djakovica");
    CHECK(forDisplay("čćšžđ ČĆŠŽĐ") == "ccszdj CCSZDj");
    // Other Cyrillic and Latin letters people may type
    CHECK(forDisplay("Привет, мир! Щука, юла, ярко, ёж") == "Privet, mir! Scuka, jula, jarko, ez");
    CHECK(forDisplay("Ѓорѓи, Ќе, Ѕвезда") == "Gjorgji, Kje, Dzvezda");
    CHECK(forDisplay("Grüße, café, señor, Ærø, Łódź, œuvre") == "Grusse, cafe, senor, AEro, Lodz, oeuvre");
    CHECK(forDisplay("objekat, ъ ь") == "objekat,  ");
}

static void testDisplayTextUnknown() {
    using RealMeshText::forDisplay;
    // Emoji and characters outside the table show as one "?" each
    CHECK(forDisplay("Ok 👍") == "Ok ?");
    CHECK(forDisplay("👍🏽") == "??");
    CHECK(forDisplay("❤️") == "?");                       // the variation selector takes no room
    CHECK(forDisplay("中文") == "??");
    // Typographic marks get plain equivalents
    CHECK(forDisplay("„Да“ – рекао је… ‘ок’ 20°") == "\"Da\" - rekao je... 'ok' 20o");
    // Broken UTF-8 never reads past the end or swallows good text
    CHECK(forDisplay(String("a") + char(0xC4)) == "a?");                       // cut short
    CHECK(forDisplay(String("a") + char(0xE2) + char(0x82)) == "a??");         // cut short
    CHECK(forDisplay(String("x") + char(0xC4) + "y") == "x?y");                 // no continuation byte
    CHECK(forDisplay(String("x") + char(0x80) + char(0xBF) + "y") == "x??y");  // stray continuation bytes
    CHECK(forDisplay(String("x") + char(0xC0) + char(0xAF) + "y") == "x??y");  // overlong "/"
    CHECK(forDisplay(String("x") + char(0xED) + char(0xA0) + char(0x80) + "y") == "x???y");  // surrogate
    CHECK(forDisplay(String("x") + char(0xF8) + "y") == "x?y");
    // Whatever goes in, only printable ASCII comes out
    String noise;
    for (int c = 0; c < 256; c++) noise += (char)c;
    String out = forDisplay(noise + "Ћ€👍" + noise);
    bool ascii = true;
    for (size_t i = 0; i < out.length(); i++) {
        if ((uint8_t)out[i] < 0x20 || (uint8_t)out[i] > 0x7E) ascii = false;
    }
    CHECK(ascii);
}

static void testDisplayClipAndWrap() {
    using RealMeshText::clip;
    using RealMeshText::wrap;
    CHECK(clip("kratko", 10) == "kratko");
    CHECK(clip("tacno deset", 11) == "tacno deset");
    CHECK(clip("malo duze od deset", 10) == "malo du...");
    CHECK(clip("Cao, gde si? Javi se kad", 21) == "Cao, gde si? Javi...");   // no space before the dots
    CHECK(clip("abcdef", 3) == "abc");
    CHECK(clip("abcdef", 0) == "");
    auto one = wrap("Stizem uskoro", 20, 3);
    CHECK(one.size() == 1 && one[0] == "Stizem uskoro");
    auto two = wrap("Javi se kad stignes kuci molim te", 20, 3);
    CHECK(two.size() == 2 && two[0] == "Javi se kad stignes" && two[1] == "kuci molim te");
    auto cut = wrap("jedan dva tri cetiri pet sest sedam osam devet deset", 12, 2);
    CHECK(cut.size() == 2 && cut[0] == "jedan dva" && cut[1].length() == 12 && cut[1].substring(9) == "...");
    // A word longer than the line is split, never lost
    auto word = wrap("abcdefghijklmnopqrstuvwxyz", 10, 3);
    CHECK(word.size() == 3 && word[0] == "abcdefghij" && word[1] == "klmnopqrst" && word[2] == "uvwxyz");
    CHECK(wrap("   ", 10, 3).empty());
    CHECK(wrap("abc", 0, 3).empty() && wrap("abc", 5, 0).empty());
    // Every line fits
    auto many = wrap("ovo je jedna malo duza poruka koja ide u vise redova na ekranu cvora", 16, 4);
    bool fits = many.size() == 4;
    for (auto& l : many) fits = fits && l.length() <= 16 && !l.isEmpty();
    CHECK(fits);
}

static void testQuickMessagesList() {
    RealMeshQuickMessages q;
    CHECK(q.isDefault() && q.size() == 8);
    // Every default fits and reads well on the screen
    bool ok = true;
    for (auto t : q.texts) {
        String e;
        String copy = t;
        ok = ok && RealMeshQuickMessages::clean(copy, e) && copy == t && RealMeshText::forDisplay(t) == t;
    }
    CHECK(ok);
    String err;
    // Changing one, adding one, refusing past the limit
    CHECK(q.setAt(0, "  Dolazim  ", err) && q.texts[0] == "Dolazim" && !q.isDefault());
    CHECK(!q.setAt(8, "deveti", err) && err == "No such text" && q.size() == 8);
    CHECK(q.remove(7, err) && q.size() == 7);
    CHECK(q.setAt(7, "Nazad", err) && q.size() == 8 && q.texts[7] == "Nazad");
    CHECK(!q.setAt(10, "x", err));
    // Bad texts change nothing
    CHECK(!q.setAt(1, "   ", err) && err == "Empty text" && q.texts[1] == "Stizem uskoro");
    CHECK(!q.setAt(1, "red1\nred2", err) && q.texts[1] == "Stizem uskoro");
    CHECK(!q.setAt(1, String("tab\there"), err));
    String sixty, sixtyOne;
    for (int i = 0; i < 60; i++) sixty += 'x';
    sixtyOne = sixty + "x";
    CHECK(q.setAt(1, sixty, err));
    CHECK(!q.setAt(1, sixtyOne, err) && err == "Text longer than 60 bytes" && q.texts[1] == sixty);
    // 30 Cyrillic letters are 60 bytes: allowed; 31 are not
    String cyr30, cyr31;
    for (int i = 0; i < 30; i++) cyr30 += "ш";
    cyr31 = cyr30 + "ш";
    CHECK(q.setAt(2, cyr30, err) && !q.setAt(2, cyr31, err));
    // The list never becomes empty
    RealMeshQuickMessages small;
    CHECK(small.setAll({"jedan"}, err) && small.size() == 1);
    CHECK(!small.remove(0, err) && small.size() == 1);
    CHECK(!small.remove(3, err));
    CHECK(!small.setAll({}, err) && small.size() == 1);
    CHECK(!small.setAll({"1", "2", "3", "4", "5", "6", "7", "8", "9"}, err) && small.size() == 1);
    CHECK(!small.setAll({"dobar", ""}, err) && small.texts[0] == "jedan");
    CHECK(small.setAll({" Да ", "Не"}, err) && small.texts[0] == "Да" && small.size() == 2);
}

static void testQuickMessagesStorage() {
    RealMeshQuickMessages q;
    String err;
    CHECK(q.setAll({"Стижем", "Gde si?", "OK 👍"}, err));
    String stored = q.serialize();
    CHECK(stored == "Стижем\nGde si?\nOK 👍");
    RealMeshQuickMessages back = RealMeshQuickMessages::deserialize(stored);
    CHECK(back.texts == q.texts);
    // Nothing stored, or anything broken, gives the defaults
    CHECK(RealMeshQuickMessages::deserialize("").isDefault());
    CHECK(RealMeshQuickMessages::deserialize("a\n\nb").isDefault());
    CHECK(RealMeshQuickMessages::deserialize("1\n2\n3\n4\n5\n6\n7\n8\n9").isDefault());
    String longOne;
    for (int i = 0; i < 61; i++) longOne += 'y';
    CHECK(RealMeshQuickMessages::deserialize("ok\n" + longOne).isDefault());
    CHECK(RealMeshQuickMessages::deserialize("samo jedan").texts == std::vector<String>{"samo jedan"});
    // A full list of the longest texts round-trips
    RealMeshQuickMessages full;
    std::vector<String> big;
    for (int i = 0; i < 8; i++) {
        String t;
        for (int k = 0; k < 30; k++) t += "ж";
        big.push_back(t);
    }
    CHECK(full.setAll(big, err));
    CHECK(RealMeshQuickMessages::deserialize(full.serialize()).texts == big);
}

static void testQuickMenuButton() {
    RealMeshQuickMessages q;
    String err;
    CHECK(q.setAll({"prva", "druga", "treca"}, err));
    RealMeshQuickMenu m;
    m.enter();
    CHECK(m.index(3) == 0);
    // Short presses walk through the texts, then leave the screen
    CHECK(m.shortPress(3) == RealMeshQuickMenu::SHOW && m.index(3) == 1);
    CHECK(m.shortPress(3) == RealMeshQuickMenu::SHOW && m.index(3) == 2);
    CHECK(m.shortPress(3) == RealMeshQuickMenu::LEAVE && m.index(3) == 0);
    CHECK(m.shortPress(0) == RealMeshQuickMenu::LEAVE);
    // Long press sends the text shown, to the public channel by default
    m.enter();
    m.shortPress(3);
    String text, to;
    CHECK(m.longPress(1000, q, text, to) == RealMeshQuickMenu::SEND && text == "druga" && to == "");
    m.sent(1000, text, to);
    CHECK(m.sentTotal() == 1);
    // A second long press right away is a slip, not a second message
    CHECK(m.longPress(5000, q, text, to) == RealMeshQuickMenu::NONE && m.repeatsBlocked() == 1);
    CHECK(m.longPress(1000 + RealMeshQuickMenu::REPEAT_GUARD_MS, q, text, to) == RealMeshQuickMenu::SEND);
    // A different text goes at once
    m.shortPress(3);
    CHECK(m.longPress(5000, q, text, to) == RealMeshQuickMenu::SEND && text == "treca");
    // Entering again starts at the first text
    m.enter();
    CHECK(m.index(3) == 0);
    // The list got shorter while a later text was shown: start over
    m.shortPress(3);
    m.shortPress(3);
    RealMeshQuickMessages one;
    CHECK(one.setAll({"samo"}, err));
    CHECK(m.index(1) == 0);
    CHECK(m.longPress(90000, one, text, to) == RealMeshQuickMenu::SEND && text == "samo");
    RealMeshQuickMessages none;
    none.texts.clear();
    CHECK(m.longPress(90000, none, text, to) == RealMeshQuickMenu::NONE);
}

static void testQuickMenuReplyTarget() {
    RealMeshQuickMessages q;
    RealMeshQuickMenu m;
    String text, to;
    CHECK(m.target(0) == "");
    // Picking a direct message makes replies go to its sender for 15 minutes
    m.setReplyTarget("ana@test", 10000);
    CHECK(m.target(10000) == "ana@test");
    CHECK(m.longPress(20000, q, text, to) == RealMeshQuickMenu::SEND && to == "ana@test");
    m.sent(20000, text, to);
    CHECK(m.target(10000 + RealMeshQuickMenu::REPLY_TTL_MS - 1) == "ana@test");
    CHECK(m.target(10000 + RealMeshQuickMenu::REPLY_TTL_MS) == "");
    // The same text to another place is not a repeat
    CHECK(m.longPress(10000 + RealMeshQuickMenu::REPLY_TTL_MS, q, text, to) == RealMeshQuickMenu::SEND && to == "");
    // Clearing goes back to the public channel; the clock wrapping is fine
    m.setReplyTarget("mika@test", 0xFFFFF000UL);
    CHECK(m.target(0x00000100UL) == "mika@test");
    m.setReplyTarget("", 0x200);
    CHECK(m.target(0x300) == "");
}


// Every line fits the 250 px screen in its font, sits between the header
// and the footer line, and holds only printable ASCII
static bool screenLinesFit(const std::vector<RealMeshScreens::ScreenLine>& lines) {
    using namespace RealMeshScreens;
    for (const auto& l : lines) {
        if (l.text.isEmpty()) return false;
        if (l.x < 0 || l.x + (int)l.text.length() * charWidth(l.font) > X_RIGHT) return false;
        if (l.y < HEADER_BASELINE || l.y > CONTENT_BOTTOM - 4) return false;
        for (size_t i = 0; i < l.text.length(); i++) {
            uint8_t c = (uint8_t)l.text[i];
            if (c < 0x20 || c > 0x7E) return false;
        }
    }
    return true;
}

static bool screenHas(const std::vector<RealMeshScreens::ScreenLine>& lines, const String& text) {
    for (const auto& l : lines) if (l.text.indexOf(text) >= 0) return true;
    return false;
}

static RealMeshScreens::ScreenState busyScreen() {
    RealMeshScreens::ScreenState s;
    s.nodeName = "ana";
    s.address = "ana@beograd";
    s.role = "Client";
    s.uptime = "2h 5m";
    s.battery = "87%";
    s.knownNodes = 4;
    s.blePin = 4321;
    s.messages = {{"svet: mika@zemun", "Dobro jutro svima", 3700, false, false},
                  {"zoka@nbg", "Ћао, где си? Јави се кад стигнеш кући", 90, true, true}};
    s.quickIndex = 1;
    s.quickCount = 8;
    s.quickText = "Stizem uskoro";
    s.neighbours = {{"mika@zemun", 7.4f, 30}, {"pera@nbg", -3.6f, 4000}};
    return s;
}

static void testScreensLayout() {
    using namespace RealMeshScreens;
    CHECK(charsPerLine(FONT_SMALL) == 21 && charsPerLine(FONT_LARGE) == 17);
    ScreenState s = busyScreen();
    // Home: who we are, how many nodes, unread messages
    auto home = layout(s);
    CHECK(screenLinesFit(home));
    CHECK(home[0].text == "ana" && home[0].y == HEADER_BASELINE);
    CHECK(screenHas(home, "87%") && screenHas(home, "ana@beograd") && screenHas(home, "Cvorova u mrezi: 4"));
    CHECK(screenHas(home, "Nove poruke: 1"));
    // Messages: newest first, Cyrillic spelled in Latin, reply hint when one can reply
    s.screen = SCREEN_MESSAGES;
    auto msgs = layout(s);
    CHECK(screenLinesFit(msgs));
    CHECK(screenHas(msgs, "dugo=odgovor") && screenHas(msgs, "*zoka@nbg") && screenHas(msgs, "Cao, gde si? Javi..."));
    CHECK(screenHas(msgs, "1m") && screenHas(msgs, "1h"));
    size_t zoka = 0, mika = 0;
    for (size_t i = 0; i < msgs.size(); i++) {
        if (msgs[i].text == "*zoka@nbg") zoka = i;
        if (msgs[i].text == "svet: mika@zemun") mika = i;
    }
    CHECK(zoka && mika && zoka < mika);
    // No direct message: no reply hint
    ScreenState pub = s;
    pub.messages.pop_back();
    CHECK(!screenHas(layout(pub), "odgovor"));
    ScreenState empty = s;
    empty.messages.clear();
    CHECK(screenHas(layout(empty), "Nema poruka"));
    // Quick message: number, text, where it goes, what the button does
    s.screen = SCREEN_QUICK;
    auto q = layout(s);
    CHECK(screenLinesFit(q));
    CHECK(screenHas(q, "BRZA PORUKA 2/8") && screenHas(q, "Stizem uskoro") && screenHas(q, "Za: svet"));
    CHECK(screenHas(q, "dugo=salji"));
    s.quickTarget = "zoka@nbg";
    s.quickText = "Javi se kad stignes kuci, molim te lepo";
    q = layout(s);
    CHECK(screenLinesFit(q) && screenHas(q, "Za: zoka@nbg") && screenHas(q, "Javi se kad stignes"));
    CHECK(screenHas(q, "kuci, molim te lepo"));
    for (auto& l : q) if (l.text.indexOf("Javi") == 0) CHECK(l.font == FONT_BOLD);
    s.quickText = "Hvala!";
    for (auto& l : layout(s)) if (l.text == "Hvala!") CHECK(l.font == FONT_LARGE);
    ScreenState noQuick = s;
    noQuick.quickCount = 0;
    CHECK(screenHas(layout(noQuick), "Nema brzih poruka"));
    // Neighbours: address, SNR rounded, how long ago
    s.screen = SCREEN_NODES;
    auto n = layout(s);
    CHECK(screenLinesFit(n));
    CHECK(screenHas(n, "SUSEDI (2)") && screenHas(n, "mika@zemun") && screenHas(n, "7dB 30s") && screenHas(n, "-4dB 1h"));
    ScreenState alone = s;
    alone.neighbours.clear();
    CHECK(screenHas(layout(alone), "Jos nikog ne cujem"));
    // Node info: the pairing PIN with leading zeros
    s.screen = SCREEN_NODE_INFO;
    auto info = layout(s);
    CHECK(screenLinesFit(info));
    CHECK(screenHas(info, "PIN 004321") && screenHas(info, "Uloga: Client") && screenHas(info, "Telefon nije povezan"));
    s.phoneConnected = true;
    CHECK(screenHas(layout(s), "Telefon povezan"));
    // A notice covers any screen
    s.tempActive = true;
    s.tempTitle = "Upari telefon";
    s.tempText = "PIN: 004321";
    auto t = layout(s);
    CHECK(screenLinesFit(t) && screenHas(t, "Upari telefon") && screenHas(t, "PIN: 004321") && !screenHas(t, "Uloga"));
    CHECK(t[0].text == "ana");   // the header stays
}

static void testScreensLongAndOddText() {
    using namespace RealMeshScreens;
    ScreenState s = busyScreen();
    String longName;
    for (int i = 0; i < 40; i++) longName += "ж";
    s.nodeName = longName;
    s.address = longName + "@" + longName;
    s.battery = "!3%";
    s.messages.push_back({"👍👍👍👍👍👍👍👍👍👍👍👍👍👍👍👍👍👍👍👍👍👍👍👍", String("x\ny\tz") + char(0xC4), 999999, true, true});
    s.quickText = longName + " " + longName + " " + longName;
    s.quickTarget = longName + "@" + longName;
    for (int i = 0; i < 9; i++) s.neighbours.push_back({longName + "@" + longName, -20.0f, 86400UL * 3});
    s.tempTitle = longName;
    s.tempText = longName + " " + longName + " " + longName + " " + longName;
    bool fits = true;
    for (uint8_t screen = 0; screen < SCREEN_COUNT; screen++) {
        s.screen = screen;
        s.tempActive = false;
        auto lines = layout(s);
        fits = fits && screenLinesFit(lines) && lines.size() <= 12;
        // The battery is always shown, the name gives way to it
        fits = fits && screenHas(lines, "!3%");
        s.tempActive = true;
        fits = fits && screenLinesFit(layout(s));
    }
    CHECK(fits);
    s.tempActive = false;
    s.screen = SCREEN_NODES;
    auto n = layout(s);
    size_t rows = 0;
    for (auto& l : n) if (l.text.indexOf("dB") >= 0) rows++;
    CHECK(rows == 4 && screenHas(n, "SUSEDI (11)") && screenHas(n, "-20dB 3d"));
    CHECK(age(59) == "59s" && age(60) == "1m" && age(3599) == "59m" && age(3600) == "1h" && age(86400) == "1d");
    CHECK(snrText(-0.4f) == "0dB" && snrText(-0.6f) == "-1dB" && snrText(9.5f) == "10dB");
}

static void runV14Tests() {
    printf("\n== 0.14.0: node without a phone ==\n");
    testDisplayTextAscii();
    testDisplayTextSerbian();
    testDisplayTextUnknown();
    testDisplayClipAndWrap();
    testQuickMessagesList();
    testQuickMessagesStorage();
    testQuickMenuButton();
    testQuickMenuReplyTarget();
    testScreensLayout();
    testScreensLongAndOddText();
}
