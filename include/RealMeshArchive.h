#pragma once

// Archive a node can keep of the public channel ("svet"), for its own
// subdomain or for everything it hears. DESIGN.md calls these archive
// nodes: long-term storage is a service some nodes offer, not a job for
// every node. Short-term delivery (held messages, history replays) is
// separate and stays as it was.
//
// Anyone asks it with an ordinary direct message, like the bulletin board:
//
//   archive [page]            newest messages, four per answer
//   archive #<n>              one message in full
//   find <words> [page]       messages holding all the words (text or sender)
//   from <name> [page]        messages from name or name@subdomain
//   archive ?                 the commands
//
// The same words work in Serbian (архива, тражи, од). Other text is not
// the archive's, so the board or the owner gets it.
//
// The archive lives in two segment files in flash. New messages are
// appended to one; when it is full the other one is emptied and takes over,
// so the oldest half goes at once and nothing is ever rewritten in place.
// Ages count the archive's own clock: minutes the node was running, kept
// across restarts, so time while it was switched off is not counted.
//
// Storage is reached through ArchiveStorage, so the host tests run it in
// memory and the node runs it on LittleFS.

#include <Arduino.h>
#include <stdint.h>
#include <vector>

#include "RealMeshBbs.h"

class ArchiveStorage {
public:
    virtual ~ArchiveStorage() {}
    virtual size_t size(uint8_t segment) = 0;
    // Up to n bytes from offset; returns how many were read
    virtual size_t read(uint8_t segment, size_t offset, uint8_t* buffer, size_t n) = 0;
    virtual bool append(uint8_t segment, const uint8_t* data, size_t n) = 0;
    virtual void erase(uint8_t segment) = 0;
};

// For the tests (and a node without a file system: kept in RAM, small)
class MemoryArchiveStorage : public ArchiveStorage {
public:
    std::vector<uint8_t> files[2];
    size_t failAppendsAfter = (size_t)-1;   // tests: appends that work before writes start failing

    size_t size(uint8_t s) override { return files[s & 1].size(); }
    size_t read(uint8_t s, size_t offset, uint8_t* buffer, size_t n) override {
        const std::vector<uint8_t>& f = files[s & 1];
        if (offset >= f.size()) return 0;
        size_t count = f.size() - offset < n ? f.size() - offset : n;
        memcpy(buffer, f.data() + offset, count);
        return count;
    }
    bool append(uint8_t s, const uint8_t* data, size_t n) override {
        if (failAppendsAfter == 0) return false;
        if (failAppendsAfter != (size_t)-1) failAppendsAfter--;
        files[s & 1].insert(files[s & 1].end(), data, data + n);
        return true;
    }
    void erase(uint8_t s) override { files[s & 1].clear(); }
};

class RealMeshArchive {
public:
    static const size_t DEFAULT_SEGMENT_BYTES = 256UL * 1024UL;   // two of them: about 2000 messages
    static const size_t MAX_TEXT = 400;          // a whole public message
    static const size_t MAX_AUTHOR = 48;
    static const size_t PAGE = 4;                // messages per answer over the air
    static const size_t MAX_WINDOW = 512;        // newest matches a query can page back through
    static const size_t RECENT = 64;             // recent messages checked for repeats
    static const uint32_t REPEAT_MINUTES = 24UL * 60UL;
    static const uint8_t MAGIC = 0xA7;

    enum Scope : uint8_t { OWN_SUBDOMAIN = 0, EVERYTHING = 1 };

    struct Entry {
        uint32_t id = 0;
        uint32_t minute = 0;     // archive clock when it was sent
        bool own = false;        // this node sent it
        bool emergency = false;
        String author;
        String text;
    };

    struct Query {
        String words;            // lower case, all must appear (text or sender)
        String author;           // sender name or name@subdomain, lower case
        bool any() const { return words.length() || author.length(); }
    };

    struct Result {
        String answer;
        bool command = false;
    };

    bool enabled = false;
    Scope scope = OWN_SUBDOMAIN;
    RealMeshBbs::Language language = RealMeshBbs::SERBIAN;
    String ownSubdomain;         // lower case, for OWN_SUBDOMAIN
    size_t segmentBytes = DEFAULT_SEGMENT_BYTES;

    // Counters for the app
    uint32_t recorded = 0;       // since start
    uint32_t skipped = 0;        // repeats and other subdomains
    uint32_t answered = 0;
    uint32_t refused = 0;
    uint32_t writeErrors = 0;

