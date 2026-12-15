#pragma once

// Real time on a node (0.13.0).
//
// The Heltec Wireless Paper has no clock that keeps running without power,
// so a node starts every boot without knowing the time. It learns it from:
//   - the phone: the app sends the time when it connects (stratum 1)
//   - the CLI: "time set" (stratum 1)
//   - the mesh: nodes that know the time put it in their announces, five
//     bytes on a packet that goes out anyway (RealMeshTelemetry.h). A node
//     that takes it is one step further from the source (stratum + 1).
//
// A time grows less trusted as it ages: its stratum goes up by one for each
// day since it was set, so a node that talked to a phone this morning wins
// over one that did last week. Mesh times are taken only from a better
// stratum, and when we already know the time they may move it by at most
// MAX_STEP_S unless our own time is stale. Times before 2026 or after 2100
// are refused outright.
//
// A node with no time sets "wants time" in its announce; a backbone node
// that knows the time answers with its own announce (RealMeshRouter).
//
// Uses: archive and bulletin board ages no longer lose the time a node was
// switched off (catchUpMinutes), the CLI, the app and the e-ink show the time.

#include <stdint.h>
#include <Arduino.h>

class RealMeshClock {
public:
    enum Source : uint8_t { NONE = 0, PHONE = 1, MESH = 2, MANUAL = 3 };
    enum Heard : uint8_t { TAKEN = 0, NOT_BETTER = 1, TOO_FAR = 2, BAD_TIME = 3 };

    static const uint32_t MIN_UNIX = 1767225600UL;   // 2026-01-01 00:00 UTC
    static const uint32_t MAX_UNIX = 4102444800UL;   // 2100-01-01 00:00 UTC
    static const uint8_t MAX_STRATUM = 15;
    static const uint32_t MAX_STEP_S = 3600;          // a mesh time may move ours by an hour at most
    static const uint32_t STALE_S = 7UL * 86400UL;    // ...unless ours was set this long ago
    static const uint32_t STRATUM_DAY_S = 86400UL;    // trust drops a step per day
    static const int16_t MAX_TZ_MINUTES = 14 * 60;
    static const uint32_t MAX_CATCH_UP_MIN = 400UL * 24UL * 60UL;

    // Local time offset for display, minutes east of UTC (Belgrade: 60 or 120)
    int16_t tzMinutes = 0;

    // Counters for the app and the CLI
    uint32_t fromPhone = 0, fromMesh = 0, refused = 0;

    bool valid() const { return source_ != NONE; }
    Source source() const { return source_; }

    // Seconds since 1970 (UTC), or 0 when the time is not known
    uint32_t now(uint32_t nowMs) const {
        if (!valid()) return 0;
        return baseUnix_ + (nowMs - baseMs_) / 1000UL;
    }

    // Seconds since the time was last set (0 when not known)
    uint32_t ageSeconds(uint32_t nowMs) const {
        if (!valid()) return 0;
        uint32_t n = now(nowMs);
        return n > syncedUnix_ ? n - syncedUnix_ : 0;
    }

    // How far from a real source the time is, counting its age; MAX_STRATUM+1 when unknown
    uint8_t stratum(uint32_t nowMs) const {
        if (!valid()) return MAX_STRATUM + 1;
        uint32_t s = stratum_ + ageSeconds(nowMs) / STRATUM_DAY_S;
        return s > MAX_STRATUM ? MAX_STRATUM : (uint8_t)s;
    }

    // Keeps now() right across the 49-day millis() wrap; call now and then
    void tick(uint32_t nowMs) {
        if (!valid()) return;
        uint32_t elapsed = nowMs - baseMs_;
        if (elapsed < 86400000UL) return;
        uint32_t seconds = elapsed / 1000UL;
        baseUnix_ += seconds;
        baseMs_ += seconds * 1000UL;
    }

    static bool plausible(uint32_t utc) { return utc >= MIN_UNIX && utc < MAX_UNIX; }

    // From the phone or the CLI: always taken when plausible
    bool set(uint32_t utc, uint32_t nowMs, Source source = PHONE) {
        if (!plausible(utc) || source == NONE || source == MESH) {
            refused++;
            return false;
        }
        take(utc, 1, nowMs, source);
        if (source == PHONE) fromPhone++;
        return true;
    }

    bool setTimeZone(int minutes) {
        if (minutes < -MAX_TZ_MINUTES || minutes > MAX_TZ_MINUTES) return false;
        tzMinutes = (int16_t)minutes;
        return true;
    }

