#pragma once

// Bulletin board (BBS) a node can host for its area. Anyone sends the node
// an ordinary direct message with a command and gets the answer back as a
// direct message, so it needs no new packet type and works from any app or
// from the serial console:
//
//   help | ?                    the commands
//   list [page] [#topic]        newest posts, four per answer
//   new                         posts since your last visit
//   read <n>                    one post in full
//   post [#topic] <text>        add a post (up to 200 bytes)
//   del <n>                     remove your own post (the owner: any post)
//   topics                      topics with how many posts each
//
// The same words work in Serbian Cyrillic (помоћ, листа, ново, читај,
// објави, обриши, теме). Answers come in the board's language.
//
// Airtime is what the board protects first: each sender gets at most a few
// answers every ten minutes and a few posts an hour; past that it stays
// silent. Text that isn't a command gets the help once an hour at most and
// is otherwise left for the owner to read as an ordinary message.
//
// Everything is plain data so the host tests can run it; the node stores
// serialize() in flash and answers through its normal direct messages.

#include <Arduino.h>
#include <stdint.h>
#include <utility>
#include <vector>

class RealMeshBbs {
public:
    static const size_t MAX_POSTS = 40;
    static const size_t MAX_TEXT = 200;        // bytes of one post
    static const size_t MAX_TOPIC = 16;        // bytes of a topic
    static const size_t MAX_ANSWER = 360;      // bytes of one answer (a message holds 400)
    static const size_t PAGE = 4;              // posts per list answer
    static const size_t MAX_SENDERS = 32;      // senders remembered for limits and "new"
    static const uint8_t ANSWERS_PER_WINDOW = 6;
    static const uint32_t ANSWER_WINDOW_MS = 10UL * 60UL * 1000UL;
    static const uint8_t POSTS_PER_HOUR = 3;
    static const uint32_t HOUR_MS = 3600UL * 1000UL;
    static const uint8_t DEFAULT_MAX_AGE_DAYS = 14;

    enum Language : uint8_t { SERBIAN = 0, ENGLISH = 1 };

    struct Post {
        uint16_t id = 0;
        String author;      // name@subdomain
        String topic;       // lower case, may be empty
        String text;
        uint32_t postedAtMs = 0;
    };

    struct Result {
        String answer;      // empty: send nothing
        bool command = false;   // the text was a board command (don't show it as chat)
    };

    bool enabled = false;
    Language language = SERBIAN;
    uint8_t maxAgeDays = DEFAULT_MAX_AGE_DAYS;   // 0: posts never expire
    String owner;                                // this node's address: may delete any post

    // Counters for the app
    uint32_t answered = 0;
    uint32_t refused = 0;     // over a limit: no answer sent

    const std::vector<Post>& posts() const { return posts_; }
    bool changed() const { return changed_; }   // posts or settings differ from the last save
    void markSaved() { changed_ = false; }

    // Handles one direct message to this node
    Result handle(const String& fromIn, const String& textIn, uint32_t now) {
        Result r;
        if (!enabled) return r;
        expire(now);
        String from = lowerAscii(trimmed(fromIn));
        String text = trimmed(textIn);
        String word, rest;
        splitWord(text, word, rest);
        String w = lower(word);
        Sender& s = sender(from, now);

        Command c = commandOf(w);
        if (c == NONE) {
            // Not for the board: the owner reads it. The help at most hourly.
            if (s.lastHelpMs && now - s.lastHelpMs < HOUR_MS) return r;
            if (!allowAnswer(s, now)) return r;
            s.lastHelpMs = now;
            answered++;
            r.answer = say("Ово је огласна табла. ", "This is a bulletin board. ") + helpText();
            return r;
        }
        r.command = true;
        if (!allowAnswer(s, now)) {
            refused++;
            return r;
        }
        switch (c) {
            case HELP: r.answer = helpText(); break;
            case LIST: r.answer = listAnswer(rest, now); break;
            case NEW: r.answer = newAnswer(s, now); break;
            case READ: r.answer = readAnswer(rest, s, now); break;
            case POST: r.answer = postAnswer(from, rest, s, now); break;
            case DEL: r.answer = deleteAnswer(from, rest); break;
            case TOPICS: r.answer = topicsAnswer(); break;
            default: break;
        }
        answered++;
        return r;
    }