    // Reads what the storage holds. savedClock is the clock value the node
    // kept (0 if none); the clock never goes back past the newest message.
    void begin(ArchiveStorage* s, uint32_t savedClock, uint32_t nowMs) {
        storage_ = s;
        count_ = 0;
        nextId_ = 1;
        current_ = 0;
        recent_.clear();
        uint32_t lastId[2] = {0, 0};
        uint32_t newestMinute = 0;
        size_t validEnd[2] = {0, 0};
        for (uint8_t seg = 0; seg < 2; seg++) {
            if (!storage_) break;
            size_t offset = 0;
            Entry e;
            size_t next;
            while (readAt(seg, offset, e, next)) {
                count_++;
                if (e.id > lastId[seg]) lastId[seg] = e.id;
                if (e.minute > newestMinute) newestMinute = e.minute;
                offset = next;
            }
            validEnd[seg] = offset;
        }
        current_ = lastId[1] > lastId[0] ? 1 : 0;
        uint32_t maxId = lastId[0] > lastId[1] ? lastId[0] : lastId[1];
        nextId_ = maxId + 1;
        baseMinute_ = savedClock > newestMinute ? savedClock : newestMinute;
        startMs_ = nowMs;
        if (storage_ && validEnd[current_] < storage_->size(current_)) {
            // A torn write at the end: append to the other segment from now on
            rotate();
        }
        // Remember the newest few for the repeat check
        std::vector<Entry> newest = collect(Query(), 0, RECENT, nullptr);
        for (size_t i = newest.size(); i-- > 0;) remember(newest[i]);
    }

    uint32_t clock(uint32_t nowMs) const { return baseMinute_ + (nowMs - startMs_) / 60000UL; }
    // 0.13.0: once the node learns the real time, the minutes it was off
    // (RealMeshClock::catchUpMinutes) are added so ages stay true
    void advance(uint32_t minutes) { baseMinute_ += minutes; }
    uint32_t count() const { return count_; }
    size_t bytes() {
        if (!storage_) return 0;
        return storage_->size(0) + storage_->size(1);
    }
    size_t maxBytes() const { return segmentBytes * 2; }

    // A public message heard (or sent by this node). ageMinutes: a history
    // replay that was sent that long ago. True when it was stored.
    bool record(const String& authorIn, const String& textIn, uint32_t nowMs, bool own = false,
                bool emergency = false, uint32_t ageMinutes = 0) {
        if (!enabled || !storage_) return false;
        String author = RealMeshBbs::lowerAscii(RealMeshBbs::trimmed(authorIn));
        if (!author.length() || !textIn.length()) return false;
        if (scope == OWN_SUBDOMAIN && !own && !emergency && subdomainOf(author) != ownSubdomain) {
            skipped++;
            return false;
        }
        Entry e;
        e.id = nextId_;
        uint32_t now = clock(nowMs);
        e.minute = ageMinutes > now ? 0 : now - ageMinutes;
        e.own = own;
        e.emergency = emergency;
        e.author = RealMeshBbs::cut(author, MAX_AUTHOR);
        e.text = RealMeshBbs::cut(textIn, MAX_TEXT);
        if (isRepeat(e)) {
            skipped++;
            return false;
        }
        std::vector<uint8_t> rec = encode(e);
        if (rec.size() > segmentBytes) return false;
        if (storage_->size(current_) + rec.size() > segmentBytes) rotate();
        if (!storage_->append(current_, rec.data(), rec.size())) {
            writeErrors++;
            return false;
        }
        nextId_++;
        count_++;
        recorded++;
        remember(e);
        return true;
    }

    // Empties both segments; the id keeps counting so old references stay wrong, not misleading
    void clear() {
        if (!storage_) return;
        storage_->erase(0);
        storage_->erase(1);
        current_ = 0;
        count_ = 0;
        recent_.clear();
    }

    // Newest first: the matches from offset on, at most n. total gets the
    // number of matches (counted to the end of the archive).
    std::vector<Entry> page(const Query& q, size_t offset, size_t n, size_t* total) {
        return collect(q, offset, n, total);
    }

    bool find(uint32_t id, Entry& out) {
        bool found = false;
        forEach([&](const Entry& e) {
            if (e.id == id) {
                out = e;
                found = true;
            }
        });
        return found;
    }

