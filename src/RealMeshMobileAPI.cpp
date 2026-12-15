#include <math.h>
#include "RealMeshMobileAPI.h"
#include "RealMeshMqtt.h"
#include "RealMeshConfig.h"
#include "RealMeshSettings.h"
#include "RealMeshBattery.h"
#include "RealMeshOta.h"
#include <esp_gap_ble_api.h>
#include <esp_gatts_api.h>
#include <esp_random.h>
#include <vector>
#include <algorithm>

RealMeshAPI::RealMeshAPI(RealMeshNode* node) : 
    meshNode(node), 
    bleServer(nullptr),
    bleCharacteristic(nullptr),
    bleEnabled(false),
    tcpServer(nullptr), 
    wifiEnabled(false),
    inbox(esp_random()) {
}

// BLE Service and Characteristic UUIDs
#define SERVICE_UUID        "12345678-1234-1234-1234-123456789abc"
#define CHARACTERISTIC_UUID "87654321-4321-4321-4321-cba987654321"
// Firmware image chunks during an update (see RealMeshOta.h)
#define OTA_CHARACTERISTIC_UUID "87654322-4321-4321-4321-cba987654321"

// Only a phone that entered the node's PIN can read, write or subscribe.
// The phone pairs once; the bond is kept by both sides after that.
static const esp_gatt_perm_t RM_SECURE_RW = ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM;
static RealMeshAPI* pairingApi = nullptr;

class RealMeshSecurityCallbacks : public BLESecurityCallbacks {
    uint32_t onPassKeyRequest() override {
        return RealMeshSettings::instance().blePin();
    }
    void onPassKeyNotify(uint32_t passKey) override {
        Serial.printf("Pairing: the phone should ask for PIN %06u\n", (unsigned)passKey);
        if (pairingApi) pairingApi->reportPairing(RealMeshAPI::PAIRING_SHOW_PIN);
    }
    bool onConfirmPIN(uint32_t) override {
        return false;   // numeric comparison is not used, only the PIN
    }
    bool onSecurityRequest() override {
        return true;
    }
    void onAuthenticationComplete(esp_ble_auth_cmpl_t result) override {
        Serial.printf("Pairing %s\n", result.success ? "done" : "failed (wrong PIN?)");
        if (pairingApi) {
            pairingApi->reportPairing(result.success ? RealMeshAPI::PAIRING_OK : RealMeshAPI::PAIRING_FAILED);
        }
    }
};

class BLECallbacks: public BLEServerCallbacks {
    void onConnect(BLEServer* pServer) {
        Serial.println("BLE client connected");
    }
    
    void onDisconnect(BLEServer* pServer) {
        Serial.println("BLE client disconnected");
        RealMeshOta::instance().abort("Phone disconnected");
        // Restart advertising
        pServer->getAdvertising()->start();
    }
};

class RealMeshBLECharacteristicCallbacks: public BLECharacteristicCallbacks {
private:
    RealMeshAPI* api;
    
public:
    RealMeshBLECharacteristicCallbacks(RealMeshAPI* api) : api(api) {}
    
    void onWrite(BLECharacteristic *pCharacteristic) {
        String command = pCharacteristic->getValue().c_str();
        command.trim();
        
        if (command.length() > 0) {
            Serial.printf("BLE command received: %s\n", command.c_str());
            // Queue command for async processing instead of blocking BLE task
            api->queueCommand(command, pCharacteristic);
        }
    }
};

class RealMeshOtaCallbacks: public BLECharacteristicCallbacks {
    void onWrite(BLECharacteristic *pCharacteristic) {
        RealMeshOta::instance().write(pCharacteristic->getData(), pCharacteristic->getLength());
    }
};

bool RealMeshAPI::beginBLE(const String& deviceName) {
    Serial.println("Starting BLE for mobile API...");
    
    bleDeviceName = deviceName;
    
    // Initialize BLE
    BLEDevice::init(deviceName.c_str());
    // Let the phone negotiate a large MTU; long answers are framed anyway
    BLEDevice::setMTU(517);
    
    // Pairing with a static PIN. The phone asks for it once; the node shows
    // it on its info screen. Bonds are kept in flash by the BLE stack.
    pairingApi = this;
    BLEDevice::setEncryptionLevel(ESP_BLE_SEC_ENCRYPT_MITM);
    BLEDevice::setSecurityCallbacks(new RealMeshSecurityCallbacks());
    BLESecurity* security = new BLESecurity();
    security->setStaticPIN(RealMeshSettings::instance().blePin());
    security->setAuthenticationMode(ESP_LE_AUTH_REQ_SC_MITM_BOND);
    security->setCapability(ESP_IO_CAP_OUT);
    security->setInitEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
    security->setRespEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
    
    // Create BLE Server
    bleServer = BLEDevice::createServer();
    bleServer->setCallbacks(new BLECallbacks());
    
    // Create BLE Service
    BLEService *pService = bleServer->createService(SERVICE_UUID);
    
    // Create BLE Characteristic
    bleCharacteristic = pService->createCharacteristic(
        CHARACTERISTIC_UUID,
        BLECharacteristic::PROPERTY_READ |
        BLECharacteristic::PROPERTY_WRITE |
        BLECharacteristic::PROPERTY_NOTIFY
    );
    
    bleCharacteristic->setAccessPermissions(RM_SECURE_RW);
    bleCharacteristic->setCallbacks(new RealMeshBLECharacteristicCallbacks(this));
    BLE2902* cccd = new BLE2902();
    cccd->setAccessPermissions(RM_SECURE_RW);
    bleCharacteristic->addDescriptor(cccd);

    BLECharacteristic* ota = pService->createCharacteristic(
        OTA_CHARACTERISTIC_UUID,
        BLECharacteristic::PROPERTY_WRITE
    );
    ota->setAccessPermissions(RM_SECURE_RW);
    ota->setCallbacks(new RealMeshOtaCallbacks());
    
    // Start service
    pService->start();
    
    // Start advertising
    BLEAdvertising *pAdvertising = BLEDevice::getAdvertising();
    pAdvertising->addServiceUUID(SERVICE_UUID);
    pAdvertising->setScanResponse(true);
    pAdvertising->setMinPreferred(0x06);
    pAdvertising->setMaxPreferred(0x12);
    
    // Set device as connectable and discoverable
    pAdvertising->setAppearance(0x0080); // Generic Computer
    
    // Start advertising with proper settings
    BLEDevice::startAdvertising();
    
    Serial.printf("📡 BLE Advertising started\n");
    Serial.printf("   Device Name: %s\n", deviceName.c_str());
    Serial.printf("   Service UUID: %s\n", SERVICE_UUID);
    Serial.printf("   Device should be visible as: %s\n", deviceName.c_str());
    Serial.println("   Try scanning with a BLE scanner app like:");
    Serial.println("   - nRF Connect (Nordic) - recommended");
    Serial.println("   - BLE Scanner");
    Serial.println("   - LightBlue Explorer");
    
    // Add a delay to ensure advertising starts properly
    delay(100);
    
    bleEnabled = true;
    
    Serial.println("✅ BLE API ready");
    Serial.printf("   Device Name: %s\n", deviceName.c_str());
    Serial.printf("   Pairing PIN: %06u\n", (unsigned)RealMeshSettings::instance().blePin());
    
    return true;
}

void RealMeshAPI::stopBLE() {
    if (bleEnabled) {
        BLEDevice::deinit(false);
        bleServer = nullptr;
        bleCharacteristic = nullptr;
        bleEnabled = false;
        Serial.println("BLE API stopped");
    }
}

bool RealMeshAPI::beginWiFi(const String& ssid, const String& password, uint16_t port) {
    Serial.println("Starting WiFi AP for mobile API...");
    
    // Create WiFi Access Point
    WiFi.mode(WIFI_AP);
    bool success = WiFi.softAP(ssid.c_str(), password.c_str());
    
    if (!success) {
        Serial.println("Failed to create WiFi AP");
        return false;
    }
    
    Serial.print("WiFi AP started: ");
    Serial.println(WiFi.softAPIP());
    
    // Start TCP server
    tcpServer = new WiFiServer(port);
    tcpServer->begin();
    
    wifiEnabled = true;
    Serial.printf("TCP API server listening on port %d\n", port);
    return true;
}

void RealMeshAPI::loop() {
    if (wifiEnabled) {
        handleTcpClient();
    }
    
    // Process any pending BLE commands asynchronously
    processPendingCommands();
    RealMeshOta::instance().loop();

    runRangeTest();

    uint8_t pairing = pendingPairingEvent.exchange(PAIRING_NONE);
    if (pairing != PAIRING_NONE && onPairing) {
        onPairing((PairingEvent)pairing);
    }
    
    if (forgetPhonesAtMs && (int32_t)(millis() - forgetPhonesAtMs) >= 0) {
        forgetPhonesAtMs = 0;
        forgetPhones();
    }

    // Restart asked for by the app, once its answer has gone out
    if (rebootAtMs && (int32_t)(millis() - rebootAtMs) >= 0) {
        Serial.println("Restarting as requested by the app");
        if (meshNode) meshNode->prepareRestart();
        ESP.restart();
    }
}

void RealMeshAPI::queueCommand(const String& command, BLECharacteristic* characteristic) {
    PendingCommand cmd;
    cmd.command = command;
    cmd.characteristic = characteristic;
    size_t queued;
    {
        std::lock_guard<std::mutex> lock(pendingCommandsMutex);
        // Don't let a misbehaving client grow the queue without limit
        if (pendingCommands.size() >= 16) {
            Serial.println("Command queue full, dropping command");
            return;
        }
        pendingCommands.push_back(cmd);
        queued = pendingCommands.size();
    }
    Serial.printf("Command queued (total: %d)\n", queued);
}

void RealMeshAPI::processPendingCommands() {
    PendingCommand cmd;
    {
        std::lock_guard<std::mutex> lock(pendingCommandsMutex);
        if (pendingCommands.empty()) {
            return;
        }
        
        // Process one command at a time to avoid blocking
        cmd = pendingCommands.front();
        pendingCommands.erase(pendingCommands.begin());
    }
    
    Serial.printf("Processing queued command: %s\n", cmd.command.c_str());
    String response = processJsonCommand(cmd.command);
    
    // Send response back via BLE
    if (cmd.characteristic && bleEnabled) {
        sendFramed(response);
        Serial.println("Response sent via BLE");
    }
}

void RealMeshAPI::handleTcpClient() {
    WiFiClient client = tcpServer->available();
    if (client) {
        Serial.println("TCP client connected");
        
        String request = "";
        while (client.connected() && client.available()) {
            request += (char)client.read();
        }
        
        if (request.length() > 0) {
            String response = processJsonCommand(request);
            
            // Send HTTP response
            client.println("HTTP/1.1 200 OK");
            client.println("Content-Type: application/json");
            client.println("Access-Control-Allow-Origin: *");
            client.println("Connection: close");
            client.println();
            client.println(response);
        }
        
        client.stop();
        Serial.println("TCP client disconnected");
    }
}

void RealMeshAPI::stopWiFi() {
    if (wifiEnabled) {
        if (tcpServer) {
            delete tcpServer;
            tcpServer = nullptr;
        }
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_OFF);
        wifiEnabled = false;
        Serial.println("WiFi API stopped");
    }
}

