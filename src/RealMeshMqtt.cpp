#include "RealMeshMqtt.h"
#include "RealMeshConfig.h"
#include <WiFi.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>

using namespace RealMeshMqttTopics;

static WiFiClient wifiClient;
static PubSubClient mqtt(wifiClient);

static const uint32_t WIFI_RETRY_MS = 30000;
static const uint32_t BROKER_RETRY_MS = 15000;
static const uint32_t TELEMETRY_MS = 300000;

RealMeshMqtt& RealMeshMqtt::instance() {
    static RealMeshMqtt mqttBridge;
    return mqttBridge;
}

void RealMeshMqtt::load() {
    Preferences prefs;
    if (!prefs.begin("rmmqtt", true)) return;
    cfg.enabled = prefs.getBool("en", false);
    cfg.ssid = prefs.getString("ssid", "");
    cfg.wifiPass = prefs.getString("wpass", "");
    cfg.host = prefs.getString("host", "");
    cfg.port = prefs.getUShort("port", 1883);
    cfg.user = prefs.getString("user", "");
    cfg.pass = prefs.getString("pass", "");
    cfg.prefix = prefs.getString("prefix", "realmesh");
    prefs.end();
}

bool RealMeshMqtt::save(const MqttConfig& config) {
    if (config.enabled && (config.ssid.isEmpty() || config.host.isEmpty())) return false;
    if (config.ssid.length() > 32 || config.wifiPass.length() > 64 || config.host.length() > 64) return false;
    if (config.user.length() > 64 || config.pass.length() > 64 || config.port == 0) return false;
    if (!isValidPrefix(config.prefix)) return false;
    Preferences prefs;
    if (!prefs.begin("rmmqtt", false)) return false;
    prefs.putBool("en", config.enabled);
    prefs.putString("ssid", config.ssid);
    prefs.putString("wpass", config.wifiPass);
    prefs.putString("host", config.host);
    prefs.putUShort("port", config.port);
    prefs.putString("user", config.user);
    prefs.putString("pass", config.pass);
    prefs.putString("prefix", config.prefix);
    prefs.end();
    stop();   // reconnect with the new values
    cfg = config;
    return true;
}

bool RealMeshMqtt::wifiConnected() const {
    return wifiStarted && WiFi.status() == WL_CONNECTED;
}

bool RealMeshMqtt::connected() const {
    return wifiConnected() && mqtt.connected();
}

const char* RealMeshMqtt::stateName() const {
    if (!cfg.enabled) return "off";
    if (!wifiConnected()) return "wifi";
    if (!mqtt.connected()) return "broker";
    return "online";
}

void RealMeshMqtt::stop() {
    if (mqtt.connected()) {
        publish(topic(cfg.prefix, address, "status"), "offline", true);
        mqtt.disconnect();
    }
    if (wifiStarted) {
        WiFi.disconnect(false);
        wifiStarted = false;
    }
    discoverySent = false;
    lastWifiTry = 0;
    lastBrokerTry = 0;
}

void RealMeshMqtt::loop(const String& nodeAddress) {
    if (!cfg.enabled || nodeAddress.isEmpty()) {
        if (wifiStarted) stop();
        return;
    }
    if (nodeAddress != address) {
        // New name after a conflict: topics change, so start over
        if (mqtt.connected()) stop();
        address = nodeAddress;
    }
    uint32_t now = millis();

    if (WiFi.status() != WL_CONNECTED) {
        if (!wifiStarted || now - lastWifiTry > WIFI_RETRY_MS) {
            lastWifiTry = now;
            WiFi.enableSTA(true);   // keeps the app's access point if it is on
            WiFi.setAutoReconnect(true);
            WiFi.begin(cfg.ssid.c_str(), cfg.wifiPass.c_str());
            wifiStarted = true;
            Serial.printf("[MQTT] Joining Wi-Fi %s\n", cfg.ssid.c_str());
        }
        return;
    }

    if (!mqtt.connected()) {
        if (lastBrokerTry && now - lastBrokerTry < BROKER_RETRY_MS) return;
        lastBrokerTry = now;
        if (!connectBroker()) return;
    }
    mqtt.loop();

    if (telemetrySource && (lastTelemetry == 0 || now - lastTelemetry > TELEMETRY_MS)) {
        lastTelemetry = now;
        publishTelemetry(telemetrySource());
    }
}

bool RealMeshMqtt::connectBroker() {
    mqtt.setServer(cfg.host.c_str(), cfg.port);
    mqtt.setBufferSize(1024);
    mqtt.setSocketTimeout(3);   // short: LoRa packets wait while we block
    mqtt.setKeepAlive(60);
    mqtt.setCallback([](char* t, uint8_t* p, unsigned int n) { RealMeshMqtt::instance().onMqttMessage(t, p, n); });
    wifiClient.setTimeout(3);
    String clientId = "realmesh-" + nodeKey(address);
    String status = topic(cfg.prefix, address, "status");
    bool ok = cfg.user.isEmpty()
        ? mqtt.connect(clientId.c_str(), status.c_str(), 1, true, "offline")
        : mqtt.connect(clientId.c_str(), cfg.user.c_str(), cfg.pass.c_str(), status.c_str(), 1, true, "offline");
    if (!ok) {
        Serial.printf("[MQTT] Broker %s:%u refused or unreachable (state %d)\n", cfg.host.c_str(), cfg.port, mqtt.state());
        return false;
    }
    Serial.printf("[MQTT] Connected to %s:%u as %s\n", cfg.host.c_str(), cfg.port, clientId.c_str());
    publish(status, "online", true);
    mqtt.subscribe(topic(cfg.prefix, address, "send").c_str());
    mqtt.subscribe(topic(cfg.prefix, address, "send/svet").c_str());
    if (!discoverySent) publishDiscovery();
    lastTelemetry = 0;   // fresh values right away
    return true;
}