    // One direct message to this node: answered when it is an archive command
    Result handle(const String& fromIn, const String& textIn, uint32_t nowMs) {
        Result r;
        if (!enabled || !storage_) return r;
        String text = RealMeshBbs::trimmed(textIn);
        String word, rest;
        RealMeshBbs::splitWord(text, word, rest);
        Command c = commandOf(RealMeshBbs::lower(word));
        if (c == NONE) return r;
        r.command = true;
        String from = RealMeshBbs::lowerAscii(RealMeshBbs::trimmed(fromIn));
        if (!allowAnswer(from, nowMs)) {
            refused++;
            return r;
        }
        answered++;
        uint32_t now = clock(nowMs);
        if (c == ARCHIVE) {
            if (rest == "?" || RealMeshBbs::lower(rest) == "help" || RealMeshBbs::lower(rest) == "помоћ") {
                r.answer = helpText();
            } else if (rest.startsWith("#")) {
                r.answer = fullAnswer(rest.substring(1), now);
            } else {
                r.answer = listAnswer(Query(), pageOf(rest), now, String());
            }
            return r;
        }
        // find / from: the last word may be a page number
        long pageNo = 1;
        String args = rest;
        int lastSpace = args.lastIndexOf(' ');
        String last = lastSpace < 0 ? args : args.substring(lastSpace + 1);
        if (lastSpace >= 0 && isNumber(last)) {
            pageNo = last.toInt();
            args = args.substring(0, lastSpace);
            args.trim();
        }
        if (!args.length()) {
            r.answer = helpText();
            return r;
        }
        Query q;
        String again;
        if (c == FIND) {
            q.words = RealMeshBbs::lower(args);
            again = say("тражи ", "find ") + args;
        } else {
            q.author = RealMeshBbs::lowerAscii(args);
            again = say("од ", "from ") + args;
        }
        r.answer = listAnswer(q, pageNo, now, again);
        return r;
    }

    // ---- text helpers --------------------------------------------------
    static String subdomainOf(const String& address) {
        int at = address.indexOf('@');
        return at < 0 ? String() : address.substring(at + 1);
    }

    static bool matches(const Query& q, const Entry& e) {
        if (q.author.length()) {
            bool full = q.author.indexOf('@') >= 0;
            if (full ? e.author != q.author : !e.author.startsWith(q.author + "@")) return false;
        }
        if (q.words.length()) {
            String hay = RealMeshBbs::lower(e.text) + " " + e.author;
            String words = q.words;
            while (words.length()) {
                String w, rest;
                RealMeshBbs::splitWord(words, w, rest);
                if (w.length() && hay.indexOf(w) < 0) return false;
                words = rest;
            }
        }
        return true;
    }

    // ---- record format (also used by the tests) ------------------------
    // magic u8, body length u16, then id u32, minute u32, flags u8,
    // author (u8 length + bytes), text (u16 length + bytes)
    static std::vector<uint8_t> encode(const Entry& e) {
        std::vector<uint8_t> body;
        put32(body, e.id);
        put32(body, e.minute);
        body.push_back((uint8_t)((e.own ? 1 : 0) | (e.emergency ? 2 : 0)));
        size_t a = e.author.length() > 255 ? 255 : e.author.length();
        body.push_back((uint8_t)a);
        for (size_t i = 0; i < a; i++) body.push_back((uint8_t)e.author[i]);
        size_t t = e.text.length() > MAX_TEXT ? MAX_TEXT : e.text.length();
        body.push_back((uint8_t)t);
        body.push_back((uint8_t)(t >> 8));
        for (size_t i = 0; i < t; i++) body.push_back((uint8_t)e.text[i]);
        std::vector<uint8_t> out;
        out.push_back((uint8_t)MAGIC);
        out.push_back((uint8_t)body.size());
        out.push_back((uint8_t)(body.size() >> 8));
        out.insert(out.end(), body.begin(), body.end());
        return out;
    }

    static bool decode(const uint8_t* body, size_t len, Entry& e) {
        if (len < 4 + 4 + 1 + 1 + 2) return false;
        size_t n = 0;
        e.id = get32(body, n);
        e.minute = get32(body, n);
        uint8_t flags = body[n++];
        e.own = flags & 1;
        e.emergency = (flags & 2) != 0;
        size_t a = body[n++];
        if (n + a + 2 > len) return false;
        e.author = String((const char*)body + n, a);
        n += a;
        size_t t = body[n] | (body[n + 1] << 8);
        n += 2;
        if (n + t != len || t > MAX_TEXT) return false;
        e.text = String((const char*)body + n, t);
        return e.id != 0;
    }

private:
    enum Command { NONE, ARCHIVE, FIND, FROM };

    struct Asker {
        String address;
        uint32_t windowStartMs = 0;
        uint8_t answers = 0;
    };

    struct Recent {
        uint32_t hash;
        uint32_t minute;
    };