String RealMeshAPI::processJsonCommand(const String& jsonStr) {
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, jsonStr);
    
    if (error) {
        return createResponse(false, "", "Invalid JSON");
    }
    
    String command = doc["command"];
    currentRequestId = doc["rid"] | "";
    
    if (command == "status") {
        return getStatus();
    } else if (command == "nodes") {
        return getNodes(doc["offset"] | 0);
    } else if (command == "send") {
        String address = doc["address"];
        String message = doc["message"];
        // "important": true, or "priority": 64-254 (direct messages only);
        // otherwise the node's own default for direct messages
        uint8_t priority = 0;
        if (doc["important"] | false) priority = PRIORITY_IMPORTANT;
        if (doc["priority"].is<int>()) {
            int p = doc["priority"].as<int>();
            priority = (uint8_t)std::max<int>(PRIORITY_PUBLIC, std::min<int>(PRIORITY_USER_MAX, p));
        }
        return sendMessage(address, message, priority);
    } else if (command == "stats") {
        return getNetworkStats();
    } else if (command == "led") {
        return controlLED(doc);
    } else if (command == "display") {
        return controlDisplay(doc);
    } else if (command == "changeName") {
        return changeName(doc);
    } else if (command == "inbox") {
        return getInbox(doc);
    } else if (command == "settings") {
        return getSettings();
    } else if (command == "setSettings") {
        return applySettings(doc);
    } else if (command == "reboot") {
        return scheduleReboot();
    } else if (command == "sos") {
        return sendSOS();
    } else if (command == "position") {
        return setPosition(doc);
    } else if (command == "trace") {
        return startTrace(doc);
    } else if (command == "otaBegin") {
        return otaBegin(doc);
    } else if (command == "otaStatus") {
        return otaStatus();
    } else if (command == "otaEnd") {
        return otaEnd();
    } else if (command == "rangeTest") {
        return rangeTestCommand(doc);
    } else if (command == "forgetPhones") {
        return forgetPhonesCommand();
    } else if (command == "security") {
        return securityCommand(doc);
    } else if (command == "channels" || command == "addChannel" || command == "removeChannel") {
        return channelsCommand(command, doc);
    } else if (command == "admins" || command == "addAdmin" || command == "removeAdmin" || command == "admin") {
        return adminCommand(command, doc);
    } else if (command == "announce") {
        // Send battery and (if shared) position to the nodes nearby now
        if (!meshNode) return createResponse(false, "", "Node not initialized");
        if (!meshNode->announceNow()) return createResponse(false, "", "Not sent: the node is still starting, or it announced a few minutes ago; try again later");
        return createResponse(true, "{\"announced\":true}");
    } else if (command == "blocked" || command == "block" || command == "unblock") {
        return blockCommand(command, doc);
    } else if (command == "probe") {
        return probeCommand();
    } else if (command == "routes" || command == "setRoute" || command == "removeRoute") {
        return routesCommand(command, doc);
    } else if (command == "priorities" || command == "setPriorities") {
        return prioritiesCommand(command, doc);
    } else if (command == "quickMessages" || command == "setQuickMessages" || command == "sendQuick") {
        return quickCommand(command, doc);
    } else if (command == "waypoints" || command == "sendWaypoint" || command == "deleteWaypoint") {
        return waypointCommand(command, doc);
    } else if (command == "neighbourInfo" || command == "askNeighbours") {
        return neighbourInfoCommand(command, doc);
    } else if (command == "packetLog") {
        return packetLogCommand(doc);
    } else if (command == "filter" || command == "setFilter") {
        return filterCommand(command, doc);
    } else if (command == "board" || command == "setBoard") {
        return boardCommand(command, doc);
    } else if (command == "archive" || command == "setArchive") {
        return archiveCommand(command, doc);
    } else if (command == "time" || command == "setTime") {
        return timeCommand(command, doc);
    } else if (command == "history") {
        // Ask a backbone node nearby for the public messages we missed
        if (!meshNode) return createResponse(false, "", "Node not initialized");
        if (!meshNode->requestHistory()) {
            return createResponse(false, "", "No backbone node nearby, or asked less than 30 s ago");
        }
        return createResponse(true, "{\"asked\":true}");
    } else if (command == "map") {
        return getMap(doc["offset"] | 0);
    } else if (command == "mqtt" || command == "setMqtt") {
        return mqttCommand(command, doc);
    } else if (command == "otaAbort") {
        RealMeshOta::instance().abort("Cancelled from the app");
        return otaStatus();
    } else {
        return createResponse(false, "", "Unknown command: " + command);
    }
}

String RealMeshAPI::getStatus() {
    if (!meshNode) {
        return createResponse(false, "", "Node not initialized");
    }
    
    JsonDocument doc;
    doc["address"] = meshNode->getOwnAddress().getFullAddress();
    doc["state"] = (int)meshNode->getCurrentState();
    doc["uptime"] = millis() / 1000;
    doc["stationary"] = meshNode->isStationary();
    doc["role"] = meshNode->roleName();
    doc["backboneNearby"] = meshNode->backboneNearby();
    doc["powerSave"] = meshNode->powerSaveActive();
    if (meshNode->isNameTaken()) {
        // Another node holds this name: only an SOS can be sent until it changes
        JsonObject taken = doc["nameTaken"].to<JsonObject>();
        taken["holder"] = meshNode->nameTakenDetails().holderUuid;
        taken["heardMinutesAgo"] = meshNode->nameTakenDetails().holderAgeMin;
        taken["toldBy"] = meshNode->nameTakenDetails().toldBy;
    }
    doc["probeRunning"] = meshNode->probeRunning();
    doc["unix"] = meshNode->clock().now(millis());   // 0 while the node doesn't know the time (0.13.0)
    doc["firmware"] = RM_FIRMWARE_VERSION;
    doc["protocol"] = RM_PROTOCOL_VERSION;
    doc["frequency"] = regionInfo(RealMeshSettings::instance().activeRegion()).frequencyMHz;
    doc["region"] = regionName(RealMeshSettings::instance().activeRegion());
    doc["maxPublicLength"] = meshNode->maxMessageLength("svet");
    doc["knownNodes"] = meshNode->getKnownNodesCount();
    doc["txQueue"] = meshNode->getTxQueueSize();
    doc["boot"] = inbox.boot();
    doc["inboxLast"] = inbox.lastSeq();
    RealMeshSettings& settings = RealMeshSettings::instance();
    doc["radioProfile"] = radioProfileName(settings.activeRadioProfile());
    doc["spreadingFactor"] = radioProfileSpreadingFactor(settings.activeRadioProfile());
    doc["bandwidth"] = RM_BANDWIDTH_KHZ;
    doc["txPower"] = settings.txPower();
    if (settings.hasPosition()) {
        JsonObject pos = doc["position"].to<JsonObject>();
        pos["lat"] = settings.latitude();
        pos["lon"] = settings.longitude();
        if (settings.positionAgeKnown()) pos["age"] = settings.positionAgeSeconds();
    }
    RealMeshBattery& battery = RealMeshBattery::instance();
    JsonObject bat = doc["battery"].to<JsonObject>();
    bat["present"] = battery.present();
    if (battery.present()) {
        bat["percent"] = battery.percent();
        bat["mv"] = battery.millivolts();
        bat["level"] = battery.levelName();
        doc["batteryPercent"] = battery.percent();
    }
    
    String result;
    serializeJson(doc, result);
    return createResponse(true, result);
}

String RealMeshAPI::getNodes(size_t offset) {
    if (!meshNode) {
        return createResponse(false, "", "Node not initialized");
    }
    
    JsonDocument doc;
    JsonArray nodes = doc["nodes"].to<JsonArray>();
    
    // Closest first, a few per answer: a BLE notification only carries as
    // much as the negotiated MTU, so the app asks for more with "offset"
    auto knownNodes = meshNode->getKnownNodes();
    std::sort(knownNodes.begin(), knownNodes.end(), [](const KnownNode& a, const KnownNode& b) {
        return a.hops != b.hops ? a.hops < b.hops : (int32_t)(a.lastHeardMs - b.lastHeardMs) > 0;
    });
    uint32_t now = millis();
    const size_t pageSize = 4;
    for (size_t i = offset; i < knownNodes.size() && i < offset + pageSize; i++) {
        const KnownNode& node = knownNodes[i];
        JsonObject n = nodes.add<JsonObject>();
        n["address"] = node.address.getFullAddress();
        n["hops"] = node.hops;
        n["rssi"] = node.rssi;
        n["snr"] = node.snr;
        n["lastHeard"] = (now - node.lastHeardMs) / 1000;   // seconds ago
        n["stationary"] = node.status == NODE_STATIONARY;
        n["backbone"] = node.status == NODE_STATIONARY;
        addTelemetry(n, node.address, now);
    }
    
    doc["count"] = knownNodes.size();
    doc["offset"] = offset;
    
    String result;
    serializeJson(doc, result);
    return createResponse(true, result);
}

String RealMeshAPI::sendMessage(const String& address, const String& message, uint8_t priority) {
    // Supports direct messages (node@domain) or public broadcast (use "svet" or "@")
    if (!meshNode) {
        return createResponse(false, "", "Node not initialized");
    }
    
    if (address.isEmpty() || message.isEmpty()) {
        return createResponse(false, "", "Address and message required");
    }
    
    uint32_t id = meshNode->sendMessage(address, message, priority);
    if (!id) {
        return createResponse(false, "", "Not sent: " + meshNode->getLastSendError());
    }
    
    // The message is queued, not delivered yet. For direct messages a
    // "delivery" notification with this id follows.
    bool isPublic = address == "svet" || address == "@";
    bool isChannel = address.startsWith("#");
    JsonDocument doc;
    doc["id"] = id;
    doc["to"] = isPublic ? "svet" : address;
    doc["channel"] = isPublic ? "svet" : isChannel ? address : "direct";
    doc["status"] = "queued";
    if (!isPublic && !isChannel && priority >= PRIORITY_IMPORTANT) doc["important"] = true;
    if (!isPublic && !isChannel && RealMeshSettings::instance().encryptDirect()) {
        doc["encrypted"] = true;
        // No key yet: the node asks for it first, so delivery takes longer
        if (!meshNode->hasKeyFor(address)) doc["waitingForKey"] = true;
    }
    String result;
    serializeJson(doc, result);
    return createResponse(true, result);
}