    // The owner, from the app: true when the post was there
    bool remove(uint16_t id) {
        for (size_t i = 0; i < posts_.size(); i++) {
            if (posts_[i].id == id) {
                posts_.erase(posts_.begin() + i);
                changed_ = true;
                return true;
            }
        }
        return false;
    }

    void clear() {
        if (posts_.empty()) return;
        posts_.clear();
        changed_ = true;
    }

    void setEnabled(bool on) { if (on != enabled) { enabled = on; changed_ = true; } }
    void setLanguage(Language l) { if (l != language) { language = l; changed_ = true; } }
    void setMaxAgeDays(uint8_t d) { if (d != maxAgeDays) { maxAgeDays = d; changed_ = true; } }

    uint32_t ageMinutes(const Post& p, uint32_t now) const { return (now - p.postedAtMs) / 60000UL; }

    // 0.13.0: the posts grow older by the minutes the node was off, learnt
    // once it knows the real time. Ages are kept in milliseconds of uptime,
    // so a post is made at most MAX_ADVANCED_AGE_MIN old; posts past the
    // board's age limit go.
    static const uint32_t MAX_ADVANCED_AGE_MIN = 40UL * 24UL * 60UL;
    void advance(uint32_t minutes, uint32_t now) {
        if (!minutes || posts_.empty()) return;
        for (Post& p : posts_) {
            uint32_t age = ageMinutes(p, now);
            uint32_t target = age + minutes;
            if (target > MAX_ADVANCED_AGE_MIN || target < age) target = MAX_ADVANCED_AGE_MIN;
            if (target <= age) continue;
            p.postedAtMs -= (target - age) * 60000UL;
        }
        changed_ = true;
        expire(now);
    }

    // Removes posts older than maxAgeDays
    void expire(uint32_t now) {
        if (!maxAgeDays) return;
        uint32_t limit = (uint32_t)maxAgeDays * 24UL * 60UL;   // minutes
        for (size_t i = 0; i < posts_.size();) {
            if (ageMinutes(posts_[i], now) >= limit) {
                posts_.erase(posts_.begin() + i);
                changed_ = true;
            } else {
                i++;
            }
        }
    }

    // ---- storage --------------------------------------------------------
    // [0] version 1, [1] enabled, [2] language, [3] max age days, [4..5] next id,
    // [6] posts: per post id u16, age minutes u32, author, topic, text
    // (u8 length + bytes each), then senders: count u8, per sender address
    // and last read id u16. Ages are kept so expiry survives a restart.
    std::vector<uint8_t> serialize(uint32_t now) const {
        std::vector<uint8_t> out;
        out.push_back(1);
        out.push_back(enabled ? 1 : 0);
        out.push_back((uint8_t)language);
        out.push_back(maxAgeDays);
        put16(out, nextId_);
        out.push_back((uint8_t)posts_.size());
        for (const Post& p : posts_) {
            put16(out, p.id);
            put32(out, ageMinutes(p, now));
            putString(out, p.author);
            putString(out, p.topic);
            putString(out, p.text);
        }
        uint8_t count = 0;
        for (const Sender& s : senders_) if (s.lastRead) count++;
        out.push_back(count);
        for (const Sender& s : senders_) {
            if (!s.lastRead) continue;
            putString(out, s.address);
            put16(out, s.lastRead);
        }
        return out;
    }

