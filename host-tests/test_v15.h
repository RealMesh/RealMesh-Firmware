// Tests for 0.15.0: waypoints and neighbour info
#include "RealMeshWaypoints.h"
#include "RealMeshNeighbourInfo.h"

static RealMeshWaypoint makePoint(uint16_t id, const char* author, const char* name = "Most") {
    RealMeshWaypoint w;
    w.id = id;
    w.author = author;
    w.lat = 452671234;     // 45.2671234 (Novi Sad)
    w.lon = 198330567;
    w.name = name;
    w.note = "";
    return w;
}

static String esc(const char* rest) {
    String s;
    s += (char)0x1B;
    s += rest;
    return s;
}

static void testWaypointTextRoundTrip() {
    using namespace RealMeshWaypointText;
    RealMeshWaypoint w = makePoint(0xbeef, "ana@ns", "Kod mosta");
    w.note = "Ponesi vodu; ima mesta za 5";
    w.icon = 'f';
    w.expires = 1797336000UL;
    String text = encode(w);
    CHECK(isWaypointText(text));
    CHECK(text == esc("Wbeef;452671234;198330567;1797336000;f;Kod mosta;Ponesi vodu; ima mesta za 5"));
    RealMeshWaypoint r;
    CHECK(parse(text, r) == ADD);
    CHECK(r.id == 0xbeef && r.lat == w.lat && r.lon == w.lon && r.expires == w.expires);
    CHECK(r.icon == 'f' && r.name == "Kod mosta" && r.note == w.note);
    // Negative coordinates and the corners of the map survive exactly
    w.lat = -339249000; w.lon = -1800000000; w.expires = 0; w.icon = '-'; w.note = "";
    CHECK(parse(encode(w), r) == ADD);
    CHECK(r.lat == -339249000 && r.lon == -1800000000 && r.expires == 0 && r.icon == '-' && r.note == "");
    w.lat = 900000000; w.lon = 1800000000;
    CHECK(parse(encode(w), r) == ADD && r.lat == 900000000 && r.lon == 1800000000);
    // Cyrillic names (bytes, not letters, are counted)
    w.name = "Код моста";
    CHECK(parse(encode(w), r) == ADD && r.name == "Код моста");
    // Delete
    CHECK(encodeDelete(0x00a1) == esc("W00a1;del"));
    CHECK(parse(encodeDelete(0x00a1), r) == DELETE && r.id == 0x00a1);
    // Upper case hex from someone else's implementation is fine
    CHECK(parse(esc("WBEEF;1;1;0;-;x;"), r) == ADD && r.id == 0xbeef);
}

static void testWaypointTextRefused() {
    using namespace RealMeshWaypointText;
    RealMeshWaypoint r;
    r.name = "untouched";
    CHECK(parse("W0001;1;1;0;-;x;", r) == NOT_WAYPOINT);
    CHECK(parse(esc("A0001 status"), r) == NOT_WAYPOINT);
    CHECK(parse("", r) == NOT_WAYPOINT);
    const char* bad[] = {
        "W", "W0001", "W001;1;1;0;-;x;", "W00001;1;1;0;-;x;", "Wxyz1;1;1;0;-;x;",
        "W0001;1;1;0;-;x",                 // a field short
        "W0001;;1;0;-;x;", "W0001;1;;0;-;x;", "W0001;1;1;;-;x;",
        "W0001;1.5;1;0;-;x;", "W0001;+1;1;0;-;x;", "W0001;1;1;-5;-;x;", "W0001;- ;1;0;-;x;",
        "W0001;900000001;1;0;-;x;", "W0001;1;-1800000001;0;-;x;", "W0001;12345678901;1;0;-;x;",
        "W0001;0;0;0;-;x;",               // no position
        "W0001;1;1;0;-;;",                // no name
        "W0001;1;1;0;A;x;", "W0001;1;1;0;ab;x;", "W0001;1;1;0;;x;",
        "W0001;1;1;100;-;x;",             // expiry before 2026
        "W0001;1;1;4294967296;-;x;",      // does not fit
        "W0001;dele", "W0001;del;x",
    };
    for (const char* b : bad) {
        bool refused = parse(esc(b), r) == BAD;
        if (!refused) printf("  accepted: %s\n", b);
        CHECK(refused);
    }
    CHECK(r.name == "untouched");
    // Lengths: name 30 bytes and note 100 bytes fit, one more doesn't
    RealMeshWaypoint w = makePoint(1, "a@b");
    w.name = String(std::string(30, 'n'));
    w.note = String(std::string(100, 'o'));
    CHECK(problem(w) == "");
    CHECK(parse(encode(w), r) == ADD);
    w.name = String(std::string(31, 'n'));
    CHECK(problem(w).length() > 0 && parse(encode(w), r) == BAD);
    w.name = "ok";
    w.note = String(std::string(101, 'o'));
    CHECK(problem(w).length() > 0 && parse(encode(w), r) == BAD);
    w.note = "two\nlines";
    CHECK(problem(w) == "Line breaks are not allowed");
    w.note = "";
    w.name = "a;b";
    CHECK(problem(w) == "Name cannot hold ';'");
}