String RealMeshAPI::getNetworkStats() {
    if (!meshNode) {
        return createResponse(false, "", "Node not initialized");
    }
    
    auto stats = meshNode->getNetworkStats();
    
    JsonDocument doc;
    doc["messagesSent"] = stats.messagesSent;
    doc["messagesReceived"] = stats.messagesReceived;
    doc["messagesForwarded"] = stats.messagesForwarded;
    doc["messagesDropped"] = stats.messagesDropped;
    doc["relaysCancelled"] = stats.relaysCancelled;
    doc["hopResends"] = stats.hopResends;
    doc["unsentTries"] = stats.unsentTries;
    doc["messagesDelivered"] = stats.messagesDelivered;
    doc["messagesFailed"] = stats.messagesFailed;
    doc["routingTableSize"] = stats.routingTableSize;
    doc["avgRSSI"] = stats.avgRSSI;
    doc["lastAnnounce"] = stats.lastHeartbeat;
    doc["airtimeUsedMs"] = stats.airtimeUsedMs;      // in the last hour
    doc["dutyCycleUsed"] = stats.networkLoad;        // % of the hourly budget
    doc["heldMessages"] = stats.heldMessages;        // backbone: kept for nodes out of reach
    doc["heldReleased"] = stats.heldReleased;
    doc["staticRouted"] = stats.staticRouted;        // sent along a static route
    doc["nameConflicts"] = stats.nameConflicts;      // nodes told their name is taken
    doc["prioritiesCapped"] = stats.prioritiesCapped; // backbone: other subdomains' messages lowered
    doc["routesLostSent"] = stats.routesLostSent;    // told a sender the way broke here
    doc["routesLostHeard"] = stats.routesLostHeard;  // routes dropped (or retried at once) on such notices
    doc["filteredSenders"] = stats.filteredSenders;  // backbone: blocked senders' packets kept here
    doc["filteredTypes"] = stats.filteredTypes;      // backbone: other subdomains' filtered types kept here
    doc["routesBackSent"] = stats.routesBackSent;    // told such a sender the way works again
    doc["routesBackHeard"] = stats.routesBackHeard;  // a lost node reachable again
    RealMeshNode::AirStats air = meshNode->getAirStats();
    if (air.noiseKnown) doc["noiseFloor"] = (int)lroundf(air.noiseFloor);   // dBm
    doc["receiveErrors"] = air.receiveErrors;
    doc["channelBusy"] = air.channelBusy;
    
    String result;
    serializeJson(doc, result);
    return createResponse(true, result);
}

String RealMeshAPI::createResponse(bool success, const String& data, const String& error) {
    JsonDocument doc;
    doc["success"] = success;
    doc["timestamp"] = millis();
    if (!currentRequestId.isEmpty()) {
        doc["rid"] = currentRequestId;
    }
    
    if (success && !data.isEmpty()) {
        JsonDocument dataDoc;
        deserializeJson(dataDoc, data);
        doc["data"] = dataDoc;
    } else if (!success && !error.isEmpty()) {
        doc["error"] = error;
    }
    
    String result;
    serializeJson(doc, result);
    return result;
}

String RealMeshAPI::controlLED(const JsonDocument& doc) {
    // Get reference to global LED manager
    extern RealMeshLEDManager* ledManager;
    
    if (!ledManager) {
        return createResponse(false, "", "LED manager not available");
    }
    
    String action = doc["action"];
    
    if (action == "on") {
        ledManager->setLED(true);
        return createResponse(true, "{\"state\":\"on\"}");
    } else if (action == "off") {
        ledManager->setLED(false);
        return createResponse(true, "{\"state\":\"off\"}");
    } else if (action == "toggle") {
        ledManager->toggleLED();
        bool state = ledManager->getLEDState();
        return createResponse(true, "{\"state\":\"" + String(state ? "on" : "off") + "\"}");
    } else if (action == "heartbeat") {
        bool enabled = doc["enabled"];
        ledManager->setHeartbeatEnabled(enabled);
        return createResponse(true, "{\"heartbeat\":" + String(enabled ? "true" : "false") + "}");
    } else if (action == "interval") {
        int interval = doc["interval"];
        if (interval >= 100 && interval <= 10000) {
            ledManager->setHeartbeatInterval(interval);
            return createResponse(true, "{\"interval\":" + String(interval) + "}");
        } else {
            return createResponse(false, "", "Invalid interval (100-10000ms)");
        }
    } else if (action == "status") {
        JsonDocument statusDoc;
        statusDoc["state"] = ledManager->getLEDState() ? "on" : "off";
        statusDoc["heartbeat"] = ledManager->isHeartbeatEnabled();
        statusDoc["interval"] = ledManager->getHeartbeatInterval();
        
        String statusStr;
        serializeJson(statusDoc, statusStr);
        return createResponse(true, statusStr);
    } else if (action == "flash") {
        String pattern = doc["pattern"];
        if (pattern == "success") {
            ledManager->flashSuccess(2);
        } else if (pattern == "error") {
            ledManager->flashError(3);
        } else if (pattern == "warning") {
            ledManager->flashWarning(4);
        } else {
            return createResponse(false, "", "Invalid flash pattern");
        }
        return createResponse(true, "{\"flash\":\"" + pattern + "\"}");
    } else {
        return createResponse(false, "", "Invalid LED action");
    }
}

String RealMeshAPI::controlDisplay(const JsonDocument& doc) {
    // Get reference to global display manager
    extern RealMeshDisplayManager* displayManager;
    
    if (!displayManager) {
        return createResponse(false, "", "Display manager not available");
    }
    
    String action = doc["action"];
    
    if (action == "next") {
        displayManager->nextScreen();
        return createResponse(true, "{\"screen\":" + String(displayManager->getCurrentScreen()) + "}");
    } else if (action == "prev") {
        displayManager->previousScreen();
        return createResponse(true, "{\"screen\":" + String(displayManager->getCurrentScreen()) + "}");
    } else if (action == "set") {
        int screen = doc["screen"];
        if (screen >= 0 && screen < SCREEN_COUNT) {
            displayManager->setCurrentScreen((DisplayScreen)screen);
            return createResponse(true, "{\"screen\":" + String(screen) + "}");
        } else {
            return createResponse(false, "", "Invalid screen number (0-" + String(SCREEN_COUNT - 1) + ")");
        }
    } else if (action == "message") {
        String title = doc["title"];
        String message = doc["message"];
        String type = doc["type"];
        int duration = doc["duration"];
        
        if (duration <= 0) duration = 5000;
        
        DisplayMessageType msgType = DISPLAY_MSG_INFO;
        if (type == "error") msgType = DISPLAY_MSG_ERROR;
        else if (type == "warning") msgType = DISPLAY_MSG_WARNING;
        else if (type == "success") msgType = DISPLAY_MSG_SUCCESS;
        
        displayManager->showTemporaryMessage(title, message, msgType, duration);
        return createResponse(true, "{\"message\":\"shown\"}");
    } else if (action == "status") {
        JsonDocument statusDoc;
        statusDoc["currentScreen"] = displayManager->getCurrentScreen();
        statusDoc["batteryPercent"] = RealMeshBattery::instance().percent();
        statusDoc["unreadMessages"] = displayManager->getUnreadCount();
        
        String statusStr;
        serializeJson(statusDoc, statusStr);
        return createResponse(true, statusStr);
    } else {
        return createResponse(false, "", "Invalid display action");
    }
}

String RealMeshAPI::changeName(const JsonDocument& doc) {
    if (!meshNode) {
        return createResponse(false, "", "Node not initialized");
    }
    
    String nodeId = doc["nodeId"];
    String subdomain = doc["subdomain"];
    
    if (nodeId.isEmpty() || subdomain.isEmpty()) {
        return createResponse(false, "", "Both nodeId and subdomain are required");
    }
    
    String currentAddress = meshNode->getOwnAddress().getFullAddress();
    String newAddress = nodeId + "@" + subdomain;
    
    meshNode->setDesiredName(nodeId, subdomain);
    
    // Update display immediately
    if (displayManager) {
        displayManager->setNodeName(nodeId);
        displayManager->setNodeAddress(newAddress);
        displayManager->showTemporaryMessage("Name Changed", 
            "New: " + newAddress + "\nReboot required", DISPLAY_MSG_INFO, 8000);
    }
    
    JsonDocument responseDoc;
    responseDoc["oldAddress"] = currentAddress;
    responseDoc["newAddress"] = newAddress;
    responseDoc["rebootRequired"] = true;
    
    String responseStr;
    serializeJson(responseDoc, responseStr);
    return createResponse(true, responseStr, "Name change scheduled. Reboot required to apply.");
}

void RealMeshAPI::sendFramed(const String& json) {
    if (!bleEnabled || !bleCharacteristic) {
        return;
    }
    // A notification carries at most MTU-3 bytes
    uint16_t mtu = 23;
    if (bleServer && bleServer->getConnectedCount() > 0) {
        mtu = bleServer->getPeerMTU(bleServer->getConnId());
        if (mtu < 23) mtu = 23;
    }
    std::vector<String> frames = realMeshFrames(json, mtu - 3);
    for (size_t i = 0; i < frames.size(); i++) {
        bleCharacteristic->setValue((uint8_t*)frames[i].c_str(), frames[i].length());
        bleCharacteristic->notify();
        if (frames.size() > 1) {
            delay(8);   // let the stack send the frame before the next one
        }
    }
}

void RealMeshAPI::mirrorEvent(const String& json) {
    if (!serialEvents) return;
    Serial.print("\nEVT ");
    Serial.println(json);
}

void RealMeshAPI::sendNotification(const String& json) {
    mirrorEvent(json);
    sendFramed(json);
}

void RealMeshAPI::recordEvent(JsonDocument& doc) {
    uint32_t seq = inbox.reserveSeq();
    doc["seq"] = seq;
    doc["boot"] = inbox.boot();
    String json;
    serializeJson(doc, json);
    inbox.push(seq, json);
    sendNotification(json);
}