    ArchiveStorage* storage_ = nullptr;
    uint8_t current_ = 0;
    uint32_t count_ = 0;
    uint32_t nextId_ = 1;
    uint32_t baseMinute_ = 0;
    uint32_t startMs_ = 0;
    std::vector<Recent> recent_;
    std::vector<Asker> askers_;

    static Command commandOf(const String& w) {
        if (w == "archive" || w == "архива" || w == "arhiva") return ARCHIVE;
        if (w == "find" || w == "search" || w == "тражи" || w == "trazi" || w == "traži") return FIND;
        if (w == "from" || w == "од" || w == "od") return FROM;
        return NONE;
    }

    String say(const char* sr, const char* en) const {
        return String(language == RealMeshBbs::ENGLISH ? en : sr);
    }

    String helpText() const {
        return say("Архива јавног канала. Команде: архива [страна], архива #Н, тражи речи [страна], од име [страна].",
                   "Public channel archive. Commands: archive [page], archive #N, find words [page], from name [page].");
    }

    static bool isNumber(const String& s) {
        if (!s.length() || s.length() > 6) return false;
        for (size_t i = 0; i < s.length(); i++) {
            if (s[i] < '0' || s[i] > '9') return false;
        }
        return true;
    }

    static long pageOf(const String& s) {
        long p = isNumber(s) ? s.toInt() : 1;
        return p < 1 ? 1 : p;
    }

    bool allowAnswer(const String& from, uint32_t nowMs) {
        Asker* a = nullptr;
        for (Asker& x : askers_) {
            if (x.address == from) a = &x;
        }
        if (!a) {
            if (askers_.size() >= RealMeshBbs::MAX_SENDERS) askers_.erase(askers_.begin());
            Asker fresh;
            fresh.address = from;
            askers_.push_back(fresh);
            a = &askers_.back();
        }
        if (!a->windowStartMs || nowMs - a->windowStartMs >= RealMeshBbs::ANSWER_WINDOW_MS) {
            a->windowStartMs = nowMs ? nowMs : 1;
            a->answers = 0;
        }
        if (a->answers >= RealMeshBbs::ANSWERS_PER_WINDOW) return false;
        a->answers++;
        return true;
    }

    String ageText(uint32_t minutes) const {
        if (minutes < 60) return String((unsigned long)minutes) + say(" мин", " min");
        if (minutes < 48 * 60) return String((unsigned long)(minutes / 60)) + say(" ч", " h");
        return String((unsigned long)(minutes / 1440)) + say(" д", " d");
    }

    uint32_t ageOf(const Entry& e, uint32_t now) const { return now > e.minute ? now - e.minute : 0; }

    String line(const Entry& e, uint32_t now, size_t budget) const {
        String s = "#" + String((unsigned long)e.id) + " " + e.author + " " + ageText(ageOf(e, now)) + ": ";
        if (s.length() >= budget) return RealMeshBbs::cut(s, budget);
        size_t room = budget - s.length();
        if (e.text.length() <= room) return s + e.text;
        const size_t ellipsis = 3;
        if (room <= ellipsis) return s;
        return s + RealMeshBbs::cut(e.text, room - ellipsis) + "…";
    }

    String listAnswer(const Query& q, long pageNo, uint32_t now, const String& again) {
        if (pageNo < 1) pageNo = 1;
        size_t offset = (size_t)(pageNo - 1) * PAGE;
        size_t total = 0;
        std::vector<Entry> shown = collect(q, offset, PAGE, &total);
        if (!total) {
            return q.any() ? say("Ништа није нађено.", "Nothing found.") : say("Архива је празна.", "The archive is empty.");
        }
        if (shown.empty()) {
            return say("Нема те стране. Порука: ", "No such page. Messages: ") + String((unsigned long)total) + ".";
        }
        String answer = say("Архива ", "Archive ") + String((unsigned long)(offset + 1)) + "-" +
                        String((unsigned long)(offset + shown.size())) + say(" од ", " of ") +
                        String((unsigned long)total) + ":";
        size_t budget = RealMeshBbs::lineBudget(answer);
        for (const Entry& e : shown) RealMeshBbs::append(answer, line(e, now, budget));
        if (offset + shown.size() < total) {
            String more = again.length() ? again + " " + String((long)(pageNo + 1))
                                         : say("архива ", "archive ") + String((long)(pageNo + 1));
            RealMeshBbs::append(answer, say("Још: ", "More: ") + RealMeshBbs::cut(more, 26));
        }
        return answer;
    }

