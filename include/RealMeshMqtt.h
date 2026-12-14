#pragma once
#include <Arduino.h>
#include <functional>
#include "RealMeshMqttTopics.h"

// ============================================================================
// MQTT bridge (Home Assistant and other home automation)
// ============================================================================
//
// A node within reach of a Wi-Fi network (usually a powered backbone node)
// joins it and connects to an MQTT broker. Received messages and the node's
// telemetry are published; messages published to the send topic go out on
// the mesh. Home Assistant discovers the sensors on its own. See
// RealMeshMqttTopics.h for the topics.

struct MqttConfig {
    bool enabled = false;
    String ssid;
    String wifiPass;
    String host;
    uint16_t port = 1883;
    String user;
    String pass;
    String prefix = "realmesh";
};

class RealMeshMqtt {
public:
    static RealMeshMqtt& instance();

    void load();                         // from NVS ("rmmqtt")
    bool save(const MqttConfig& config); // false if the values make no sense
    const MqttConfig& config() const { return cfg; }

    // Call often. address: this node's name@subdomain (empty until known)
    void loop(const String& address);

    bool wifiConnected() const;
    bool connected() const;
    // off, wifi (joining Wi-Fi), broker (connecting), online
    const char* stateName() const;

    void publishMessage(const String& from, const String& text, const String& to,
                        uint8_t hops, int16_t rssi, float snr, bool emergency);
    void publishTelemetry(const String& json);

    // Sends to the mesh; returns an error, or "" when it went out
    typedef std::function<String(const String& to, const String& text)> SendHandler;
    void setSendHandler(SendHandler handler) { sendHandler = handler; }
    // Builds the telemetry JSON (battery, nodes...) every few minutes
    typedef std::function<String()> TelemetrySource;
    void setTelemetrySource(TelemetrySource source) { telemetrySource = source; }

    void onMqttMessage(const char* topic, const uint8_t* payload, unsigned int length);

private:
    RealMeshMqtt() {}
    MqttConfig cfg;
    String address;          // the one we are connected as
    uint32_t lastWifiTry = 0;
    uint32_t lastBrokerTry = 0;
    uint32_t lastTelemetry = 0;
    bool wifiStarted = false;
    bool discoverySent = false;
    SendHandler sendHandler;
    TelemetrySource telemetrySource;

    void stop();
    bool connectBroker();
    void publishDiscovery();
    bool publish(const String& topic, const String& payload, bool retained = false);
};
