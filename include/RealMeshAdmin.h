#pragma once
#include <Arduino.h>

// ============================================================================
// Remote administration of nodes (mostly backbone nodes on rooftops)
// ============================================================================
//
// An admin command is an encrypted direct message whose text starts with
// ESC: ESC 'A' <tag> ' ' <command>, and the answer comes back the same way
// as ESC 'R' <tag> ' ' <JSON>. Riding on encrypted direct messages gives
// commands the same delivery, retries and long-message handling as chat,
// and the pairwise key proves who sent them: only a node holding the
// private key of an address on the admin list can send a command that is
// accepted. Plain (unencrypted) admin texts are ignored, never answered.
//
// Commands: status | get | set <key> <value> | reboot | air | probe | heard |
//           routes | route ... | filter [block|unblock <who> | <type> on|off | clear] |
//           board [on|off|sr|en|days N|del N|clear]
//           archive [on|off|sub|all|sr|en|clear]
// Keys for set: tx <dBm>, role <client|backbone>, power <save|full>,
//               region <EU_868|US_915|ANZ_915|IN_865> (applies after reboot)

namespace RealMeshAdmin {
    const char PREFIX = 0x1B;  // ESC; typed text never starts with it
    const char REQUEST = 'A';
    const char REPLY = 'R';

    // True for any text that belongs to the admin protocol; such texts
    // never show up as chat
    bool isAdminText(const String& text);

    String buildRequest(uint16_t tag, const String& command);
    String buildReply(uint16_t tag, const String& json);

    // Splits an admin text; false when it is not one or is malformed
    bool parse(const String& text, char& kind, uint16_t& tag, String& body);
}

// A short list of node addresses, kept in NVS as one comma separated string
class RealMeshAddressList {
public:
    static const size_t CAPACITY = 16;
    explicit RealMeshAddressList(size_t limit) : limit_(limit < CAPACITY ? limit : CAPACITY) {}

    // name@subdomain, lowercase letters, digits, _ and -
    static bool isValidAddress(const String& address);

    bool add(const String& address);   // false if invalid or full
    bool remove(const String& address);
    bool contains(const String& address) const;
    size_t count() const { return count_; }
    size_t limit() const { return limit_; }
    const String& at(size_t i) const { return list_[i]; }

    // Comma separated, for NVS
    String save() const;
    void load(const String& text);

private:
    String list_[CAPACITY];
    size_t count_ = 0;
    size_t limit_;
};

// Addresses allowed to send commands to this node
class RealMeshAdminList : public RealMeshAddressList {
public:
    static const size_t MAX_ADMINS = 8;
    RealMeshAdminList() : RealMeshAddressList(MAX_ADMINS) {}
};

// Nodes whose messages this node doesn't show (it still relays them for
// others and still acknowledges direct ones, so they don't keep resending).
// An emergency message always gets through.
class RealMeshBlockList : public RealMeshAddressList {
public:
    static const size_t MAX_BLOCKED = 16;
    RealMeshBlockList() : RealMeshAddressList(MAX_BLOCKED) {}
    bool hides(const String& from, bool emergency) const { return !emergency && contains(from); }
};

// Commands this node sent and waits answers for: an answer is accepted only
// from the node that was asked, with the tag it was given
class RealMeshAdminRequests {
public:
    static const size_t SLOTS = 4;
    static const uint32_t TIMEOUT_MS = 10UL * 60UL * 1000UL;

    void remember(uint16_t tag, const String& target, uint32_t nowMs);
    // True (and forgets the request) when it matches one that is waiting
    bool take(uint16_t tag, const String& from, uint32_t nowMs);

private:
    struct Slot { uint16_t tag = 0; String target; uint32_t atMs = 0; };
    Slot slots_[SLOTS];
    size_t next_ = 0;
};
