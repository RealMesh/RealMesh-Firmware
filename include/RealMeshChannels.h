#ifndef REALMESH_CHANNELS_H
#define REALMESH_CHANNELS_H

// Private channels: a group chat that only nodes holding its key can read.
//
// A channel is a name and a 16-byte key, shared out of band (QR code in
// the app, or typed). Its messages go to the whole network like "svet",
// so every node relays them, but the text is sealed with AES-128-CCM:
//   payload = [channel tag 1 byte][3 random bytes][ciphertext][8-byte tag]
// The channel tag (from name and key) lets a node try only its matching
// channels. Nonce: message ID + the 3 random bytes + channel tag + the
// sender's first 5 UUID bytes. Message ID, type, sender UUID and the
// channel tag are authenticated.

#include <Arduino.h>
#include <vector>
#include "RealMeshTypes.h"
#include "RealMeshCrypto.h"

class RealMeshChannels {
public:
    static const size_t KEY_SIZE = 16;
    static const size_t OVERHEAD = 4 + RealMeshCrypto::TAG_SIZE;   // same as a direct message
    static const size_t MAX_CHANNELS = 8;
    static const size_t MAX_NAME = 16;

    struct Channel {
        String name;
        uint8_t key[KEY_SIZE];
        uint8_t tag;
    };

    // 2-16 characters: lowercase letters, digits, _ and -
    static bool isValidName(const String& name);
    static uint8_t tagFor(const String& name, const uint8_t key[KEY_SIZE]);

    // Adds a channel, or gives a known one a new key. False when the name
    // is not valid or all places are taken.
    bool add(const String& name, const uint8_t key[KEY_SIZE]);
    bool remove(const String& name);
    int find(const String& name) const;
    size_t count() const { return channels.size(); }
    const Channel& at(size_t index) const { return channels[index]; }

    // payload[0..length) sealed in place for channel `index`; returns the
    // new length (0 = failed)
    size_t seal(const MessagePacket& packet, int index, uint8_t* payload, size_t length, size_t capacity) const;
    // Sealed in place -> plain. Returns the plain length and the channel's
    // index, or -1 when none of our channels can read it.
    int open(const MessagePacket& packet, uint8_t* payload, size_t length, int& indexOut) const;

    // Storage: per channel [name length][name][16-byte key]
    std::vector<uint8_t> save() const;
    void load(const uint8_t* data, size_t length);

    // Key as 22 characters of URL-safe base64 (for QR codes and typing)
    static String keyToText(const uint8_t key[KEY_SIZE]);
    static bool keyFromText(const String& text, uint8_t key[KEY_SIZE]);

private:
    std::vector<Channel> channels;
    static void nonceFor(const MessagePacket& packet, uint8_t tag, const uint8_t random3[3],
                         uint8_t nonce[RealMeshCrypto::NONCE_SIZE]);
    static std::vector<uint8_t> aadFor(const MessagePacket& packet, uint8_t tag);
};

#endif // REALMESH_CHANNELS_H