    // Reads what serialize() wrote; false (and an empty, switched-off board)
    // when it doesn't parse
    bool deserialize(const std::vector<uint8_t>& in, uint32_t now) {
        RealMeshBbs fresh;
        fresh.owner = owner;
        size_t n = 0;
        auto fail = [&]() {
            RealMeshBbs empty;
            empty.owner = owner;
            *this = empty;
            return false;
        };
        if (in.size() < 7 || in[0] != 1) return fail();
        fresh.enabled = in[1] != 0;
        fresh.language = in[2] == ENGLISH ? ENGLISH : SERBIAN;
        fresh.maxAgeDays = in[3];
        n = 4;
        uint16_t next;
        if (!get16(in, n, next)) return fail();
        fresh.nextId_ = next ? next : 1;
        uint8_t count = in[n++];
        if (count > MAX_POSTS) return fail();
        for (uint8_t i = 0; i < count; i++) {
            Post p;
            uint32_t age;
            if (!get16(in, n, p.id) || !get32(in, n, age) || !getString(in, n, p.author) ||
                !getString(in, n, p.topic) || !getString(in, n, p.text)) {
                return fail();
            }
            p.postedAtMs = now - age * 60000UL;   // wraps like millis() does
            fresh.posts_.push_back(p);
        }
        if (n >= in.size()) return fail();
        uint8_t senders = in[n++];
        for (uint8_t i = 0; i < senders; i++) {
            Sender s;
            if (!getString(in, n, s.address) || !get16(in, n, s.lastRead)) return fail();
            if (fresh.senders_.size() < MAX_SENDERS) fresh.senders_.push_back(s);
        }
        *this = fresh;
        changed_ = false;
        expire(now);
        return true;
    }

    // ---- text helpers (also used by the tests) --------------------------
    // Lower case for ASCII and Serbian Cyrillic (UTF-8)
    static String lower(const String& in) {
        std::string s(in.c_str(), in.length());
        for (size_t i = 0; i < s.size(); i++) {
            unsigned char c = (unsigned char)s[i];
            if (c >= 'A' && c <= 'Z') {
                s[i] = (char)(c + 32);
            } else if (c == 0xD0 && i + 1 < s.size()) {
                unsigned char d = (unsigned char)s[i + 1];
                if (d >= 0x90 && d <= 0x9F) {          // А-П -> а-п
                    s[i + 1] = (char)(d + 0x20);
                    i++;
                } else if (d >= 0xA0 && d <= 0xAF) {   // Р-Я -> р-я
                    s[i] = (char)0xD1;
                    s[i + 1] = (char)(d - 0x20);
                    i++;
                } else if (d >= 0x80 && d <= 0x8F) {   // Ђ, Ј, Љ, Њ, Ћ, Џ ... -> ђ ...
                    s[i] = (char)0xD1;
                    s[i + 1] = (char)(d + 0x10);
                    i++;
                }
            }
        }
        return String(s.c_str());
    }

    // At most maxBytes, never cutting a UTF-8 character in half
    static String cut(const String& in, size_t maxBytes) {
        if (in.length() <= maxBytes) return in;
        size_t end = maxBytes;
        while (end > 0 && (((unsigned char)in[end]) & 0xC0) == 0x80) end--;
        return in.substring(0, end);
    }

private:
    friend class RealMeshArchive;   // shares the text helpers and limits

    enum Command { NONE, HELP, LIST, NEW, READ, POST, DEL, TOPICS };

    struct Sender {
        String address;
        uint16_t lastRead = 0;      // highest post id shown by "new" or "read"
        uint32_t windowStartMs = 0;
        uint8_t answersInWindow = 0;
        uint32_t postWindowStartMs = 0;
        uint8_t postsInWindow = 0;
        uint32_t lastHelpMs = 0;
        uint32_t lastSeenMs = 0;
    };

    std::vector<Post> posts_;
    std::vector<Sender> senders_;
    uint16_t nextId_ = 1;
    bool changed_ = false;