    String fullAnswer(const String& idText, uint32_t now) {
        Entry e;
        if (!isNumber(idText) || !find((uint32_t)idText.toInt(), e)) {
            return say("Нема поруке #", "No message #") + RealMeshBbs::cut(idText, 8) + ".";
        }
        String head = "#" + String((unsigned long)e.id) + " " + e.author + " " + ageText(ageOf(e, now)) + ":\n";
        size_t room = RealMeshBbs::MAX_ANSWER > head.length() ? RealMeshBbs::MAX_ANSWER - head.length() : 0;
        return head + RealMeshBbs::cut(e.text, room);
    }

    // Walks every stored message, oldest first
    template <typename F>
    void forEach(F f) {
        if (!storage_) return;
        uint8_t order[2] = {(uint8_t)(1 - current_), current_};
        for (uint8_t seg : order) {
            size_t offset = 0;
            Entry e;
            size_t next;
            while (readAt(seg, offset, e, next)) {
                f(e);
                offset = next;
            }
        }
    }

    struct Spot {
        uint8_t seg;
        uint32_t offset;
    };

    std::vector<Entry> collect(const Query& q, size_t offset, size_t n, size_t* total) {
        std::vector<Entry> out;
        if (total) *total = 0;
        if (!storage_ || !n) return out;
        size_t window = offset + n;
        if (window > MAX_WINDOW) window = MAX_WINDOW;
        std::vector<Spot> ring(window);
        size_t matched = 0;
        uint8_t order[2] = {(uint8_t)(1 - current_), current_};
        for (uint8_t seg : order) {
            size_t at = 0;
            Entry e;
            size_t next;
            while (readAt(seg, at, e, next)) {
                if (matches(q, e)) {
                    ring[matched % window] = Spot{seg, (uint32_t)at};
                    matched++;
                }
                at = next;
            }
        }
        if (total) *total = matched;
        for (size_t k = offset; k < offset + n && k < matched && k < window; k++) {
            const Spot& s = ring[(matched - 1 - k) % window];
            Entry e;
            size_t next;
            if (readAt(s.seg, s.offset, e, next)) out.push_back(e);
        }
        return out;
    }

    bool readAt(uint8_t seg, size_t offset, Entry& e, size_t& next) {
        uint8_t head[3];
        if (storage_->read(seg, offset, head, 3) != 3 || head[0] != MAGIC) return false;
        size_t len = head[1] | (head[2] << 8);
        if (!len || len > 4 + 4 + 1 + 1 + 255 + 2 + MAX_TEXT) return false;
        std::vector<uint8_t> body(len);
        if (storage_->read(seg, offset + 3, body.data(), len) != len) return false;
        if (!decode(body.data(), len, e)) return false;
        next = offset + 3 + len;
        return true;
    }

    void rotate() {
        uint8_t other = 1 - current_;
        // Count what goes with the other segment
        size_t at = 0;
        Entry e;
        size_t next;
        uint32_t gone = 0;
        while (readAt(other, at, e, next)) {
            gone++;
            at = next;
        }
        storage_->erase(other);
        count_ = count_ > gone ? count_ - gone : 0;
        current_ = other;
    }

    static uint32_t hashOf(const Entry& e) {
        uint32_t h = 2166136261UL;   // FNV-1a over sender and text
        auto add = [&h](const String& s) {
            for (size_t i = 0; i < s.length(); i++) {
                h ^= (uint8_t)s[i];
                h *= 16777619UL;
            }
            h ^= 0xFF;
            h *= 16777619UL;
        };
        add(e.author);
        add(e.text);
        return h;
    }

    bool isRepeat(const Entry& e) const {
        uint32_t h = hashOf(e);
        for (const Recent& r : recent_) {
            uint32_t apart = r.minute > e.minute ? r.minute - e.minute : e.minute - r.minute;
            if (r.hash == h && apart < REPEAT_MINUTES) return true;
        }
        return false;
    }

    void remember(const Entry& e) {
        if (recent_.size() >= RECENT) recent_.erase(recent_.begin());
        recent_.push_back(Recent{hashOf(e), e.minute});
    }

    static void put32(std::vector<uint8_t>& out, uint32_t v) {
        for (int i = 0; i < 4; i++) out.push_back((uint8_t)(v >> (8 * i)));
    }
    static uint32_t get32(const uint8_t* in, size_t& n) {
        uint32_t v = (uint32_t)in[n] | ((uint32_t)in[n + 1] << 8) | ((uint32_t)in[n + 2] << 16) |
                     ((uint32_t)in[n + 3] << 24);
        n += 4;
        return v;
    }
};