static void testWaypointStore() {
    RealMeshWaypointStore s;
    s.owner = "me@ns";
    const uint32_t now = 1797336000UL;
    RealMeshWaypoint a = makePoint(1, "ana@ns", "Most");
    a.heardAtMs = 100;
    CHECK(s.put(a, now) == RealMeshWaypointStore::ADDED);
    CHECK(s.changed());
    s.markSaved();
    // The same author and id moves it
    a.lat += 1000;
    a.name = "Most 2";
    CHECK(s.put(a, now) == RealMeshWaypointStore::UPDATED);
    CHECK(s.all().size() == 1 && s.all()[0].name == "Most 2" && s.all()[0].lat == 452672234);
    // The same id from another author is another point
    RealMeshWaypoint b = makePoint(1, "mika@ns", "Cesma");
    CHECK(s.put(b, now) == RealMeshWaypointStore::ADDED);
    CHECK(s.all().size() == 2);
    // Only the author can delete
    CHECK(!s.remove("mika@ns", 2));
    CHECK(s.remove("mika@ns", 1));
    CHECK(s.get("mika@ns", 1) == nullptr && s.get("ana@ns", 1) != nullptr);
    // Already expired: not kept; moving a kept one into the past deletes it
    RealMeshWaypoint old = makePoint(5, "zika@ns");
    old.expires = now - 1;
    CHECK(s.put(old, now) == RealMeshWaypointStore::IGNORED);
    a.expires = now;
    CHECK(s.put(a, now) == RealMeshWaypointStore::DELETED);
    CHECK(s.all().empty());
    // Without a clock nothing expires yet
    CHECK(s.put(old, 0) == RealMeshWaypointStore::ADDED);
    CHECK(s.expire(0) == 0 && s.all().size() == 1);
    CHECK(s.expire(now) == 1 && s.all().empty());
    // A point with no end stays
    CHECK(s.put(makePoint(9, "ana@ns"), now) == RealMeshWaypointStore::ADDED);
    CHECK(s.expire(now + 100000000UL) == 0);
}