    static Command commandOf(const String& w) {
        if (w == "help" || w == "?" || w == "помоћ" || w == "pomoc" || w == "pomoć") return HELP;
        if (w == "list" || w == "листа" || w == "lista") return LIST;
        if (w == "new" || w == "ново" || w == "novo") return NEW;
        if (w == "read" || w == "читај" || w == "citaj" || w == "čitaj") return READ;
        if (w == "post" || w == "објави" || w == "objavi") return POST;
        if (w == "del" || w == "delete" || w == "обриши" || w == "obrisi" || w == "obriši") return DEL;
        if (w == "topics" || w == "теме" || w == "teme") return TOPICS;
        return NONE;
    }

    String say(const char* sr, const char* en) const { return String(language == ENGLISH ? en : sr); }

    String helpText() const {
        return say("Команде: листа [страна] [#тема], ново, читај Н, објави [#тема] текст, обриши Н, теме.",
                   "Commands: list [page] [#topic], new, read N, post [#topic] text, del N, topics.");
    }

    Sender& sender(const String& address, uint32_t now) {
        for (Sender& s : senders_) {
            if (s.address == address) {
                s.lastSeenMs = now;
                return s;
            }
        }
        if (senders_.size() >= MAX_SENDERS) {
            // Forget whoever was here longest ago
            size_t oldest = 0;
            for (size_t i = 1; i < senders_.size(); i++) {
                if (now - senders_[i].lastSeenMs > now - senders_[oldest].lastSeenMs) oldest = i;
            }
            senders_.erase(senders_.begin() + oldest);
        }
        Sender s;
        s.address = address;
        s.lastSeenMs = now;
        senders_.push_back(s);
        return senders_.back();
    }

    bool allowAnswer(Sender& s, uint32_t now) {
        if (!s.windowStartMs || now - s.windowStartMs >= ANSWER_WINDOW_MS) {
            s.windowStartMs = now;
            s.answersInWindow = 0;
        }
        if (s.answersInWindow >= ANSWERS_PER_WINDOW) return false;
        s.answersInWindow++;
        return true;
    }

    String ageText(uint32_t minutes) const {
        if (minutes < 60) return String((unsigned long)minutes) + say(" мин", " min");
        if (minutes < 48 * 60) return String((unsigned long)(minutes / 60)) + say(" ч", " h");
        return String((unsigned long)(minutes / 1440)) + say(" д", " d");
    }

    // One post in a list, at most budget bytes: the preview gets what is left
    String line(const Post& p, uint32_t now, size_t budget) const {
        String s = "#" + String((unsigned)p.id) + " ";
        if (p.topic.length()) s += "[" + p.topic + "] ";
        s += p.author + " " + ageText(ageMinutes(p, now)) + ": ";
        if (s.length() >= budget) return cut(s, budget);
        size_t room = budget - s.length();
        if (p.text.length() <= room) return s + p.text;
        const size_t ellipsis = 3;   // "…" in UTF-8
        if (room <= ellipsis) return s;
        return s + cut(p.text, room - ellipsis) + "…";
    }

    // What each of up to PAGE lines may take, after the header and a "more" line
    static size_t lineBudget(const String& header) {
        const size_t moreLine = 32;
        size_t used = header.length() + moreLine + PAGE;   // PAGE newlines
        return used >= MAX_ANSWER ? 0 : (MAX_ANSWER - used) / PAGE;
    }

    // Lines added while they fit in one answer
    static bool append(String& answer, const String& l) {
        size_t extra = l.length() + (answer.length() ? 1 : 0);
        if (answer.length() + extra > MAX_ANSWER) return false;
        if (answer.length()) answer += "\n";
        answer += l;
        return true;
    }

