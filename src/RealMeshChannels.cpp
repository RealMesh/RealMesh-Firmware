#include "RealMeshChannels.h"
#include <string.h>

bool RealMeshChannels::isValidName(const String& name) {
    if (name.length() < 2 || name.length() > MAX_NAME) return false;
    for (size_t i = 0; i < name.length(); i++) {
        char c = name[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

uint8_t RealMeshChannels::tagFor(const String& name, const uint8_t key[KEY_SIZE]) {
    std::vector<uint8_t> input;
    const char* label = "realmesh-channel";
    input.insert(input.end(), label, label + strlen(label));
    input.insert(input.end(), name.c_str(), name.c_str() + name.length());
    input.push_back(0);
    input.insert(input.end(), key, key + KEY_SIZE);
    uint8_t digest[32];
    RealMeshCrypto::sha256(input.data(), input.size(), digest);
    return digest[0];
}

bool RealMeshChannels::add(const String& name, const uint8_t key[KEY_SIZE]) {
    if (!isValidName(name)) return false;
    int i = find(name);
    if (i < 0) {
        if (channels.size() >= MAX_CHANNELS) return false;
        channels.push_back(Channel());
        i = (int)channels.size() - 1;
        channels[i].name = name;
    }
    memcpy(channels[i].key, key, KEY_SIZE);
    channels[i].tag = tagFor(name, key);
    return true;
}

bool RealMeshChannels::remove(const String& name) {
    int i = find(name);
    if (i < 0) return false;
    memset(channels[i].key, 0, KEY_SIZE);
    channels.erase(channels.begin() + i);
    return true;
}

int RealMeshChannels::find(const String& name) const {
    for (size_t i = 0; i < channels.size(); i++) {
        if (channels[i].name == name) return (int)i;
    }
    return -1;
}

void RealMeshChannels::nonceFor(const MessagePacket& packet, uint8_t tag, const uint8_t random3[3],
                                uint8_t nonce[RealMeshCrypto::NONCE_SIZE]) {
    uint32_t id = packet.header.messageId;
    for (int i = 0; i < 4; i++) nonce[i] = (id >> (8 * i)) & 0xFF;
    memcpy(nonce + 4, random3, 3);
    nonce[7] = tag;
    memcpy(nonce + 8, packet.source.uuid.bytes, 5);
}

std::vector<uint8_t> RealMeshChannels::aadFor(const MessagePacket& packet, uint8_t tag) {
    std::vector<uint8_t> aad;
    uint32_t id = packet.header.messageId;
    for (int i = 0; i < 4; i++) aad.push_back((id >> (8 * i)) & 0xFF);
    aad.push_back(packet.header.messageType);
    aad.insert(aad.end(), packet.source.uuid.bytes, packet.source.uuid.bytes + RM_UUID_LENGTH);
    aad.push_back(tag);
    return aad;
}

size_t RealMeshChannels::seal(const MessagePacket& packet, int index, uint8_t* payload, size_t length,
                              size_t capacity) const {
    if (index < 0 || index >= (int)channels.size() || length + OVERHEAD > capacity) return 0;
    const Channel& channel = channels[index];
    uint8_t random3[3];
    RealMeshCrypto::randomBytes(random3, 3);
    uint8_t nonce[RealMeshCrypto::NONCE_SIZE];
    nonceFor(packet, channel.tag, random3, nonce);
    std::vector<uint8_t> aad = aadFor(packet, channel.tag);
    std::vector<uint8_t> sealed(length + RealMeshCrypto::TAG_SIZE);
    if (!RealMeshCrypto::seal(channel.key, nonce, aad.data(), aad.size(), payload, length, sealed.data())) {
        return 0;
    }
    payload[0] = channel.tag;
    memcpy(payload + 1, random3, 3);
    memcpy(payload + 4, sealed.data(), sealed.size());
    return length + OVERHEAD;
}

int RealMeshChannels::open(const MessagePacket& packet, uint8_t* payload, size_t length, int& indexOut) const {
    indexOut = -1;
    if (length < OVERHEAD) return -1;
    uint8_t tag = payload[0];
    size_t plainLength = length - OVERHEAD;
    std::vector<uint8_t> plain(plainLength + 1);
    for (size_t i = 0; i < channels.size(); i++) {
        if (channels[i].tag != tag) continue;
        uint8_t nonce[RealMeshCrypto::NONCE_SIZE];
        nonceFor(packet, tag, payload + 1, nonce);
        std::vector<uint8_t> aad = aadFor(packet, tag);
        if (!RealMeshCrypto::open(channels[i].key, nonce, aad.data(), aad.size(), payload + 4, plainLength,
                                  plain.data())) {
            continue;   // same tag, other key: try the next
        }
        memcpy(payload, plain.data(), plainLength);
        indexOut = (int)i;
        return (int)plainLength;
    }
    return -1;
}

std::vector<uint8_t> RealMeshChannels::save() const {
    std::vector<uint8_t> out;
    for (const auto& c : channels) {
        out.push_back((uint8_t)c.name.length());
        out.insert(out.end(), c.name.c_str(), c.name.c_str() + c.name.length());
        out.insert(out.end(), c.key, c.key + KEY_SIZE);
    }
    return out;
}

void RealMeshChannels::load(const uint8_t* data, size_t length) {
    channels.clear();
    size_t at = 0;
    while (at < length && channels.size() < MAX_CHANNELS) {
        size_t nameLength = data[at];
        if (at + 1 + nameLength + KEY_SIZE > length) break;
        String name;
        for (size_t i = 0; i < nameLength; i++) name += (char)data[at + 1 + i];
        add(name, data + at + 1 + nameLength);
        at += 1 + nameLength + KEY_SIZE;
    }
}

static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

String RealMeshChannels::keyToText(const uint8_t key[KEY_SIZE]) {
    String out;
    uint32_t bits = 0;
    int count = 0;
    for (size_t i = 0; i < KEY_SIZE; i++) {
        bits = (bits << 8) | key[i];
        count += 8;
        while (count >= 6) {
            count -= 6;
            out += B64[(bits >> count) & 0x3F];
        }
    }
    if (count > 0) out += B64[(bits << (6 - count)) & 0x3F];
    return out;   // 22 characters, no padding
}

bool RealMeshChannels::keyFromText(const String& text, uint8_t key[KEY_SIZE]) {
    String t;
    for (size_t i = 0; i < text.length(); i++) {
        char c = text[i];
        if (c != '=' && c != ' ' && c != '\n' && c != '\r') t += c;
    }
    if (t.length() != 22) return false;
    uint32_t bits = 0;
    int count = 0;
    size_t out = 0;
    for (size_t i = 0; i < t.length(); i++) {
        char c = t[i];
        if (c == '+') c = '-';     // standard base64 works too
        if (c == '/') c = '_';
        const char* p = strchr(B64, c);
        if (!p || !c) return false;
        bits = (bits << 6) | (uint32_t)(p - B64);
        count += 6;
        if (count >= 8) {
            count -= 8;
            if (out < KEY_SIZE) key[out++] = (bits >> count) & 0xFF;
        }
    }
    return out == KEY_SIZE;
}