static void testWaypointStoreLimits() {
    RealMeshWaypointStore s;
    s.owner = "me@ns";
    const uint32_t now = 1797336000UL;
    // One author gets 8 points, the ninth is refused (moving one is still fine)
    for (uint16_t i = 1; i <= 8; i++) CHECK(s.put(makePoint(i, "spam@ns"), now) == RealMeshWaypointStore::ADDED);
    CHECK(s.put(makePoint(9, "spam@ns"), now) == RealMeshWaypointStore::REFUSED);
    CHECK(s.put(makePoint(3, "spam@ns", "moved"), now) == RealMeshWaypointStore::UPDATED);
    CHECK(s.countBy("spam@ns") == 8);
    // Fill up to 32 with others; our own are counted too
    uint32_t t = 1000;
    for (int author = 0; author < 3; author++) {
        for (uint16_t i = 1; i <= 8; i++) {
            RealMeshWaypoint w = makePoint(i, author == 0 ? "me@ns" : author == 1 ? "a1@ns" : "a2@ns");
            w.heardAtMs = t++;
            CHECK(s.put(w, now) == RealMeshWaypointStore::ADDED);
        }
    }
    CHECK(s.all().size() == 32);
    // The 33rd pushes out the one heard longest ago that isn't ours (spam's, heard at 0)
    RealMeshWaypoint late = makePoint(1, "new@ns");
    late.heardAtMs = 99999;
    CHECK(s.put(late, now) == RealMeshWaypointStore::ADDED);
    CHECK(s.all().size() == 32 && s.countBy("spam@ns") == 7 && s.countBy("me@ns") == 8);
    // When only our own are left nothing is pushed out
    RealMeshWaypointStore own;
    own.owner = "me@ns";
    // Our own are limited per author too, so fill with 4 authors of whom 3 are pushed out
    for (int author = 0; author < 4; author++) {
        for (uint16_t i = 1; i <= 8; i++) {
            const char* names[] = {"me@ns", "x1@ns", "x2@ns", "x3@ns"};
            CHECK(own.put(makePoint(i, names[author]), now) == RealMeshWaypointStore::ADDED);
        }
    }
    for (uint16_t i = 1; i <= 24; i++) {
        const char* fresh[] = {"y1@ns", "y2@ns", "y3@ns"};
        RealMeshWaypoint w = makePoint((uint16_t)(i % 8 + 1), fresh[(i - 1) / 8]);
        w.heardAtMs = 5000 + i;
        CHECK(own.put(w, now) == RealMeshWaypointStore::ADDED);
    }
    CHECK(own.countBy("me@ns") == 8 && own.countBy("x1@ns") == 0 && own.all().size() == 32);
    // freeId skips our own ids and 0
    CHECK(own.freeId(1) == 9);
    CHECK(own.freeId(0) == 9);
    CHECK(own.freeId(500) == 500);
}

static void testWaypointStoreSaved() {
    RealMeshWaypointStore s;
    s.owner = "me@ns";
    RealMeshWaypoint a = makePoint(0x10, "ana@ns", "Код моста");
    a.note = "tab\tnot allowed";
    CHECK(RealMeshWaypointText::problem(a).length() > 0);
    a.note = "unit\x1f" "separator";
    CHECK(RealMeshWaypointText::problem(a).length() > 0);
    a.note = "delete\x7f" "char";
    CHECK(RealMeshWaypointText::problem(a).length() > 0);
    a.note = "Bunar; dubok 10 m";
    a.to = "#planina";
    a.expires = 1797336000UL;
    a.icon = 'w';
    RealMeshWaypoint b = makePoint(0x20, "me@ns", "Start");
    b.to = "";
    s.put(a, 0);
    s.put(b, 0);
    String saved = s.serialize();
    RealMeshWaypointStore r;
    r.owner = "me@ns";
    r.deserialize(saved, 777);
    CHECK(!r.changed());
    CHECK(r.all().size() == 2);
    const RealMeshWaypoint* ra = r.get("ana@ns", 0x10);
    CHECK(ra && ra->name == "Код моста" && ra->note == "Bunar; dubok 10 m" && ra->to == "#planina");
    CHECK(ra && ra->expires == 1797336000UL && ra->icon == 'w' && ra->heardAtMs == 777);
    CHECK(r.serialize() == saved);
    // Broken lines are skipped, good ones kept, duplicates once
    String mixed = String("garbage\n") + "x@y\t\tnot a waypoint\n" + "noat\t\t0001;1;1;0;-;n;\n" + saved + saved;
    r.deserialize(mixed, 1);
    CHECK(r.all().size() == 2);
    r.deserialize("", 1);
    CHECK(r.all().empty());
    // A saved file never gives one author more than MAX_PER_AUTHOR points
    String crowded;
    for (int i = 1; i <= 12; i++) {
        RealMeshWaypointStore one;
        one.owner = "me@ns";
        one.put(makePoint((uint16_t)i, "ana@ns", "T"), 0);
        crowded += one.serialize();
    }
    r.deserialize(crowded, 1);
    CHECK(r.countBy("ana@ns") == RealMeshWaypointStore::MAX_PER_AUTHOR);
}

