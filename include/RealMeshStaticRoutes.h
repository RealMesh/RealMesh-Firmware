#ifndef REALMESH_STATIC_ROUTES_H
#define REALMESH_STATIC_ROUTES_H

#include "RealMeshTypes.h"
#include <vector>

// Planned routes for fixed infrastructure (DESIGN.md: "све што не знам иде
// преко Дивцибара"). Each route says which neighbour to hand a direct
// message to when no route to its destination has been learned:
//
//   *            -> divcibare@valjevo    everything else
//   @novisad     -> fruska@novisad       any node in subdomain novisad
//   ana@zemun    -> kula@zemun           one node
//
// The most specific route wins. A learned route always comes first, and a
// static route is used only on the first try: if no ACK comes, the retry
// floods as usual, so a dead static route never strands a message.
class RealMeshStaticRoutes {
public:
    static const size_t MAX_ROUTES = 8;

    struct Route {
        String pattern;   // "*", "@subdomain" or "node@subdomain"
        String via;       // neighbour's full address
    };

    // Add or replace the route for a pattern. False if the pattern or the
    // neighbour's address is not valid, or the list is full.
    bool set(const String& patternIn, const String& viaIn) {
        String pattern = clean(patternIn), via = clean(viaIn);
        if (!validPattern(pattern) || !validAddress(via)) return false;
        for (auto& r : routes_) {
            if (r.pattern == pattern) { r.via = via; return true; }
        }
        if (routes_.size() >= MAX_ROUTES) return false;
        routes_.push_back({pattern, via});
        return true;
    }

    bool remove(const String& patternIn) {
        String pattern = clean(patternIn);
        for (size_t i = 0; i < routes_.size(); i++) {
            if (routes_[i].pattern == pattern) { routes_.erase(routes_.begin() + i); return true; }
        }
        return false;
    }

    void clear() { routes_.clear(); }

    // The neighbour to use for this destination, empty if no route fits
    String lookup(const NodeAddress& destination) const {
        String full = clean(destination.getFullAddress());
        String sub = clean("@" + destination.subdomain);
        const Route* best = nullptr;
        int bestRank = 0;
        for (const auto& r : routes_) {
            int rank = 0;
            if (r.pattern == full) rank = 3;
            else if (r.pattern == sub) rank = 2;
            else if (r.pattern == "*") rank = 1;
            if (rank > bestRank) { best = &r; bestRank = rank; }
        }
        return best ? best->via : String();
    }

    const std::vector<Route>& routes() const { return routes_; }
    size_t size() const { return routes_.size(); }

    // Stored as "pattern>via;pattern>via"
    String serialize() const {
        String out;
        for (size_t i = 0; i < routes_.size(); i++) {
            if (i) out += ";";
            out += routes_[i].pattern + ">" + routes_[i].via;
        }
        return out;
    }

    // Replaces the list; entries that don't parse are skipped
    void deserialize(const String& text) {
        routes_.clear();
        int start = 0;
        while (start < (int)text.length()) {
            int end = text.indexOf(';', start);
            if (end < 0) end = text.length();
            String item = text.substring(start, end);
            int arrow = item.indexOf('>');
            if (arrow > 0) set(item.substring(0, arrow), item.substring(arrow + 1));
            start = end + 1;
        }
    }

    static bool validAddress(const String& a) {
        int at = a.indexOf('@');
        return at > 0 && at < (int)a.length() - 1 && a.indexOf('@', at + 1) < 0 && plain(a);
    }
    static bool validPattern(const String& p) {
        if (p == "*") return true;
        if (p.length() > 1 && p[0] == '@') return p.indexOf('@', 1) < 0 && plain(p);
        return validAddress(p);
    }

private:
    std::vector<Route> routes_;

    static String clean(const String& s) {
        String t = s;
        t.trim();
        t.toLowerCase();
        return t;
    }
    // No separators, spaces or wildcards inside names
    static bool plain(const String& s) {
        if (s.length() > 40) return false;
        for (size_t i = 0; i < s.length(); i++) {
            char c = s[i];
            if (c == ';' || c == '>' || c == ' ' || c == '*' || c == ',' || c == '"') return false;
        }
        return true;
    }
};

#endif // REALMESH_STATIC_ROUTES_H
