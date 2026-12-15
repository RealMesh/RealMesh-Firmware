#pragma once
// Backbone filtering (DESIGN.md "Магистрално филтрирање"): a backbone node
// decides what it carries for the wider network.
//
//  - Blocked senders ("node@subdomain" or a whole "@subdomain"): their
//    traffic doesn't go through this node beyond their own subdomain. A
//    blocked node of our own subdomain can still reach its neighbours in
//    the subdomain with direct messages; nothing it sends to everyone or to
//    other subdomains goes through us.
//  - Message types: public messages, private channels, traces (and range
//    tests, which are traces) and node announces can be left out when they
//    come from, or go to, another subdomain. Our own subdomain's traffic is
//    never filtered by type.
//
// An SOS always goes through. A client node never filters. Client nodes
// near a backbone node still relay public messages after a delay, so a
// filter mostly keeps the backbone's long links quiet; it is not a firewall.
#include <Arduino.h>
#include <vector>
#include "RealMeshTypes.h"

struct RealMeshBackboneFilter {
    static const size_t MAX_SENDERS = 16;

    enum Verdict : uint8_t { PASS = 0, BLOCKED_SENDER = 1, FILTERED_TYPE = 2 };

    bool dropPublic = false;     // svet from or to other subdomains
    bool dropChannels = false;   // private channels from other subdomains
    bool dropTraces = false;     // traceroutes and range tests across subdomains
    bool dropAnnounces = false;  // other subdomains' node announces

    // Adds "node@subdomain" or "@subdomain"; false if invalid, already there or full
    bool block(const String& patternIn) {
        String p = clean(patternIn);
        if (!validPattern(p)) return false;
        for (const auto& s : senders_) if (s == p) return false;
        if (senders_.size() >= MAX_SENDERS) return false;
        senders_.push_back(p);
        return true;
    }

    bool unblock(const String& patternIn) {
        String p = clean(patternIn);
        for (size_t i = 0; i < senders_.size(); i++) {
            if (senders_[i] == p) { senders_.erase(senders_.begin() + i); return true; }
        }
        return false;
    }

    const std::vector<String>& senders() const { return senders_; }

    bool blocksSender(const NodeAddress& source) const {
        if (senders_.empty()) return false;
        String full = clean(source.getFullAddress());
        String sub = clean("@" + source.subdomain);
        for (const auto& s : senders_) if (s == full || s == sub) return true;
        return false;
    }

    bool isDefault() const {
        return !dropPublic && !dropChannels && !dropTraces && !dropAnnounces && senders_.empty();
    }

    // What a backbone node in [ownSubdomain] does with a packet it would relay
    Verdict judge(const MessagePacket& packet, const String& ownSubdomain) const {
        if (packet.header.priority == PRIORITY_EMERGENCY) return PASS;
        if (isDefault()) return PASS;
        bool broadcast = packet.destination.nodeId.length() == 0 || packet.header.messageType == MSG_HEARTBEAT;
        bool foreignSource = !packet.source.subdomain.equalsIgnoreCase(ownSubdomain);
        // A whole-subdomain broadcast names its subdomain; svet names none
        bool foreignDestination = packet.destination.subdomain.length() > 0 &&
                                  !packet.destination.subdomain.equalsIgnoreCase(ownSubdomain);
        bool crossing = foreignSource || foreignDestination;
        if (blocksSender(packet.source) && (crossing || broadcast)) return BLOCKED_SENDER;
        if (!crossing) return PASS;
        switch (packet.header.messageType) {
            case MSG_DATA:
                if (!broadcast) return PASS;
                if (packet.header.routingFlags & ROUTE_CHANNEL) return dropChannels ? FILTERED_TYPE : PASS;
                return dropPublic ? FILTERED_TYPE : PASS;
            case MSG_TRACE:
            case MSG_TRACE_REPLY:
                return dropTraces ? FILTERED_TYPE : PASS;
            case MSG_HEARTBEAT:
                return dropAnnounces ? FILTERED_TYPE : PASS;
            default:
                return PASS;
        }
    }

    // One change in words, as typed in the CLI or sent by remote admin:
    // "block <who>", "unblock <who>", "public|channels|traces|announces on|off",
    // "clear". False if it doesn't parse or changes nothing it could.
    bool command(const String& argsIn) {
        String args = clean(argsIn);
        int space = args.indexOf(' ');
        if (space <= 0) {
            if (args == "clear") { *this = RealMeshBackboneFilter(); return true; }
            return false;
        }
        String verb = args.substring(0, space);
        String value = args.substring(space + 1);
        value.trim();
        if (verb == "block") return block(value);
        if (verb == "unblock") return unblock(value);
        bool on;
        if (value == "on") on = true;
        else if (value == "off") on = false;
        else return false;
        if (verb == "public") dropPublic = on;
        else if (verb == "channels") dropChannels = on;
        else if (verb == "traces") dropTraces = on;
        else if (verb == "announces") dropAnnounces = on;
        else return false;
        return true;
    }

    // "pcta|node@sub,@sub" with 1/0 for public, channels, traces, announces
    String serialize() const {
        String out;
        out += dropPublic ? "1" : "0";
        out += dropChannels ? "1" : "0";
        out += dropTraces ? "1" : "0";
        out += dropAnnounces ? "1" : "0";
        out += "|";
        for (size_t i = 0; i < senders_.size(); i++) {
            if (i) out += ",";
            out += senders_[i];
        }
        return out;
    }

    // Anything that doesn't parse leaves no filter at all
    static RealMeshBackboneFilter deserialize(const String& text) {
        RealMeshBackboneFilter f;
        if (text.length() < 5 || text[4] != '|') return f;
        for (int i = 0; i < 4; i++) if (text[i] != '0' && text[i] != '1') return f;
        f.dropPublic = text[0] == '1';
        f.dropChannels = text[1] == '1';
        f.dropTraces = text[2] == '1';
        f.dropAnnounces = text[3] == '1';
        int start = 5;
        while (start < (int)text.length()) {
            int end = text.indexOf(',', start);
            if (end < 0) end = text.length();
            f.block(text.substring(start, end));
            start = end + 1;
        }
        return f;
    }

    static String clean(const String& s) {
        String t = s;
        t.trim();
        t.toLowerCase();
        return t;
    }

    // "node@subdomain" or "@subdomain": letters, digits, _ and - only
    static bool validPattern(const String& p) {
        int at = p.indexOf('@');
        if (at < 0 || p.indexOf('@', at + 1) >= 0 || at == (int)p.length() - 1 || p.length() > 40) return false;
        for (size_t i = 0; i < p.length(); i++) {
            char c = p[i];
            bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '@';
            if (!ok) return false;
        }
        return true;
    }

private:
    std::vector<String> senders_;
};