bool RealMeshMqtt::publish(const String& t, const String& payload, bool retained) {
    if (!mqtt.connected()) return false;
    return mqtt.publish(t.c_str(), (const uint8_t*)payload.c_str(), payload.length(), retained);
}

void RealMeshMqtt::publishMessage(const String& from, const String& text, const String& to,
                                  uint8_t hops, int16_t rssi, float snr, bool emergency) {
    if (!connected()) return;
    JsonDocument doc;
    doc["from"] = from;
    doc["to"] = to;           // svet, #channel or this node
    doc["text"] = text;
    doc["hops"] = hops;
    doc["rssi"] = rssi;
    doc["snr"] = snr;
    if (emergency) doc["emergency"] = true;
    String json;
    serializeJson(doc, json);
    publish(topic(cfg.prefix, address, "message"), json);
}

void RealMeshMqtt::publishTelemetry(const String& json) {
    if (!connected() || json.isEmpty()) return;
    publish(topic(cfg.prefix, address, "telemetry"), json, true);
}

void RealMeshMqtt::onMqttMessage(const char* t, const uint8_t* payload, unsigned int length) {
    if (!sendHandler || length == 0 || length > 1000) return;
    String topicName = t;
    String body((const char*)payload, length);
    String to, text;
    if (topicName.endsWith("/send/svet")) {
        to = "svet";
        text = body;
    } else {
        JsonDocument doc;
        if (deserializeJson(doc, body) != DeserializationError::Ok) {
            Serial.println("[MQTT] send: expected {\"to\":...,\"text\":...}");
            return;
        }
        to = doc["to"] | "";
        text = doc["text"] | "";
    }
    text.trim();
    if (to.isEmpty() || text.isEmpty()) return;
    String error = sendHandler(to, text);
    Serial.printf("[MQTT] Send to %s: %s\n", to.c_str(), error.isEmpty() ? "queued" : error.c_str());
    // Report back so automations can see what happened
    JsonDocument result;
    result["to"] = to;
    result["ok"] = error.isEmpty();
    if (!error.isEmpty()) result["error"] = error;
    String json;
    serializeJson(result, json);
    publish(topic(cfg.prefix, address, "sent"), json);
}

void RealMeshMqtt::publishDiscovery() {
    // Home Assistant MQTT discovery: one device with a few sensors and a
    // text box that sends to svet
    String key = nodeKey(address);
    String b = base(cfg.prefix, address);
    String device = String("{\"identifiers\":[\"realmesh_") + key + "\"],\"name\":\"RealMesh " +
                    jsonEscape(address) + "\",\"manufacturer\":\"RealMesh\",\"model\":\"Heltec Wireless Paper\"," +
                    "\"sw_version\":\"" RM_FIRMWARE_VERSION "\"}";
    String availability = String("\"availability_topic\":\"") + b + "/status\"";

    struct Sensor { const char* id; const char* name; const char* topicLeaf; const char* tpl; const char* extra; };
    const Sensor sensors[] = {
        {"battery", "Battery", "telemetry", "{{ value_json.bat }}", ",\"device_class\":\"battery\",\"unit_of_measurement\":\"%\",\"state_class\":\"measurement\""},
        {"voltage", "Battery voltage", "telemetry", "{{ (value_json.mv | float(0)) / 1000 }}", ",\"device_class\":\"voltage\",\"unit_of_measurement\":\"V\",\"state_class\":\"measurement\""},
        {"temperature", "Chip temperature", "telemetry", "{{ value_json.temp }}", ",\"device_class\":\"temperature\",\"unit_of_measurement\":\"\u00b0C\",\"state_class\":\"measurement\",\"entity_category\":\"diagnostic\""},
        {"nodes", "Known nodes", "telemetry", "{{ value_json.nodes }}", ",\"state_class\":\"measurement\",\"icon\":\"mdi:access-point-network\""},
        {"airtime", "Airtime used", "telemetry", "{{ value_json.duty }}", ",\"unit_of_measurement\":\"%\",\"state_class\":\"measurement\",\"icon\":\"mdi:radio-tower\""},
        {"last_message", "Last message", "message", "{{ value_json.from }}: {{ value_json.text[:200] }}", ",\"icon\":\"mdi:message-text\""},
        {"last_rssi", "Last message RSSI", "message", "{{ value_json.rssi }}", ",\"device_class\":\"signal_strength\",\"unit_of_measurement\":\"dBm\""},
    };
    for (const Sensor& s : sensors) {
        String config = String("{\"name\":\"") + s.name + "\",\"unique_id\":\"realmesh_" + key + "_" + s.id +
                        "\",\"state_topic\":\"" + b + "/" + s.topicLeaf + "\",\"value_template\":\"" + s.tpl + "\"," +
                        availability + s.extra + ",\"device\":" + device + "}";
        publish(String("homeassistant/sensor/realmesh_") + key + "_" + s.id + "/config", config, true);
    }
    String text = String("{\"name\":\"Send to svet\",\"unique_id\":\"realmesh_") + key +
                  "_send\",\"command_topic\":\"" + b + "/send/svet\",\"max\":200,\"icon\":\"mdi:send\"," +
                  availability + ",\"device\":" + device + "}";
    publish(String("homeassistant/text/realmesh_") + key + "_send/config", text, true);
    discoverySent = true;
}