    // A time heard in another node's announce. delaySeconds: a rough
    // allowance for airtime and relays on the way.
    Heard heard(uint32_t utc, uint8_t theirStratum, uint32_t nowMs, uint32_t delaySeconds = 1) {
        if (!plausible(utc) || theirStratum == 0 || theirStratum >= MAX_STRATUM) {
            refused++;
            return BAD_TIME;
        }
        utc += delaySeconds;
        uint8_t mine = theirStratum + 1;
        if (valid()) {
            if (mine >= stratum(nowMs)) return NOT_BETTER;
            uint32_t ours = now(nowMs);
            uint32_t diff = ours > utc ? ours - utc : utc - ours;
            if (diff > MAX_STEP_S && ageSeconds(nowMs) < STALE_S) {
                refused++;
                return TOO_FAR;
            }
        }
        take(utc, mine, nowMs, MESH);
        fromMesh++;
        return TAKEN;
    }

    // What to put in our announce: false when we don't know the time
    bool forAnnounce(uint32_t nowMs, uint32_t& utc, uint8_t& s) const {
        if (!valid()) return false;
        s = stratum(nowMs);
        if (s >= MAX_STRATUM) return false;   // too old to pass on
        utc = now(nowMs);
        return true;
    }

    // Minutes a store kept by uptime (archive, bulletin board) missed while
    // the node was off: the time between the save and now, less the minutes
    // it has run since starting. 0 when either time is unknown or it makes
    // no sense.
    static uint32_t catchUpMinutes(uint32_t savedUnix, uint32_t nowUnix, uint32_t runningMinutes) {
        if (!plausible(savedUnix) || !plausible(nowUnix) || nowUnix <= savedUnix) return 0;
        uint32_t passed = (nowUnix - savedUnix) / 60UL;
        if (passed <= runningMinutes) return 0;
        uint32_t missed = passed - runningMinutes;
        return missed > MAX_CATCH_UP_MIN ? 0 : missed;   // a wrong clock, not a long sleep
    }

    struct Civil { int year, month, day, hour, minute, second, weekday; };   // weekday 0 = Monday

    // Calendar date and time of a unix time (proleptic Gregorian)
    static Civil civil(int64_t utc) {
        int64_t days = utc >= 0 ? utc / 86400 : -((-utc + 86399) / 86400);
        int64_t secs = utc - days * 86400;
        Civil c;
        c.hour = (int)(secs / 3600);
        c.minute = (int)(secs % 3600 / 60);
        c.second = (int)(secs % 60);
        c.weekday = (int)((days % 7 + 7 + 3) % 7);   // 1970-01-01 was a Thursday
        // Howard Hinnant's civil_from_days
        int64_t z = days + 719468;
        int64_t era = (z >= 0 ? z : z - 146096) / 146097;
        uint32_t doe = (uint32_t)(z - era * 146097);
        uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        int64_t y = (int64_t)yoe + era * 400;
        uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        uint32_t mp = (5 * doy + 2) / 153;
        c.day = (int)(doy - (153 * mp + 2) / 5 + 1);
        c.month = (int)(mp < 10 ? mp + 3 : mp - 9);
        c.year = (int)(y + (c.month <= 2 ? 1 : 0));
        return c;
    }

    // Local time as "HH:MM", or "--:--" when not known
    String hhmm(uint32_t nowMs) const {
        if (!valid()) return "--:--";
        Civil c = civil((int64_t)now(nowMs) + (int64_t)tzMinutes * 60);
        char buf[8];
        snprintf(buf, sizeof(buf), "%02d:%02d", c.hour, c.minute);
        return String(buf);
    }

    // Local date and time as "2026-12-15 14:05"
    String text(uint32_t nowMs) const {
        if (!valid()) return "--";
        Civil c = civil((int64_t)now(nowMs) + (int64_t)tzMinutes * 60);
        char buf[24];
        snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d", c.year, c.month, c.day, c.hour, c.minute);
        return String(buf);
    }

    static const char* sourceName(Source s) {
        switch (s) {
            case PHONE: return "phone";
            case MESH: return "mesh";
            case MANUAL: return "cli";
            default: return "none";
        }
    }

private:
    Source source_ = NONE;
    uint8_t stratum_ = MAX_STRATUM + 1;
    uint32_t baseUnix_ = 0, baseMs_ = 0, syncedUnix_ = 0;

    void take(uint32_t utc, uint8_t s, uint32_t nowMs, Source source) {
        baseUnix_ = utc;
        baseMs_ = nowMs;
        syncedUnix_ = utc;
        stratum_ = s;
        source_ = source;
    }
};
