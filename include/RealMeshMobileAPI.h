#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <WiFiServer.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <BLESecurity.h>
#include <atomic>
#include <functional>
#include <mutex>
#include "RealMeshNode.h"
#include "RealMeshDisplay.h"
#include "RealMeshInbox.h"
#include "RealMeshRangeTest.h"

// Forward declaration for friend class
class RealMeshBLECharacteristicCallbacks;

class RealMeshAPI {
    // Make callback class a friend so it can access private methods
    friend class RealMeshBLECharacteristicCallbacks;
    
public:
    RealMeshAPI(RealMeshNode* node);
    
    // Initialize API interfaces
    bool beginBLE(const String& deviceName);
    bool beginWiFi(const String& ssid, const String& password, uint16_t port = 8080);
    void stopWiFi();
    void stopBLE();
    
    // Process API requests
    void loop();
    
    // Status methods
    bool isBLEEnabled() const { return bleEnabled; }
    bool isWiFiEnabled() const { return wifiEnabled; }
    String getBLEDeviceName() const { return bleDeviceName; }
    
    // Notifications pushed to the app without a request. They carry a
    // "type" field; answers to commands carry "success" instead.
    void notifyMessageReceived(const ReceivedMessage& message);
    void notifyDelivery(uint32_t messageId, const String& to, const char* status);
    void notifyAdminReply(const String& from, uint16_t tag, const String& json);
    // This node sent an SOS from its button (the app learns of its own SOS from the command's answer)
    void notifySosSent(uint32_t messageId, const String& text);
    // Battery warning level changed (low, critical, or back to ok)
    void notifyBattery();
    void notifyKeyEvent(const String& peer, const String& event);
    void notifyProbe(const std::vector<ProbeResult>& results);
    void notifyNameTaken(const RealMeshNode::NameTakenInfo& info);
    void notifyRouteBack(const String& address, uint8_t hops);
    // A quick message was sent from the node's button or with sendQuick
    void notifyQuickSent(uint32_t messageId, int index, const String& text, const String& to, bool fromButton);
    // A waypoint was added, moved or deleted (ours or heard from the mesh)
    void notifyWaypoint(const RealMeshWaypoint& w, bool deleted);
    // A node answered "which nodes do you hear?"
    void notifyNeighbourInfo(const String& from, const RealMeshNeighbourInfo::Answer& answer);
    void setSlowAdvertising(bool slow);
    // Copies every notification to the serial console as one line "EVT {json}",
    // so a test script on a computer sees what the app would see
    void setSerialEvents(bool on) { serialEvents = on; }
    bool serialEventsOn() const { return serialEvents; }   // power saving: advertise about once a second
    // Pairing with a phone: the node shows its PIN while a phone pairs and
    // reports whether pairing worked. Called from loop(), not the BLE task.
    enum PairingEvent : uint8_t { PAIRING_NONE = 0, PAIRING_SHOW_PIN, PAIRING_OK, PAIRING_FAILED };
    void setOnPairing(std::function<void(PairingEvent)> callback) { onPairing = callback; }
    void reportPairing(PairingEvent event) { pendingPairingEvent = event; }
    // Removes every phone that paired with this node; each must enter the PIN again
    int forgetPhones();
    int pairedPhoneCount();
    // Traceroute finished (or timed out)
    void notifyTrace(uint32_t traceId, const NodeAddress& target, bool success,
                     const std::vector<TraceHop>& forward, const std::vector<TraceHop>& back);
    
    // JSON API methods
    String processJsonCommand(const String& jsonStr);
    String getStatus();
    String getNodes(size_t offset = 0);   // one page of nodes, closest first
    String sendMessage(const String& address, const String& message, uint8_t priority = PRIORITY_DIRECT);
    String getNetworkStats();
    String controlLED(const JsonDocument& doc);
    String controlDisplay(const JsonDocument& doc);
    String changeName(const JsonDocument& doc);
    String getInbox(const JsonDocument& doc);
    String sendSOS();
    String getSettings();
    String applySettings(const JsonDocument& doc);
    String scheduleReboot();
    String setPosition(const JsonDocument& doc);
    String startTrace(const JsonDocument& doc);
    String otaBegin(const JsonDocument& doc);
    String otaStatus();
    String otaEnd();
    String forgetPhonesCommand();
    String securityCommand(const JsonDocument& doc);
    String channelsCommand(const String& command, const JsonDocument& doc);
    String adminCommand(const String& command, const JsonDocument& doc);
    String mqttCommand(const String& command, const JsonDocument& doc);
    String blockCommand(const String& command, const JsonDocument& doc);
    String probeCommand();
    String routesCommand(const String& command, const JsonDocument& doc);
    String prioritiesCommand(const String& command, const JsonDocument& doc);
    String quickCommand(const String& command, const JsonDocument& doc);
    String waypointCommand(const String& command, const JsonDocument& doc);
    String neighbourInfoCommand(const String& command, const JsonDocument& doc);
    String packetLogCommand(const JsonDocument& doc);
    String filterCommand(const String& command, const JsonDocument& doc);
    String boardCommand(const String& command, const JsonDocument& doc);
    String archiveCommand(const String& command, const JsonDocument& doc);
    String timeCommand(const String& command, const JsonDocument& doc);
    String getMap(size_t offset);
    void addTelemetry(JsonObject n, const NodeAddress& address, uint32_t now);
    void putTelemetry(JsonObject n, const NodeTelemetry& t);
    // {"command":"rangeTest","target":"a@b","count":20,"interval":30} or {"stop":true}
    String rangeTestCommand(const JsonDocument& doc);
    // Same, for the serial console; returns a line to print
    String startRangeTest(const String& target, uint16_t count, uint32_t intervalSec);
    String stopRangeTest();
    
private:
    RealMeshNode* meshNode;
    
    // BLE interface
    BLEServer* bleServer;
    BLECharacteristic* bleCharacteristic;
    bool bleEnabled;
    String bleDeviceName;
    
    // WiFi/TCP interface
    WiFiServer* tcpServer;
    bool wifiEnabled;
    
    // Command queue for async processing
    struct PendingCommand {
        String command;
        BLECharacteristic* characteristic;
    };
    std::vector<PendingCommand> pendingCommands;
    // onWrite() runs in the Bluetooth task while loop() runs in the Arduino
    // task, so the queue must be locked on both sides.
    std::mutex pendingCommandsMutex;
    
    std::function<void(PairingEvent)> onPairing;
    std::atomic<uint8_t> pendingPairingEvent{PAIRING_NONE};

    bool serialEvents = false;
    void mirrorEvent(const String& json);

    RealMeshRangeTest rangeTest;
    void runRangeTest();
    void finishRangeTest(bool stopped);
    void addRangeStats(JsonDocument& doc);

    uint32_t rebootAtMs = 0;
    uint32_t forgetPhonesAtMs = 0;   // restart requested by the app (0 = none)
    
    // Events kept for an app that was away (see RealMeshInbox.h)
    RealMeshInbox inbox;
    
    // Helper methods
    String createResponse(bool success, const String& data = "", const String& error = "");
    void sendNotification(const String& json);
    // Numbers the event, keeps it in the mailbox and pushes it to the app
    void recordEvent(JsonDocument& doc);
    // Sends one JSON document, split into frames when it is longer than
    // one notification can carry
    void sendFramed(const String& json);
    String currentRequestId;   // echoed back as "rid" so the app can match answers
    void handleTcpClient();
    void handleBLEClient();
    void processPendingCommands();
    void queueCommand(const String& command, BLECharacteristic* characteristic);
};