    String listAnswer(const String& args, uint32_t now) {
        String topic;
        long page = 1;
        String a = args;
        while (a.length()) {
            String word, rest;
            splitWord(a, word, rest);
            if (word.startsWith("#")) topic = cut(lower(word.substring(1)), MAX_TOPIC);
            else if (word.toInt() > 0) page = word.toInt();
            a = rest;
        }
        std::vector<const Post*> shown;
        for (size_t i = posts_.size(); i-- > 0;) {
            if (topic.length() && posts_[i].topic != topic) continue;
            shown.push_back(&posts_[i]);
        }
        if (shown.empty()) {
            return topic.length() ? say("Нема објава у теми #", "No posts in #") + topic + "."
                                  : say("Табла је празна. Објави: објави [#тема] текст",
                                        "The board is empty. Post with: post [#topic] text");
        }
        size_t pages = (shown.size() + PAGE - 1) / PAGE;
        if ((size_t)page > pages) page = (long)pages;
        String answer = say("Објаве ", "Posts ") + String((long)page) + "/" + String((unsigned long)pages) + ":";
        size_t start = (size_t)(page - 1) * PAGE;
        size_t budget = lineBudget(answer);
        for (size_t i = start; i < shown.size() && i < start + PAGE; i++) {
            append(answer, line(*shown[i], now, budget));
        }
        if ((size_t)page < pages) {
            append(answer, say("Још: листа ", "More: list ") + String((long)page + 1) +
                               (topic.length() ? " #" + topic : String()));
        }
        return answer;
    }

    String newAnswer(Sender& s, uint32_t now) {
        std::vector<const Post*> unseen;
        for (const Post& p : posts_) {
            if (p.id > s.lastRead) unseen.push_back(&p);   // oldest first
        }
        if (unseen.empty()) return say("Нема нових објава.", "No new posts.");
        String answer = say("Нових: ", "New: ") + String((unsigned long)unseen.size());
        size_t shownCount = 0;
        size_t budget = lineBudget(answer);
        for (const Post* p : unseen) {
            if (shownCount == PAGE || !append(answer, line(*p, now, budget))) break;
            s.lastRead = p->id;
            shownCount++;
        }
        changed_ = true;
        if (shownCount < unseen.size()) append(answer, say("Још: ново", "More: new"));
        return answer;
    }

    const Post* find(uint16_t id) const {
        for (const Post& p : posts_) if (p.id == id) return &p;
        return nullptr;
    }

    static uint16_t idOf(const String& args) {
        String a = args;
        if (a.startsWith("#")) a = a.substring(1);
        long v = a.toInt();
        return v > 0 && v <= 0xFFFF ? (uint16_t)v : 0;
    }

    String readAnswer(const String& args, Sender& s, uint32_t now) {
        const Post* p = find(idOf(args));
        if (!p) return say("Нема те објаве. Пошаљи: листа", "No such post. Send: list");
        if (p->id > s.lastRead) {
            s.lastRead = p->id;
            changed_ = true;
        }
        String head = "#" + String((unsigned)p->id) + " " + p->author;
        if (p->topic.length()) head += " [" + p->topic + "]";
        head += say(", пре ", ", ") + ageText(ageMinutes(*p, now)) + say("", " ago") + ":\n";
        return cut(head + p->text, MAX_ANSWER);
    }

    String postAnswer(const String& from, const String& args, Sender& s, uint32_t now) {
        String topic;
        String text = args;
        if (text.startsWith("#")) {
            String word, rest;
            splitWord(text, word, rest);
            topic = cut(lower(word.substring(1)), MAX_TOPIC);
            text = rest;
        }
        if (!text.length()) return say("Упиши текст: објави [#тема] текст", "Add the text: post [#topic] text");
        if (!s.postWindowStartMs || now - s.postWindowStartMs >= HOUR_MS) {
            s.postWindowStartMs = now;
            s.postsInWindow = 0;
        }
        if (s.postsInWindow >= POSTS_PER_HOUR) {
            return say("Највише 3 објаве на сат. Покушај касније.", "At most 3 posts an hour. Try later.");
        }
        s.postsInWindow++;
        if (posts_.size() >= MAX_POSTS) posts_.erase(posts_.begin());   // oldest goes
        Post p;
        p.id = nextId_;
        nextId_ = nextId_ == 0xFFFF ? 1 : nextId_ + 1;
        p.author = from;
        p.topic = topic;
        p.text = cut(text, MAX_TEXT);
        p.postedAtMs = now;
        posts_.push_back(p);
        changed_ = true;
        // The author has seen their own post
        if (p.id > s.lastRead) s.lastRead = p.id;
        String answer = say("Објављено као #", "Posted as #") + String((unsigned)p.id) + ".";
        if (p.text.length() < text.length()) {
            answer += say(" Скраћено на 200 бајтова.", " Cut to 200 bytes.");
        }
        return answer;
    }