static void testNeighbourInfoText() {
    using namespace RealMeshNeighbourInfo;
    CHECK(isQuestion(question()));
    CHECK(question() == esc("N?"));
    CHECK(!isQuestion(esc("N?x")) && !isQuestion("N?") && !isQuestion(esc("W?")));
    std::vector<Entry> list = {
        {"weak@ns", -75, -118, 30},
        {"strong@ns", 92, -61, 0},
        {"mid@ns", 10, -95, 3},
    };
    String a = answer(true, list);
    CHECK(a == esc("N=b;strong@ns:92:-61:0,mid@ns:10:-95:3,weak@ns:-75:-118:30"));
    Answer r;
    CHECK(parseAnswer(a, r));
    CHECK(r.backbone && r.entries.size() == 3);
    CHECK(r.entries[0].address == "strong@ns" && r.entries[0].snrTenths == 92 && r.entries[0].rssi == -61);
    CHECK(r.entries[2].ageMin == 30);
    // No neighbours is still an answer
    CHECK(parseAnswer(answer(false, {}), r) && !r.backbone && r.entries.empty());
    // Addresses that would break the format are left out
    CHECK(answer(false, {{"a:b@ns", 1, -50, 0}, {"", 1, -50, 0}, {"ok@ns", 1, -50, 0}}) == esc("N=c;ok@ns:1:-50:0"));
    const char* bad[] = {"N=", "N=x;", "N=c", "N=cx", "N=c;a@b:1:-50", "N=c;a@b:1:-50:0:9", "N=c;ab:1:-50:0",
                         "N=c;@b:1:-50:0", "N=c;a@b:x:-50:0", "N=c;a@b:1:5:0", "N=c;a@b:1:-50:-1",
                         "N=c;a@b:501:-50:0", "N=c;a@b:1:-50:0,", "N?", "W=c;"};
    for (const char* b : bad) {
        bool refused = !parseAnswer(esc(b), r);
        if (!refused) printf("  accepted: %s\n", b);
        CHECK(refused);
    }
}

static void testNeighbourInfoFits() {
    using namespace RealMeshNeighbourInfo;
    std::vector<Entry> many;
    for (int i = 0; i < 40; i++) {
        char name[40];
        snprintf(name, sizeof(name), "node%02d-with-a-long-name@subdomain", i);
        many.push_back({name, (int16_t)(i * 3 - 60), (int16_t)(-120 + i), (uint16_t)i});
    }
    String a = answer(false, many);
    CHECK(a.length() <= MAX_BYTES);
    CHECK(a.length() <= 300);   // what the docs promise; it must fit in one message
    Answer r;
    CHECK(parseAnswer(a, r));
    CHECK(r.entries.size() >= 5 && r.entries.size() < 16);
    // The best ones are the ones kept
    CHECK(r.entries[0].snrTenths == 39 * 3 - 60);
    for (size_t i = 1; i < r.entries.size(); i++) CHECK(r.entries[i - 1].snrTenths >= r.entries[i].snrTenths);
    // Short names: never more than 16
    std::vector<Entry> shortNames;
    for (int i = 0; i < 30; i++) shortNames.push_back({String("n") + String(i) + "@s", 0, -90, 0});
    CHECK(parseAnswer(answer(false, shortNames), r) && r.entries.size() == MAX_ENTRIES);
}

static void testNeighbourInfoGuard() {
    RealMeshNeighbourInfo::Guard g;
    CHECK(g.allow("a@ns", 1000));
    CHECK(!g.allow("a@ns", 1000 + 59999));
    CHECK(g.allow("b@ns", 2000));
    CHECK(g.allow("a@ns", 1000 + 60000));
    CHECK(g.answered == 3 && g.refused == 1);
    // Across the millis() wrap
    CHECK(g.allow("w@ns", 0xFFFFFF00UL));
    CHECK(!g.allow("w@ns", 0x100));
    CHECK(g.allow("w@ns", 60000));
    // Many askers: the oldest is forgotten, so it may ask again at once
    RealMeshNeighbourInfo::Guard h;
    for (int i = 0; i < 9; i++) CHECK(h.allow(String("x") + String(i) + "@ns", 100 + i));
    CHECK(h.allow("x0@ns", 200));
    CHECK(!h.allow("x8@ns", 200));
    h.enabled = false;
    CHECK(!h.allow("new@ns", 999999));
}

static void runV15Tests() {
    testWaypointTextRoundTrip();
    testWaypointTextRefused();
    testWaypointStore();
    testWaypointStoreLimits();
    testWaypointStoreSaved();
    testNeighbourInfoText();
    testNeighbourInfoFits();
    testNeighbourInfoGuard();
}