String RealMeshAPI::getInbox(const JsonDocument& doc) {
    // {"command":"inbox","since":N,"boot":B} answers with the first event
    // after N. The app asks again with the new number while "remaining" > 0.
    // A different boot id means the node restarted and the app's number
    // belongs to the old mailbox, so it starts from the beginning.
    uint32_t since = doc["since"] | 0;
    uint32_t boot = doc["boot"] | 0;
    bool restarted = boot != 0 && boot != inbox.boot();
    if (restarted) {
        since = 0;
    }
    
    JsonDocument out;
    out["boot"] = inbox.boot();
    out["last"] = inbox.lastSeq();
    out["restarted"] = restarted;
    out["uptime"] = millis() / 1000;   // events carry "timestamp" in node uptime
    uint32_t seq;
    String json;
    size_t remaining;
    bool missed;
    if (inbox.next(since, seq, json, remaining, missed)) {
        JsonDocument item;
        deserializeJson(item, json);
        out["item"] = item;
        out["remaining"] = remaining;
    } else {
        out["remaining"] = 0;
    }
    if (missed) {
        out["missed"] = true;   // older events no longer fit in the mailbox
    }
    
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

void RealMeshAPI::notifyMessageReceived(const ReceivedMessage& message) {
    JsonDocument doc;
    doc["type"] = "message";
    doc["id"] = message.id;
    doc["from"] = message.from;
    doc["message"] = message.text;
    // "svet", "direct" or "#name" for a private channel
    doc["channel"] = !message.channel.isEmpty() ? "#" + message.channel : message.isPublic ? "svet" : "direct";
    if (message.isEmergency) doc["emergency"] = true;
    else if (message.priority >= PRIORITY_IMPORTANT) doc["important"] = true;
    if (!message.isEmergency) doc["priority"] = message.priority;
    if (message.isEncrypted) doc["encrypted"] = true;
    if (message.fromHistory) {
        doc["history"] = true;              // missed earlier, replayed by a backbone node
        doc["ageMin"] = message.ageMinutes;
    }
    doc["hops"] = message.hops;
    doc["rssi"] = message.rssi;
    doc["snr"] = message.snr;
    doc["timestamp"] = message.receivedAtMs / 1000;   // node uptime, seconds
    
    recordEvent(doc);
    Serial.printf("[API] Notified app: message from %s\n", message.from.c_str());
}

void RealMeshAPI::notifyDelivery(uint32_t messageId, const String& to, const char* status) {
    JsonDocument doc;
    doc["type"] = "delivery";
    doc["id"] = messageId;
    doc["to"] = to;
    doc["status"] = status;   // relayed, delivered or failed
    recordEvent(doc);
}

void RealMeshAPI::notifyAdminReply(const String& from, uint16_t tag, const String& json) {
    JsonDocument doc;
    doc["type"] = "adminReply";
    doc["from"] = from;
    doc["tag"] = tag;
    JsonDocument reply;
    if (deserializeJson(reply, json) == DeserializationError::Ok) {
        doc["reply"] = reply;
    } else {
        doc["text"] = json;
    }
    recordEvent(doc);
}

String RealMeshAPI::sendSOS() {
    if (!meshNode) {
        return createResponse(false, "", "Node not initialized");
    }
    String text = meshNode->buildSosText();
    uint32_t id = meshNode->sendSOS();
    if (!id) {
        return createResponse(false, "", "SOS not sent: " + meshNode->getLastSendError());
    }
    JsonDocument doc;
    doc["id"] = id;
    doc["text"] = text;
    doc["repeats"] = RM_SOS_REPEATS;
    String result;
    serializeJson(doc, result);
    return createResponse(true, result);
}

String RealMeshAPI::setPosition(const JsonDocument& doc) {
    // {"command":"position","lat":44.8,"lon":20.4}: the phone's position,
    // kept for an SOS sent from the node's button
    if (!doc["lat"].is<double>() || !doc["lon"].is<double>()) {
        return createResponse(false, "", "lat and lon required");
    }
    if (!RealMeshSettings::instance().setPosition(doc["lat"].as<double>(), doc["lon"].as<double>())) {
        return createResponse(false, "", "Invalid position");
    }
    return createResponse(true, "{\"stored\":true}");
}

void RealMeshAPI::notifySosSent(uint32_t messageId, const String& text) {
    JsonDocument doc;
    doc["type"] = "sos";
    doc["id"] = messageId;
    doc["message"] = text;
    doc["timestamp"] = millis() / 1000;
    recordEvent(doc);
}

String RealMeshAPI::otaBegin(const JsonDocument& doc) {
    size_t size = doc["size"] | 0;
    String md5 = doc["md5"] | "";
    md5.toLowerCase();
    String error;
    if (!RealMeshOta::instance().begin(size, md5, error)) {
        return createResponse(false, "", error);
    }
    if (displayManager) {
        displayManager->showTemporaryMessage("Azuriranje", "Novi firmver stize preko Bluetooth-a", DISPLAY_MSG_INFO, 10000);
    }
    return otaStatus();
}

String RealMeshAPI::otaStatus() {
    RealMeshOta& ota = RealMeshOta::instance();
    JsonDocument out;
    out["active"] = ota.active();
    out["received"] = ota.received();
    out["size"] = ota.size();
    out["maxSize"] = RealMeshOta::maxSize();
    out["firmware"] = RM_FIRMWARE_VERSION;
    if (ota.lastError().length()) out["error"] = ota.lastError();
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::otaEnd() {
    String error;
    if (!RealMeshOta::instance().end(error)) {
        if (displayManager) {
            displayManager->showTemporaryMessage("Azuriranje nije uspelo", error, DISPLAY_MSG_ERROR, 10000);
        }
        return createResponse(false, "", error);
    }
    if (displayManager) {
        displayManager->showTemporaryMessage("Azuriranje gotovo", "Restartujem...", DISPLAY_MSG_SUCCESS, 5000);
    }
    // Same as "reboot": the answer goes out first, then the node restarts
    // into the new firmware
    rebootAtMs = millis() + 1500;
    if (rebootAtMs == 0) rebootAtMs = 1;
    return createResponse(true, "{\"rebooting\":true}");
}

String RealMeshAPI::startTrace(const JsonDocument& doc) {
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    String target = doc["target"] | "";
    uint32_t id = meshNode->sendTrace(target);
    if (!id) return createResponse(false, "", meshNode->getLastSendError());
    JsonDocument out;
    out["id"] = id;
    out["target"] = target;
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

void RealMeshAPI::notifyTrace(uint32_t traceId, const NodeAddress& target, bool success,
                              const std::vector<TraceHop>& forward, const std::vector<TraceHop>& back) {
    if (rangeTest.owns(traceId)) {
        // A range test probe: how the target heard the last hop on the way
        // there, and how this node heard the last hop on the way back
        bool ok = success && !forward.empty() && !back.empty();
        int16_t rssiBack = ok ? back.back().rssi : 0;
        float snrBack = ok ? back.back().snr : 0;
        rangeTest.probeFinished(traceId, ok, rssiBack, snrBack);
        JsonDocument probe;
        probe["type"] = "rangeProbe";
        probe["target"] = target.getFullAddress();
        probe["id"] = traceId;
        probe["success"] = ok;
        if (ok) {
            probe["hops"] = forward.size();
            probe["rssiThere"] = forward.back().rssi;
            probe["snrThere"] = forward.back().snr;
            probe["rssiBack"] = rssiBack;
            probe["snrBack"] = snrBack;
        }
        addRangeStats(probe);
        Serial.printf("Range probe to %s: %s", target.getFullAddress().c_str(), ok ? "answered" : "lost");
        if (ok) Serial.printf(", %d hop(s), there %d dBm / back %d dBm", (int)forward.size(), forward.back().rssi, rssiBack);
        Serial.printf(" (%u of %u lost)\n", rangeTest.stats().sent - rangeTest.stats().answered, rangeTest.stats().sent);
        // Probes are live data only; they would crowd out messages in the mailbox
        String json;
        serializeJson(probe, json);
        mirrorEvent(json);
        if (bleEnabled && bleServer && bleServer->getConnectedCount() > 0) sendFramed(json);
        if (rangeTest.finished()) finishRangeTest(false);
        return;
    }
    JsonDocument doc;
    doc["type"] = "trace";
    doc["id"] = traceId;
    doc["target"] = target.getFullAddress();
    doc["success"] = success;
    doc["timestamp"] = millis() / 1000;
    auto fill = [this](JsonArray arr, const std::vector<TraceHop>& hops) {
        for (const TraceHop& hop : hops) {
            JsonObject o = arr.add<JsonObject>();
            o["node"] = meshNode ? meshNode->nameForShortId(hop.id) : String(hop.id);
            o["rssi"] = hop.rssi;
            o["snr"] = hop.snr;
        }
    };
    if (success) {
        fill(doc["forward"].to<JsonArray>(), forward);
        fill(doc["back"].to<JsonArray>(), back);
    }
    recordEvent(doc);
}

void RealMeshAPI::setSlowAdvertising(bool slow) {
    // Units of 0.625 ms: about 0.5-1 s when saving power, else ~100 ms
    BLEAdvertising* advertising = BLEDevice::getAdvertising();
    if (!advertising) return;
    advertising->setMinInterval(slow ? 0x320 : 0x20);
    advertising->setMaxInterval(slow ? 0x640 : 0xA0);
    if (bleServer && bleServer->getConnectedCount() == 0) {
        advertising->stop();
        advertising->start();
    }
}

String RealMeshAPI::securityCommand(const JsonDocument& doc) {
    // {"command":"security","address":"deki@zemun"}: the security code for
    // that node (compare it in person), {"forget":true} to drop a changed
    // key, {"request":true} to ask the node for its key now
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    String address = doc["address"] | "";
    if (address.indexOf('@') <= 0) return createResponse(false, "", "address required: name@subdomain");
    if (doc["forget"] | false) {
        meshNode->forgetKey(address);
    }
    if (doc["request"] | false) {
        if (!meshNode->requestKey(address)) return createResponse(false, "", "Unknown node");
    }
    JsonDocument out;
    out["address"] = address;
    out["haveKey"] = meshNode->hasKeyFor(address);
    String code = meshNode->securityCode(address);
    if (code.length()) out["code"] = code;
    out["ownFingerprint"] = meshNode->keyFingerprint();
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

void RealMeshAPI::notifyKeyEvent(const String& peer, const String& event) {
    JsonDocument doc;
    doc["type"] = "key";
    doc["peer"] = peer;
    doc["event"] = event;     // learned, changed, noAnswer
    recordEvent(doc);
}

void RealMeshAPI::notifyProbe(const std::vector<ProbeResult>& results) {
    // "Who hears me?" answers, best first. "there" = how the neighbour heard
    // our question, "here" = how we heard its answer.
    JsonDocument doc;
    doc["type"] = "probe";
    doc["timestamp"] = millis() / 1000;
    JsonArray nodes = doc["nodes"].to<JsonArray>();
    for (const ProbeResult& r : results) {
        JsonObject o = nodes.add<JsonObject>();
        o["address"] = r.address.getFullAddress();
        o["rssiThere"] = r.theirRssi;
        o["snrThere"] = r.theirSnr;
        o["rssiHere"] = r.ourRssi;
        o["snrHere"] = r.ourSnr;
        o["backbone"] = r.backbone;
    }
    recordEvent(doc);
}

void RealMeshAPI::notifyNameTaken(const RealMeshNode::NameTakenInfo& info) {
    JsonDocument doc;
    doc["type"] = "nameTaken";
    doc["address"] = meshNode ? meshNode->getOwnAddress().getFullAddress() : String("");
    doc["holder"] = info.holderUuid;
    doc["heardMinutesAgo"] = info.holderAgeMin;
    doc["toldBy"] = info.toldBy;
    doc["timestamp"] = millis() / 1000;
    recordEvent(doc);
}

void RealMeshAPI::notifyRouteBack(const String& address, uint8_t hops) {
    // A node we couldn't reach can be reached again: the app may offer to
    // send failed messages to it once more
    JsonDocument doc;
    doc["type"] = "routeBack";
    doc["address"] = address;
    doc["hops"] = hops;
    doc["timestamp"] = millis() / 1000;
    recordEvent(doc);
}

void RealMeshAPI::notifyBattery() {
    RealMeshBattery& battery = RealMeshBattery::instance();
    JsonDocument doc;
    doc["type"] = "battery";
    doc["level"] = battery.levelName();
    doc["percent"] = battery.percent();
    doc["mv"] = battery.millivolts();
    doc["timestamp"] = millis() / 1000;
    recordEvent(doc);
}

String RealMeshAPI::getSettings() {
    if (!meshNode) {
        return createResponse(false, "", "Node not initialized");
    }
    RealMeshSettings& settings = RealMeshSettings::instance();
    JsonDocument doc;
    NodeAddress own = meshNode->getOwnAddress();
    doc["name"] = own.nodeId;
    doc["subdomain"] = own.subdomain;
    doc["stationary"] = meshNode->isStationary();
    doc["role"] = meshNode->roleName();
    doc["txPower"] = settings.txPower();
    doc["txPowerMin"] = RealMeshSettings::MIN_TX_POWER;
    doc["txPowerMax"] = RealMeshSettings::MAX_TX_POWER;
    doc["region"] = regionName(settings.region());                   // after restart
    doc["activeRegion"] = regionName(settings.activeRegion());       // in use now
    doc["regionMaxTxPower"] = regionInfo(settings.activeRegion()).maxTxPowerDbm;
    doc["dutyPercent"] = regionInfo(settings.activeRegion()).dutyPercent;
    JsonArray regions = doc["regions"].to<JsonArray>();
    for (uint8_t r = 0; r < REGION_COUNT; r++) regions.add(regionName(r));
    doc["radioProfile"] = radioProfileName(settings.radioProfile());          // after restart
    doc["activeRadioProfile"] = radioProfileName(settings.activeRadioProfile()); // in use now
    JsonArray profiles = doc["profiles"].to<JsonArray>();
    for (uint8_t p = 0; p < RADIO_PROFILE_COUNT; p++) {
        profiles.add(radioProfileName(p));
    }
    // The phone asking has already paired, so it may see and change the PIN
    doc["blePin"] = settings.blePin();
    doc["pairedPhones"] = pairedPhoneCount();
    doc["encryptDirect"] = settings.encryptDirect();
    doc["powerSave"] = settings.powerSave();
    doc["powerSaveActive"] = meshNode->powerSaveActive();
    doc["sharePosition"] = settings.sharePosition();
    doc["hasPosition"] = settings.hasPosition();
    doc["keyFingerprint"] = meshNode->keyFingerprint();
    doc["knownKeys"] = meshNode->knownKeyCount();
    String result;
    serializeJson(doc, result);
    return createResponse(true, result);
}

String RealMeshAPI::applySettings(const JsonDocument& doc) {
    // {"command":"setSettings", "txPower":14, "role":"backbone" (or the
    //  older "stationary":true),
    //  "radioProfile":"medium", "region":"EU_868"}: any subset. Power and
    // role apply now; the radio profile and region at the next restart.
    if (!meshNode) {
        return createResponse(false, "", "Node not initialized");
    }
    RealMeshSettings& settings = RealMeshSettings::instance();
    
    if (doc["txPower"].is<int>()) {
        int power = doc["txPower"].as<int>();
        // Range-check before narrowing, so 300 can't wrap into the allowed range
        if (power < -128 || power > 127 || !meshNode->setTxPower((int8_t)power)) {
            return createResponse(false, "", "txPower must be " + String(RealMeshSettings::MIN_TX_POWER) +
                                  "-" + String(RealMeshSettings::MAX_TX_POWER) + " dBm");
        }
    }
    if (doc["stationary"].is<bool>()) {
        meshNode->setStationary(doc["stationary"].as<bool>());
    }
    if (doc["role"].is<const char*>()) {
        String role = doc["role"].as<const char*>();
        if (role != "backbone" && role != "client") {
            return createResponse(false, "", "role must be backbone or client");
        }
        meshNode->setStationary(role == "backbone");
    }
    if (doc["radioProfile"].is<const char*>()) {
        String wanted = doc["radioProfile"].as<const char*>();
        int found = -1;
        for (uint8_t p = 0; p < RADIO_PROFILE_COUNT; p++) {
            if (wanted == radioProfileName(p)) found = p;
        }
        if (found < 0 || !settings.setRadioProfile((uint8_t)found)) {
            return createResponse(false, "", "Unknown radio profile: " + wanted);
        }
    }
    
    if (doc["region"].is<const char*>()) {
        String wanted = doc["region"].as<const char*>();
        int found = regionFromName(wanted.c_str());
        if (found < 0 || !settings.setRegion((uint8_t)found)) {
            return createResponse(false, "", "Unknown region: " + wanted);
        }
    }
    if (doc["encryptDirect"].is<bool>()) {
        settings.setEncryptDirect(doc["encryptDirect"].as<bool>());
    }
    if (doc["powerSave"].is<bool>()) {
        settings.setPowerSave(doc["powerSave"].as<bool>());   // main loop applies it
    }
    if (doc["sharePosition"].is<bool>()) {
        bool share = doc["sharePosition"].as<bool>();
        bool changed = share != settings.sharePosition();
        settings.setSharePosition(share);
        // Let the nodes nearby see it now rather than at the next announce
        if (changed && share && settings.hasPosition()) meshNode->announceNow();
    }
    if (!doc["blePin"].isNull()) {
        uint32_t pin = doc["blePin"].as<uint32_t>();
        if (!isValidBlePin(pin)) {
            return createResponse(false, "", "blePin must have 6 digits and not start with 0");
        }
        settings.setBlePin(pin);
        // New pairings use it at once; phones already paired keep working
        uint32_t passkey = pin;
        esp_ble_gap_set_security_param(ESP_BLE_SM_SET_STATIC_PASSKEY, &passkey, sizeof(passkey));
    }
    
    JsonDocument out;
    out["blePin"] = settings.blePin();
    out["txPower"] = settings.txPower();
    out["stationary"] = meshNode->isStationary();
    out["role"] = meshNode->roleName();
    out["encryptDirect"] = settings.encryptDirect();
    out["powerSave"] = settings.powerSave();
    out["powerSaveActive"] = meshNode->powerSaveActive();
    out["sharePosition"] = settings.sharePosition();
    out["radioProfile"] = radioProfileName(settings.radioProfile());
    out["region"] = regionName(settings.region());
    out["rebootRequired"] = settings.radioProfile() != settings.activeRadioProfile() ||
                            settings.region() != settings.activeRegion();
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::scheduleReboot() {
    // Give the answer a moment to reach the phone first
    rebootAtMs = millis() + 1500;
    if (rebootAtMs == 0) rebootAtMs = 1;
    return createResponse(true, "{\"rebooting\":true}");
}

int RealMeshAPI::pairedPhoneCount() {
    if (!bleEnabled) return 0;
    return esp_ble_get_bond_device_num();
}

int RealMeshAPI::forgetPhones() {
    if (!bleEnabled) return 0;
    int count = esp_ble_get_bond_device_num();
    if (count <= 0) return 0;
    std::vector<esp_ble_bond_dev_t> list(count);
    esp_ble_get_bond_device_list(&count, list.data());
    for (int i = 0; i < count; i++) {
        esp_ble_remove_bond_device(list[i].bd_addr);
    }
    Serial.printf("Forgot %d paired phone(s)\n", count);
    return count;
}

String RealMeshAPI::forgetPhonesCommand() {
    // The phone asking is one of them, so the answer goes out first and the
    // bonds are removed right after; that phone then pairs again next time.
    int count = pairedPhoneCount();
    JsonDocument data;
    data["forgotten"] = count;
    String out;
    serializeJson(data, out);
    forgetPhonesAtMs = millis() + 1500;
    if (forgetPhonesAtMs == 0) forgetPhonesAtMs = 1;
    return createResponse(true, out);
}

void RealMeshAPI::addRangeStats(JsonDocument& doc) {
    const RangeTestStats& st = rangeTest.stats();
    doc["sent"] = st.sent;
    doc["answered"] = st.answered;
    doc["count"] = rangeTest.count();
    doc["lossPercent"] = st.lossPercent();
    if (st.answered) {
        doc["avgRssi"] = st.avgRssi();
        doc["minRssi"] = st.minRssi;
        doc["maxRssi"] = st.maxRssi;
        doc["avgSnr"] = st.avgSnr();
    }
}

void RealMeshAPI::runRangeTest() {
    if (!meshNode || !rangeTest.due(millis())) return;
    uint32_t id = meshNode->sendTrace(rangeTest.target());
    uint16_t n = rangeTest.probeStarted(id, millis());
    if (!id) {
        Serial.printf("Range probe %u not sent: %s\n", n, meshNode->getLastSendError().c_str());
        if (rangeTest.finished()) finishRangeTest(false);
    }
}

void RealMeshAPI::finishRangeTest(bool stopped) {
    JsonDocument doc;
    doc["type"] = "rangeTest";
    doc["target"] = rangeTest.target();
    doc["stopped"] = stopped;
    addRangeStats(doc);
    const RangeTestStats& st = rangeTest.stats();
    Serial.printf("Range test to %s %s: %u answered of %u (%u%% lost)",
                  rangeTest.target().c_str(), stopped ? "stopped" : "done",
                  st.answered, st.sent, st.lossPercent());
    if (st.answered) Serial.printf(", RSSI %d..%d dBm, SNR %.1f dB avg", st.minRssi, st.maxRssi, st.avgSnr());
    Serial.println();
    rangeTest.stop();
    recordEvent(doc);
}

String RealMeshAPI::startRangeTest(const String& target, uint16_t count, uint32_t intervalSec) {
    if (!meshNode) return "Node not initialized";
    int at = target.indexOf('@');
    if (at <= 0 || at == (int)target.length() - 1 || target == meshNode->getOwnAddress().getFullAddress()) {
        return "Give the address of another node, like deki@zemun";
    }
    if (rangeTest.active()) finishRangeTest(true);
    rangeTest.start(target, count, intervalSec * 1000, millis());
    return "";
}

String RealMeshAPI::stopRangeTest() {
    if (!rangeTest.active()) return "No range test running";
    finishRangeTest(true);
    return "";
}

String RealMeshAPI::rangeTestCommand(const JsonDocument& doc) {
    if (doc["stop"] == true) {
        String error = stopRangeTest();
        if (!error.isEmpty()) return createResponse(false, "", error);
        return createResponse(true, "{\"stopped\":true}");
    }
    if (doc["target"].isNull()) {
        // No target: report the test that runs (if any)
        JsonDocument out;
        out["active"] = rangeTest.active();
        if (rangeTest.active()) {
            out["target"] = rangeTest.target();
            out["interval"] = rangeTest.intervalMs() / 1000;
            addRangeStats(out);
        }
        String result;
        serializeJson(out, result);
        return createResponse(true, result);
    }
    String target = doc["target"] | "";
    uint16_t count = doc["count"] | 20;
    uint32_t interval = doc["interval"] | 30;
    String error = startRangeTest(target, count, interval);
    if (!error.isEmpty()) return createResponse(false, "", error);
    JsonDocument out;
    out["active"] = true;
    out["target"] = target;
    out["count"] = rangeTest.count();
    out["interval"] = rangeTest.intervalMs() / 1000;
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::channelsCommand(const String& command, const JsonDocument& doc) {
    // {"command":"channels"}: the list with keys (the phone is paired)
    // {"command":"addChannel","name":"porodica","key":"<22 chars>"} joins;
    //   without "key" a new channel with a random key is made
    // {"command":"removeChannel","name":"porodica"}
    if (!meshNode) {
        return createResponse(false, "", "Node not initialized");
    }
    String name = doc["name"].is<const char*>() ? String(doc["name"].as<const char*>()) : String("");
    if (name.startsWith("#")) name = name.substring(1);
    if (command == "addChannel") {
        if (!RealMeshChannels::isValidName(name)) {
            return createResponse(false, "", "Channel name: 2-16 lowercase letters, digits, _ or -");
        }
        uint8_t key[RealMeshChannels::KEY_SIZE];
        bool haveKey = false;
        if (doc["key"].is<const char*>()) {
            if (!RealMeshChannels::keyFromText(doc["key"].as<const char*>(), key)) {
                return createResponse(false, "", "Channel key must be 22 characters (base64)");
            }
            haveKey = true;
        }
        if (!meshNode->addChannel(name, haveKey ? key : nullptr)) {
            return createResponse(false, "", "No room for more channels (max " +
                                  String(RealMeshChannels::MAX_CHANNELS) + ")");
        }
    } else if (command == "removeChannel") {
        if (!meshNode->removeChannel(name)) {
            return createResponse(false, "", "Unknown channel: " + name);
        }
    }
    JsonDocument out;
    JsonArray list = out["channels"].to<JsonArray>();
    const RealMeshChannels& channels = meshNode->channelList();
    for (size_t i = 0; i < channels.count(); i++) {
        JsonObject c = list.add<JsonObject>();
        c["name"] = channels.at(i).name;
        c["key"] = RealMeshChannels::keyToText(channels.at(i).key);
    }
    out["max"] = RealMeshChannels::MAX_CHANNELS;
    out["maxLength"] = meshNode->maxMessageLength("#x");
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::adminCommand(const String& command, const JsonDocument& doc) {
    // {"command":"admins"}: who may administer this node
    // {"command":"addAdmin","address":"ana@beograd"} / removeAdmin
    // {"command":"admin","to":"toranj@zemun","cmd":"status"}: sends a
    //   command to another node; the answer comes as an "adminReply" event
    if (!meshNode) {
        return createResponse(false, "", "Node not initialized");
    }
    if (command == "admin") {
        String to = doc["to"].is<const char*>() ? String(doc["to"].as<const char*>()) : String("");
        String cmd = doc["cmd"].is<const char*>() ? String(doc["cmd"].as<const char*>()) : String("");
        uint16_t tag = meshNode->sendAdminCommand(to, cmd);
        if (!tag) {
            return createResponse(false, "", meshNode->getLastSendError());
        }
        JsonDocument out;
        out["tag"] = tag;
        out["to"] = to;
        String result;
        serializeJson(out, result);
        return createResponse(true, result);
    }
    String address = doc["address"].is<const char*>() ? String(doc["address"].as<const char*>()) : String("");
    if (command == "addAdmin" && !meshNode->addAdmin(address)) {
        return createResponse(false, "", "Use name@subdomain; at most " + String(RealMeshAdminList::MAX_ADMINS) + " admins");
    }
    if (command == "removeAdmin" && !meshNode->removeAdmin(address)) {
        return createResponse(false, "", "Not on the list: " + address);
    }
    JsonDocument out;
    JsonArray list = out["admins"].to<JsonArray>();
    const RealMeshAdminList& admins = meshNode->adminList();
    for (size_t i = 0; i < admins.count(); i++) list.add(admins.at(i));
    out["max"] = RealMeshAdminList::MAX_ADMINS;
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::blockCommand(const String& command, const JsonDocument& doc) {
    // {"command":"blocked"}: nodes whose messages are hidden
    // {"command":"block","address":"x@y"} / unblock
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    String address = doc["address"].is<const char*>() ? String(doc["address"].as<const char*>()) : String("");
    if (command == "block" && !meshNode->block(address)) {
        return createResponse(false, "", "Use name@subdomain; at most " + String(RealMeshBlockList::MAX_BLOCKED) + " blocked");
    }
    if (command == "unblock" && !meshNode->unblock(address)) {
        return createResponse(false, "", "Not blocked: " + address);
    }
    JsonDocument out;
    JsonArray list = out["blocked"].to<JsonArray>();
    const RealMeshBlockList& blocked = meshNode->blockList();
    for (size_t i = 0; i < blocked.count(); i++) list.add(blocked.at(i));
    out["max"] = RealMeshBlockList::MAX_BLOCKED;
    out["hidden"] = meshNode->hiddenCount();
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::probeCommand() {
    // {"command":"probe"}: ask the neighbours how well they hear us. The
    // answers come later as a "probe" event in the mailbox.
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    if (meshNode->probeRunning()) return createResponse(false, "", "Already asking; wait for the answers");
    if (!meshNode->probeNeighbours()) return createResponse(false, "", "Asked less than a minute ago; try again later");
    JsonDocument out;
    out["started"] = true;
    out["seconds"] = (meshNode->probeWindowMs() + 999) / 1000;   // longest it can take
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::routesCommand(const String& command, const JsonDocument& doc) {
    // {"command":"routes"}: static routes, used when no route was learned
    // {"command":"setRoute","pattern":"*" | "@sub" | "node@sub","via":"node@sub"}
    // {"command":"removeRoute","pattern":"..."}
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    String pattern = doc["pattern"].is<const char*>() ? String(doc["pattern"].as<const char*>()) : String("");
    String via = doc["via"].is<const char*>() ? String(doc["via"].as<const char*>()) : String("");
    if (command == "setRoute" && !meshNode->addStaticRoute(pattern, via)) {
        return createResponse(false, "", "Use *, @subdomain or name@subdomain, and a neighbour's name@subdomain; at most " +
                              String(RealMeshStaticRoutes::MAX_ROUTES) + " routes");
    }
    if (command == "removeRoute" && !meshNode->removeStaticRoute(pattern)) {
        return createResponse(false, "", "No route for " + pattern);
    }
    JsonDocument out;
    JsonArray list = out["routes"].to<JsonArray>();
    for (const auto& r : meshNode->staticRouteList().routes()) {
        JsonObject o = list.add<JsonObject>();
        o["pattern"] = r.pattern;
        o["via"] = r.via;
    }
    out["max"] = RealMeshStaticRoutes::MAX_ROUTES;
    out["used"] = meshNode->getNetworkStats().staticRouted;
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::prioritiesCommand(const String& command, const JsonDocument& doc) {
    // {"command":"priorities"}: this node's per-type priorities and their limits
    // {"command":"setPriorities","public":64,"channel":64,"direct":128,"announce":32,"globalCap":128}
    //   any subset; {"command":"setPriorities","reset":true} restores the defaults
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    if (command == "setPriorities") {
        RealMeshPriorities p = (doc["reset"] | false) ? RealMeshPriorities() : meshNode->priorities();
        auto take = [&](const char* key, uint8_t& field, int lo, int hi) -> bool {
            if (!doc[key].is<int>()) return true;
            int v = doc[key].as<int>();
            if (v < lo || v > hi) return false;
            field = (uint8_t)v;
            return true;
        };
        const int lo = RealMeshPriorities::TYPE_MIN, hi = RealMeshPriorities::TYPE_MAX;
        if (!take("public", p.publicMsg, lo, hi) || !take("channel", p.channel, lo, hi) ||
            !take("direct", p.direct, RealMeshPriorities::DIRECT_MIN, hi) || !take("announce", p.announce, lo, hi) ||
            !take("globalCap", p.globalCap, RealMeshPriorities::CAP_MIN, RealMeshPriorities::CAP_MAX)) {
            return createResponse(false, "", "Priorities are " + String(lo) + "-" + String(hi) + " (direct from " +
                                  String(RealMeshPriorities::DIRECT_MIN) + "), the global cap " +
                                  String(RealMeshPriorities::CAP_MIN) + "-" + String(RealMeshPriorities::CAP_MAX));
        }
        meshNode->setPriorities(p);
    }
    const RealMeshPriorities& p = meshNode->priorities();
    JsonDocument out;
    out["public"] = p.publicMsg;
    out["channel"] = p.channel;
    out["direct"] = p.direct;
    out["announce"] = p.announce;
    out["globalCap"] = p.globalCap;
    out["default"] = p.isDefault();
    out["important"] = PRIORITY_IMPORTANT;
    out["min"] = RealMeshPriorities::TYPE_MIN;
    out["max"] = RealMeshPriorities::TYPE_MAX;
    out["directMin"] = RealMeshPriorities::DIRECT_MIN;
    out["capMin"] = RealMeshPriorities::CAP_MIN;
    out["capMax"] = RealMeshPriorities::CAP_MAX;
    out["capped"] = meshNode->getNetworkStats().prioritiesCapped;
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::quickCommand(const String& command, const JsonDocument& doc) {
    // {"command":"quickMessages"}: the texts the node's button sends
    // {"command":"setQuickMessages","texts":["OK","Stizem"]} (1-8 texts, 60 bytes each),
    //   or {"command":"setQuickMessages","reset":true} for the defaults
    // {"command":"sendQuick","index":0,"to":"ana@beograd"}: sends one as the button
    //   would; leave out "to" for the public channel
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    if (command == "setQuickMessages") {
        RealMeshQuickMessages q;
        if (!(doc["reset"] | false)) {
            if (!doc["texts"].is<JsonArrayConst>()) return createResponse(false, "", "texts must be a list");
            std::vector<String> list;
            for (JsonVariantConst v : doc["texts"].as<JsonArrayConst>()) {
                if (!v.is<const char*>()) return createResponse(false, "", "Every text must be a string");
                list.push_back(String(v.as<const char*>()));
            }
            String error;
            if (!q.setAll(list, error)) return createResponse(false, "", error);
        }
        meshNode->setQuickMessages(q);
    } else if (command == "sendQuick") {
        const RealMeshQuickMessages& q = meshNode->quickMessages();
        if (!doc["index"].is<int>() || doc["index"].as<int>() < 0 || doc["index"].as<int>() >= (int)q.size()) {
            return createResponse(false, "", "index must be 0-" + String((int)q.size() - 1));
        }
        int index = doc["index"].as<int>();
        String text = q.texts[index];
        String to = doc["to"] | "";
        uint32_t id = meshNode->sendQuick(text, to);
        if (!id) return createResponse(false, "", meshNode->getLastSendError());
        notifyQuickSent(id, index, text, to, false);
        JsonDocument out;
        out["id"] = id;
        out["index"] = index;
        out["text"] = text;
        out["to"] = to;
        String result;
        serializeJson(out, result);
        return createResponse(true, result);
    }
    const RealMeshQuickMessages& q = meshNode->quickMessages();
    JsonDocument out;
    JsonArray texts = out["texts"].to<JsonArray>();
    for (const String& t : q.texts) texts.add(t);
    out["default"] = q.isDefault();
    out["max"] = (int)RealMeshQuickMessages::MAX_TEXTS;
    out["maxBytes"] = (int)RealMeshQuickMessages::MAX_BYTES;
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

void RealMeshAPI::notifyQuickSent(uint32_t messageId, int index, const String& text, const String& to, bool fromButton) {
    // A quick message left this node: the app shows it in the conversation
    JsonDocument doc;
    doc["type"] = "quickSent";
    doc["id"] = messageId;
    doc["index"] = index;
    doc["text"] = text;
    doc["to"] = to;            // "" = public channel
    doc["button"] = fromButton;
    doc["timestamp"] = millis() / 1000;
    recordEvent(doc);
}

static void waypointToJson(const RealMeshWaypoint& w, JsonObject o) {
    o["id"] = w.id;
    o["author"] = w.author;
    o["lat"] = w.lat / 1e7;
    o["lon"] = w.lon / 1e7;
    o["name"] = w.name;
    o["note"] = w.note;
    o["icon"] = String(w.icon);
    o["expires"] = w.expires;   // unix seconds, 0 = no end
    o["to"] = w.to;              // "" = svet, "#channel", or an address
    o["ageSec"] = (millis() - w.heardAtMs) / 1000;
}

// Degrees as a number ("45.2671234" in JSON) to degrees * 10^7, rounded
static bool degreesE7(JsonVariantConst v, double limit, int32_t& out) {
    if (!v.is<double>() && !v.is<long>()) return false;
    double d = v.as<double>();
    if (!(d >= -limit && d <= limit)) return false;   // also false for NaN
    double scaled = d * 1e7;
    out = (int32_t)(scaled >= 0 ? scaled + 0.5 : scaled - 0.5);
    return true;
}

String RealMeshAPI::waypointCommand(const String& command, const JsonDocument& doc) {
    // {"command":"waypoints"}: every waypoint this node keeps
    // {"command":"sendWaypoint","lat":45.2671,"lon":19.8335,"name":"Kod mosta","note":"...",
    //  "icon":"f","expiresMin":120,"to":"#planina","id":12}: all but lat, lon and name optional;
    //  "to" defaults to svet, "id" of an own waypoint moves it, "expiresMin" needs the node's time
    // {"command":"deleteWaypoint","id":12}: deletes one of this node's own waypoints
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    if (command == "sendWaypoint") {
        RealMeshWaypoint w;
        if (!degreesE7(doc["lat"], 90.0, w.lat)) return createResponse(false, "", "lat must be a number from -90 to 90");
        if (!degreesE7(doc["lon"], 180.0, w.lon)) return createResponse(false, "", "lon must be a number from -180 to 180");
        w.name = doc["name"] | "";
        w.note = doc["note"] | "";
        String icon = doc["icon"] | "-";
        if (icon.length() != 1) return createResponse(false, "", "Icon must be a letter a-z");
        w.icon = icon[0];
        w.to = doc["to"] | "";
        if (doc["id"].is<int>()) {
            int id = doc["id"].as<int>();
            if (id < 1 || id > 65535) return createResponse(false, "", "id must be 1-65535");
            w.id = (uint16_t)id;
        }
        if (doc["expiresMin"].is<long>()) {
            long minutes = doc["expiresMin"].as<long>();
            if (minutes < 1 || minutes > 525600L) return createResponse(false, "", "expiresMin must be 1-525600");
            uint32_t now = meshNode->clock().now(millis());
            if (!now) return createResponse(false, "", "The node doesn't know the time: connect the app or set it");
            w.expires = now + (uint32_t)minutes * 60UL;
        }
        uint32_t id = meshNode->sendWaypoint(w);
        if (!id) return createResponse(false, "", meshNode->getLastSendError());
        const RealMeshWaypoint* kept = meshNode->waypoints().get(meshNode->getOwnAddress().getFullAddress(), w.id);
        JsonDocument out;
        out["messageId"] = id;
        if (kept) waypointToJson(*kept, out["waypoint"].to<JsonObject>());
        String result;
        serializeJson(out, result);
        return createResponse(true, result);
    }
    if (command == "deleteWaypoint") {
        if (!doc["id"].is<int>()) return createResponse(false, "", "id is needed");
        int id = doc["id"].as<int>();
        if (id < 1 || id > 65535) return createResponse(false, "", "id must be 1-65535");
        uint32_t sent = meshNode->deleteWaypoint((uint16_t)id);
        if (!sent) return createResponse(false, "", meshNode->getLastSendError());
        JsonDocument out;
        out["messageId"] = sent;
        out["id"] = id;
        String result;
        serializeJson(out, result);
        return createResponse(true, result);
    }
    JsonDocument out;
    JsonArray list = out["waypoints"].to<JsonArray>();
    for (const auto& p : meshNode->waypoints().all()) waypointToJson(p, list.add<JsonObject>());
    out["max"] = (int)RealMeshWaypointStore::MAX_POINTS;
    out["maxOwn"] = (int)RealMeshWaypointStore::MAX_PER_AUTHOR;
    out["maxName"] = (int)RealMeshWaypointText::MAX_NAME;
    out["maxNote"] = (int)RealMeshWaypointText::MAX_NOTE;
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

static void neighboursToJson(const RealMeshNeighbourInfo::Answer& a, JsonObject o) {
    o["backbone"] = a.backbone;
    JsonArray list = o["neighbours"].to<JsonArray>();
    for (const auto& e : a.entries) {
        JsonObject n = list.add<JsonObject>();
        n["address"] = e.address;
        n["snr"] = e.snrTenths / 10.0;
        n["rssi"] = e.rssi;
        n["ageMin"] = e.ageMin;
    }
}

String RealMeshAPI::neighbourInfoCommand(const String& command, const JsonDocument& doc) {
    // {"command":"askNeighbours","address":"mika@test"}: the answer comes as event "neighbours"
    // {"command":"neighbourInfo"}: what this node would answer; {"command":"neighbourInfo","on":false}
    //   stops answering such questions (kept across restarts)
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    if (command == "askNeighbours") {
        String address = doc["address"] | "";
        uint32_t id = meshNode->askNeighbours(address);
        if (!id) return createResponse(false, "", meshNode->getLastSendError());
        JsonDocument out;
        out["messageId"] = id;
        out["address"] = address;
        String result;
        serializeJson(out, result);
        return createResponse(true, result);
    }
    if (doc["on"].is<bool>()) meshNode->setNeighbourInfoEnabled(doc["on"].as<bool>());
    JsonDocument out;
    neighboursToJson(meshNode->ownNeighbours(), out.to<JsonObject>());
    out["on"] = meshNode->neighbourInfoEnabled();
    out["answered"] = meshNode->neighbourInfoStats().answered;
    out["refused"] = meshNode->neighbourInfoStats().refused;
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::packetLogCommand(const JsonDocument& doc) {
    // {"command":"packetLog"}: the newest 10 entries
    // {"command":"packetLog","since":41,"limit":20}: entries after seq 41, oldest first (at most 20)
    // {"command":"packetLog","on":false} / {"clear":true}: stop keeping entries / empty the ring
    if (!meshNode || !meshNode->packetLog()) return createResponse(false, "", "Node not initialized");
    RealMeshPacketLog& log = *meshNode->packetLog();
    if (doc["on"].is<bool>()) log.enabled = doc["on"].as<bool>();
    if (doc["clear"] | false) log.clear();
    int limit = doc["limit"] | 10;
    if (limit < 1) limit = 1;
    if (limit > (int)RealMeshPacketLog::MAX_FETCH) limit = RealMeshPacketLog::MAX_FETCH;
    bool incremental = doc["since"].is<uint32_t>() || doc["since"].is<int>();
    uint32_t since = incremental ? (uint32_t)(doc["since"].as<long>() < 0 ? 0 : doc["since"].as<long>()) : 0;
    std::vector<PacketLogEntry> entries = incremental ? log.since(since, limit) : log.last(limit);
    uint32_t now = millis();
    JsonDocument out;
    JsonArray list = out["entries"].to<JsonArray>();
    for (const PacketLogEntry& e : entries) {
        JsonObject o = list.add<JsonObject>();
        o["seq"] = e.seq;
        o["ageMs"] = now - e.ms;
        o["dir"] = String(e.dir);
        o["type"] = RealMeshPacketLog::typeName(e.type);
        o["typeCode"] = e.type;
        o["id"] = e.messageId;
        o["part"] = e.part;
        o["hops"] = e.hops;
        o["maxHops"] = e.maxHops;
        o["len"] = e.length;
        o["prio"] = e.priority;
        o["from"] = e.from;
        o["to"] = e.to;
        if (e.dir == 'R' || (e.dir == 'D' && e.rssi != 0)) {
            o["rssi"] = e.rssi;
            o["snr"] = roundf(e.snr * 10) / 10.0f;
        }
        if (e.dir == 'D') o["reason"] = RealMeshPacketLog::reasonName(e.reason);
    }
    out["lastSeq"] = log.lastSeq();
    out["oldestSeq"] = log.oldestSeq();
    if (incremental) {
        out["lost"] = log.lostSince(since);
        out["more"] = !entries.empty() && entries.back().seq < log.lastSeq();
    }
    out["on"] = log.enabled;
    out["capacity"] = RealMeshPacketLog::CAPACITY;
    out["received"] = log.received();
    out["sent"] = log.sent();
    out["dropped"] = log.dropped();
    JsonObject drops = out["drops"].to<JsonObject>();
    for (uint8_t r = 1; r < RealMeshPacketLog::REASON_COUNT; r++) {
        drops[RealMeshPacketLog::reasonName(r)] = log.dropped((RealMeshPacketLog::Reason)r);
    }
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

void RealMeshAPI::notifyWaypoint(const RealMeshWaypoint& w, bool deleted) {
    JsonDocument doc;
    waypointToJson(w, doc.to<JsonObject>());
    doc["type"] = "waypoint";
    doc["deleted"] = deleted;
    doc["timestamp"] = millis() / 1000;
    recordEvent(doc);
}

void RealMeshAPI::notifyNeighbourInfo(const String& from, const RealMeshNeighbourInfo::Answer& answer) {
    JsonDocument doc;
    neighboursToJson(answer, doc.to<JsonObject>());
    doc["type"] = "neighbours";
    doc["from"] = from;
    doc["timestamp"] = millis() / 1000;
    recordEvent(doc);
}

String RealMeshAPI::filterCommand(const String& command, const JsonDocument& doc) {
    // {"command":"filter"}: the backbone filter and what it kept so far
    // {"command":"setFilter","public":true,"channels":false,"traces":false,"announces":true,
    //  "block":"ana@beograd","unblock":"@spam"} any subset; {"clear":true} removes it all
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    if (command == "setFilter") {
        RealMeshBackboneFilter f = (doc["clear"] | false) ? RealMeshBackboneFilter() : meshNode->backboneFilter();
        if (doc["public"].is<bool>()) f.dropPublic = doc["public"].as<bool>();
        if (doc["channels"].is<bool>()) f.dropChannels = doc["channels"].as<bool>();
        if (doc["traces"].is<bool>()) f.dropTraces = doc["traces"].as<bool>();
        if (doc["announces"].is<bool>()) f.dropAnnounces = doc["announces"].as<bool>();
        if (doc["unblock"].is<const char*>()) f.unblock(String(doc["unblock"].as<const char*>()));
        if (doc["block"].is<const char*>() && !f.block(String(doc["block"].as<const char*>()))) {
            return createResponse(false, "", "Use name@subdomain or @subdomain, not already listed, at most " +
                                  String((unsigned)RealMeshBackboneFilter::MAX_SENDERS));
        }
        meshNode->setBackboneFilter(f);
    }
    const RealMeshBackboneFilter& f = meshNode->backboneFilter();
    JsonDocument out;
    out["public"] = f.dropPublic;
    out["channels"] = f.dropChannels;
    out["traces"] = f.dropTraces;
    out["announces"] = f.dropAnnounces;
    JsonArray list = out["blocked"].to<JsonArray>();
    for (const auto& s : f.senders()) list.add(s);
    out["max"] = RealMeshBackboneFilter::MAX_SENDERS;
    out["active"] = meshNode->isBackbone();
    NetworkStats stats = meshNode->getNetworkStats();
    out["keptSenders"] = stats.filteredSenders;
    out["keptTypes"] = stats.filteredTypes;
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::boardCommand(const String& command, const JsonDocument& doc) {
    // {"command":"board","offset":0}: settings and posts, newest first, a few per answer
    // {"command":"setBoard","enabled":true,"language":"sr","maxAgeDays":14,
    //  "delete":3,"clear":true} any subset; answers like "board" at offset 0
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    if (command == "setBoard") {
        if (doc["language"].is<const char*>()) {
            String l = doc["language"].as<const char*>();
            if (l != "sr" && l != "en") return createResponse(false, "", "Language is sr or en");
            meshNode->setBoardLanguage(l == "en" ? RealMeshBbs::ENGLISH : RealMeshBbs::SERBIAN);
        }
        if (doc["maxAgeDays"].is<int>()) {
            int d = doc["maxAgeDays"].as<int>();
            if (d < 0 || d > 255) return createResponse(false, "", "Days are 0 (forever) to 255");
            meshNode->setBoardMaxAgeDays((uint8_t)d);
        }
        if (doc["delete"].is<int>() && !meshNode->removeBoardPost((uint16_t)doc["delete"].as<int>())) {
            return createResponse(false, "", "No such post");
        }
        if (doc["clear"] | false) meshNode->clearBoard();
        if (doc["enabled"].is<bool>()) meshNode->setBoardEnabled(doc["enabled"].as<bool>());
    }
    const RealMeshBbs& b = meshNode->board();
    size_t offset = command == "board" ? (size_t)(doc["offset"] | 0) : 0;
    JsonDocument out;
    out["enabled"] = b.enabled;
    out["language"] = b.language == RealMeshBbs::ENGLISH ? "en" : "sr";
    out["maxAgeDays"] = b.maxAgeDays;
    out["answered"] = b.answered;
    out["refused"] = b.refused;
    out["max"] = RealMeshBbs::MAX_POSTS;
    out["count"] = b.posts().size();
    out["offset"] = offset;
    JsonArray posts = out["posts"].to<JsonArray>();
    const size_t pageSize = 3;   // up to 200-byte texts: keep each answer small
    uint32_t now = millis();
    const auto& all = b.posts();
    for (size_t i = offset; i < all.size() && i < offset + pageSize; i++) {
        const RealMeshBbs::Post& p = all[all.size() - 1 - i];   // newest first
        JsonObject o = posts.add<JsonObject>();
        o["id"] = p.id;
        o["author"] = p.author;
        if (p.topic.length()) o["topic"] = p.topic;
        o["text"] = p.text;
        o["age"] = b.ageMinutes(p, now);
    }
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::archiveCommand(const String& command, const JsonDocument& doc) {
    // {"command":"archive","offset":0,"find":"voda","from":"ana"}: settings,
    // counters and matching messages, newest first, a few per answer
    // {"command":"setArchive","enabled":true,"scope":"sub|all","language":"sr|en",
    //  "clear":true} any subset; answers like "archive" at offset 0
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    if (command == "setArchive") {
        if (doc["scope"].is<const char*>()) {
            String sc = doc["scope"].as<const char*>();
            if (sc != "sub" && sc != "all") return createResponse(false, "", "Scope is sub or all");
            meshNode->setArchiveScope(sc == "all" ? RealMeshArchive::EVERYTHING : RealMeshArchive::OWN_SUBDOMAIN);
        }
        if (doc["language"].is<const char*>()) {
            String l = doc["language"].as<const char*>();
            if (l != "sr" && l != "en") return createResponse(false, "", "Language is sr or en");
            meshNode->setArchiveLanguage(l == "en" ? RealMeshBbs::ENGLISH : RealMeshBbs::SERBIAN);
        }
        if (doc["clear"] | false) meshNode->clearArchive();
        if (doc["enabled"].is<bool>()) meshNode->setArchiveEnabled(doc["enabled"].as<bool>());
    }
    RealMeshArchive& a = meshNode->archive();
    size_t offset = command == "archive" ? (size_t)(doc["offset"] | 0) : 0;
    RealMeshArchive::Query q;
    if (command == "archive") {
        if (doc["find"].is<const char*>()) q.words = RealMeshBbs::lower(String(doc["find"].as<const char*>()));
        if (doc["from"].is<const char*>()) {
            q.author = String(doc["from"].as<const char*>());
            q.author.trim();
            q.author.toLowerCase();
        }
        q.words.trim();
    }
    const size_t pageSize = 3;   // up to 400-byte texts: keep each answer small
    size_t total = 0;
    std::vector<RealMeshArchive::Entry> page = a.page(q, offset, pageSize, &total);
    uint32_t now = a.clock(millis());
    JsonDocument out;
    out["enabled"] = a.enabled;
    out["scope"] = a.scope == RealMeshArchive::EVERYTHING ? "all" : "sub";
    out["language"] = a.language == RealMeshBbs::ENGLISH ? "en" : "sr";
    out["count"] = a.count();
    out["bytes"] = (uint32_t)a.bytes();
    out["maxBytes"] = (uint32_t)a.maxBytes();
    out["recorded"] = a.recorded;
    out["skipped"] = a.skipped;
    out["answered"] = a.answered;
    out["refused"] = a.refused;
    out["errors"] = a.writeErrors;
    out["total"] = (uint32_t)total;
    out["window"] = (uint32_t)RealMeshArchive::MAX_WINDOW;
    out["offset"] = offset;
    JsonArray list = out["messages"].to<JsonArray>();
    for (const auto& e : page) {
        JsonObject o = list.add<JsonObject>();
        o["id"] = e.id;
        o["author"] = e.author;
        o["text"] = e.text;
        o["age"] = now > e.minute ? now - e.minute : 0;
        if (e.own) o["own"] = true;
        if (e.emergency) o["sos"] = true;
    }
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

String RealMeshAPI::mqttCommand(const String& command, const JsonDocument& doc) {
    // {"command":"mqtt"}: settings (passwords only as "set") and state
    // {"command":"setMqtt","enabled":true,"ssid":"...","wifiPass":"...",
    //   "host":"192.168.1.10","port":1883,"user":"...","pass":"...","prefix":"realmesh"}
    //   A password left out stays as it was.
    RealMeshMqtt& bridge = RealMeshMqtt::instance();
    if (command == "setMqtt") {
        MqttConfig cfg = bridge.config();
        if (doc["enabled"].is<bool>()) cfg.enabled = doc["enabled"].as<bool>();
        if (doc["ssid"].is<const char*>()) cfg.ssid = doc["ssid"].as<const char*>();
        if (doc["wifiPass"].is<const char*>()) cfg.wifiPass = doc["wifiPass"].as<const char*>();
        if (doc["host"].is<const char*>()) cfg.host = doc["host"].as<const char*>();
        if (doc["port"].is<int>()) {
            int port = doc["port"].as<int>();
            if (port < 1 || port > 65535) return createResponse(false, "", "port must be 1-65535");
            cfg.port = (uint16_t)port;
        }
        if (doc["user"].is<const char*>()) cfg.user = doc["user"].as<const char*>();
        if (doc["pass"].is<const char*>()) cfg.pass = doc["pass"].as<const char*>();
        if (doc["prefix"].is<const char*>()) cfg.prefix = doc["prefix"].as<const char*>();
        cfg.ssid.trim();
        cfg.host.trim();
        cfg.prefix.trim();
        if (!bridge.save(cfg)) {
            return createResponse(false, "", "Needs a Wi-Fi name and a server to turn on; the prefix can't hold # + / or spaces");
        }
    }
    const MqttConfig& cfg = bridge.config();
    JsonDocument out;
    out["enabled"] = cfg.enabled;
    out["ssid"] = cfg.ssid;
    out["wifiPassSet"] = !cfg.wifiPass.isEmpty();
    out["host"] = cfg.host;
    out["port"] = cfg.port;
    out["user"] = cfg.user;
    out["passSet"] = !cfg.pass.isEmpty();
    out["prefix"] = cfg.prefix;
    out["state"] = bridge.stateName();
    if (meshNode) {
        out["topic"] = RealMeshMqttTopics::base(cfg.prefix, meshNode->getOwnAddress().getFullAddress());
    }
    String result;
    serializeJson(out, result);
    return createResponse(true, result);
}

void RealMeshAPI::addTelemetry(JsonObject n, const NodeAddress& address, uint32_t now) {
    NodeTelemetry t;
    uint32_t heardMs = 0;
    if (!meshNode || !meshNode->getNodeTelemetry(address, t, heardMs)) return;
    putTelemetry(n, t);
    n["tAge"] = (now - heardMs) / 1000;   // seconds since the announce
}

void RealMeshAPI::putTelemetry(JsonObject n, const NodeTelemetry& t) {
    if (t.hasBattery()) {
        n["mv"] = t.millivolts;
        n["bat"] = t.batteryPercent;
    }
    if (t.hasTemperature()) n["temp"] = t.temperature();
    if (t.hasBbs()) n["bbs"] = true;   // hosts a bulletin board
    if (t.hasArchive()) n["archive"] = true;   // keeps an archive of the public channel
    if (t.hasTime()) n["stratum"] = t.timeStratum;   // knows the time (0.13.0)
    if (t.hasPosition()) {
        n["lat"] = t.latitude();
        n["lon"] = t.longitude();
    }
}

String RealMeshAPI::getMap(size_t offset) {
    // {"command":"map","offset":0}: this node, then every node whose announce
    // carried battery, temperature or a position, a few per answer
    if (!meshNode) {
        return createResponse(false, "", "Node not initialized");
    }
    JsonDocument doc;
    uint32_t now = millis();
    auto heard = meshNode->getHeardTelemetry();
    if (offset == 0) {
        JsonObject self = doc["self"].to<JsonObject>();
        self["address"] = meshNode->getOwnAddress().getFullAddress();
        self["backbone"] = meshNode->isStationary();
        putTelemetry(self, RealMeshNode::ownTelemetry());
        RealMeshSettings& settings = RealMeshSettings::instance();
        // The owner sees the stored position even when it is not shared
        if (settings.hasPosition()) {
            self["lat"] = settings.latitude();
            self["lon"] = settings.longitude();
        }
        self["shared"] = settings.sharePosition();
    }
    JsonArray nodes = doc["nodes"].to<JsonArray>();
    const size_t pageSize = 4;
    for (size_t i = offset; i < heard.size() && i < offset + pageSize; i++) {
        JsonObject n = nodes.add<JsonObject>();
        n["address"] = heard[i].address.getFullAddress();
        putTelemetry(n, heard[i].telemetry);
        n["tAge"] = (now - heard[i].heardMs) / 1000;
    }
    doc["count"] = heard.size();
    doc["offset"] = offset;
    String result;
    serializeJson(doc, result);
    return createResponse(true, result);
}

String RealMeshAPI::timeCommand(const String& command, const JsonDocument& doc) {
    // {"command":"setTime","unix":1767225600,"tz":60}: the phone's time
    // (seconds since 1970, UTC) and local offset in minutes, either may be left out
    // {"command":"time"}: {valid, unix, tz, source, stratum, ageMin, fromPhone,
    //  fromMesh, refused, answers, caughtUpMin}
    if (!meshNode) return createResponse(false, "", "Node not initialized");
    if (command == "setTime") {
        if (doc["tz"].is<int>() && !meshNode->setTimeZone(doc["tz"].as<int>())) {
            return createResponse(false, "", "Time zone is minutes from UTC, -840 to 840");
        }
        if (doc["unix"].is<uint32_t>() || doc["unix"].is<double>()) {
            double u = doc["unix"].as<double>();
            if (u < 0 || u > 4294967295.0 || !meshNode->setTime((uint32_t)u, RealMeshClock::PHONE)) {
                return createResponse(false, "", "Not a time between 2026 and 2100");
            }
        }
    }
    const RealMeshClock& c = meshNode->clock();
    uint32_t now = millis();
    JsonDocument out;
    out["valid"] = c.valid();
    out["unix"] = c.now(now);
    out["tz"] = c.tzMinutes;
    out["source"] = RealMeshClock::sourceName(c.source());
    if (c.valid()) {
        out["stratum"] = c.stratum(now);
        out["ageMin"] = c.ageSeconds(now) / 60;
    }
    out["fromPhone"] = c.fromPhone;
    out["fromMesh"] = c.fromMesh;
    out["refused"] = c.refused;
    out["answers"] = meshNode->timeAnswersSent();
    out["caughtUpMin"] = meshNode->caughtUpMinutes();
    String json;
    serializeJson(out, json);
    return createResponse(true, json);
}