    String deleteAnswer(const String& from, const String& args) {
        uint16_t id = idOf(args);
        const Post* p = find(id);
        if (!p) return say("Нема те објаве.", "No such post.");
        if (p->author != from && from != lowerAscii(owner)) {
            return say("Можеш да обришеш само своју објаву.", "You can only delete your own post.");
        }
        remove(id);
        return say("Обрисано #", "Deleted #") + String((unsigned)id) + ".";
    }

    String topicsAnswer() const {
        std::vector<std::pair<String, unsigned>> topics;
        unsigned untagged = 0;
        for (const Post& p : posts_) {
            if (!p.topic.length()) {
                untagged++;
                continue;
            }
            bool found = false;
            for (auto& t : topics) {
                if (t.first == p.topic) {
                    t.second++;
                    found = true;
                    break;
                }
            }
            if (!found) topics.push_back({p.topic, 1});
        }
        if (topics.empty()) return say("Још нема тема.", "No topics yet.");
        String answer = say("Теме:", "Topics:");
        for (const auto& t : topics) {
            if (!append(answer, "#" + t.first + " (" + String(t.second) + ")")) break;
        }
        if (untagged) append(answer, say("без теме (", "no topic (") + String(untagged) + ")");
        return answer;
    }

    static String trimmed(const String& in) {
        String s = in;
        s.trim();
        return s;
    }

    static String lowerAscii(const String& in) {
        String s = in;
        s.toLowerCase();
        return s;
    }

    // First word, and the rest with leading spaces removed
    static void splitWord(const String& text, String& word, String& rest) {
        int space = -1;
        for (size_t i = 0; i < text.length(); i++) {
            char c = text[i];
            if (c == ' ' || c == '\n' || c == '\t') {
                space = (int)i;
                break;
            }
        }
        if (space < 0) {
            word = text;
            rest = String();
            return;
        }
        word = text.substring(0, space);
        rest = text.substring(space + 1);
        rest.trim();
    }

    static void put16(std::vector<uint8_t>& out, uint16_t v) {
        out.push_back((uint8_t)v);
        out.push_back((uint8_t)(v >> 8));
    }
    static void put32(std::vector<uint8_t>& out, uint32_t v) {
        for (int i = 0; i < 4; i++) out.push_back((uint8_t)(v >> (8 * i)));
    }
    static void putString(std::vector<uint8_t>& out, const String& s) {
        size_t len = s.length() > 255 ? 255 : s.length();
        out.push_back((uint8_t)len);
        for (size_t i = 0; i < len; i++) out.push_back((uint8_t)s[i]);
    }
    static bool get16(const std::vector<uint8_t>& in, size_t& n, uint16_t& v) {
        if (n + 2 > in.size()) return false;
        v = (uint16_t)(in[n] | (in[n + 1] << 8));
        n += 2;
        return true;
    }
    static bool get32(const std::vector<uint8_t>& in, size_t& n, uint32_t& v) {
        if (n + 4 > in.size()) return false;
        v = (uint32_t)in[n] | ((uint32_t)in[n + 1] << 8) | ((uint32_t)in[n + 2] << 16) | ((uint32_t)in[n + 3] << 24);
        n += 4;
        return true;
    }
    static bool getString(const std::vector<uint8_t>& in, size_t& n, String& s) {
        if (n >= in.size()) return false;
        size_t len = in[n++];
        if (n + len > in.size()) return false;
        s = String((const char*)in.data() + n, len);
        n += len;
        return true;
    }
};
