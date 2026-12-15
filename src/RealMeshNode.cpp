#include <math.h>
#include "RealMeshNode.h"
#include "RealMeshSettings.h"
#include "RealMeshBattery.h"
#include "RealMeshConfig.h"
#include <esp_random.h>
#include <soc/soc_caps.h>
#include <esp_system.h>
#include <nvs_flash.h>
#include <nvs.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <vector>
#include <algorithm>

// ============================================================================
// Node Identity and Management Implementation
// ============================================================================

// Storage keys
const char* RealMeshNode::STORAGE_NAMESPACE = "rm";
const char* RealMeshNode::KEY_NODE_ID = "node_id";
const char* RealMeshNode::KEY_SUBDOMAIN = "subdomain";
const char* RealMeshNode::KEY_UUID = "uuid";
const char* RealMeshNode::KEY_FIRST_BOOT = "first_boot";
const char* RealMeshNode::KEY_BOOT_COUNT = "boot_count";
const char* RealMeshNode::KEY_TOTAL_UPTIME = "total_uptime";

RealMeshNode::RealMeshNode() :
    radio(nullptr),
    router(nullptr),
    currentState(STATE_INITIALIZING),
    hasValidIdentity(false),
    lastDiscoveryBroadcast(0),
    discoveryStartTime(0),
    discoveryComplete(false),
    lastAnnounce(0),
    lastMaintenanceRun(0),
    nodeStartTime(0),
    autoAnnounce(true),
    verboseLogging(false),
    messageReceivedCallback(nullptr),
    networkEventCallback(nullptr),
    stateChangedCallback(nullptr),
    deliveryUpdateCallback(nullptr) {
    
    nodeStartTime = millis();
    nodeStats = {};
}

bool RealMeshNode::begin(const String& desiredNodeId, const String& desiredSubdomain) {
    Serial.println("[NODE] Starting RealMesh node...");
    
    // Initialize preferences
    if (!preferences.begin(STORAGE_NAMESPACE, false)) {
        Serial.println("[NODE] Failed to initialize storage");
        changeState(STATE_ERROR);
        return false;
    }
    
    // Update boot counter
    uint32_t bootCount = preferences.getUInt(KEY_BOOT_COUNT, 0) + 1;
    preferences.putUInt(KEY_BOOT_COUNT, bootCount);
    Serial.printf("[NODE] Boot count: %d\n", bootCount);
    
    // Set desired name if provided
    if (!desiredNodeId.isEmpty()) {
        this->desiredNodeId = desiredNodeId;
    }
    if (!desiredSubdomain.isEmpty()) {
        this->desiredSubdomain = desiredSubdomain;
    }
    
    // Load previously stored desired names if available
    nvs_handle_t nvs_handle;
    esp_err_t err = nvs_open(STORAGE_NAMESPACE, NVS_READONLY, &nvs_handle);
    if (err == ESP_OK) {
        size_t required_size = 0;
        
        // Load desired node ID
        err = nvs_get_str(nvs_handle, "desired_node", NULL, &required_size);
        if (err == ESP_OK && required_size > 0) {
            char* buffer = (char*)malloc(required_size);
            if (nvs_get_str(nvs_handle, "desired_node", buffer, &required_size) == ESP_OK) {
                if (this->desiredNodeId.isEmpty()) {
                    this->desiredNodeId = String(buffer);
                }
            }
            free(buffer);
        }
        
        // Load desired subdomain
        required_size = 0;
        err = nvs_get_str(nvs_handle, "desired_sub", NULL, &required_size);
        if (err == ESP_OK && required_size > 0) {
            char* buffer = (char*)malloc(required_size);
            if (nvs_get_str(nvs_handle, "desired_sub", buffer, &required_size) == ESP_OK) {
                if (this->desiredSubdomain.isEmpty()) {
                    this->desiredSubdomain = String(buffer);
                }
            }
            free(buffer);
        }
        
        nvs_close(nvs_handle);
    }
    
    // Try to load existing identity, create new if needed
    if (!loadStoredIdentity()) {
        Serial.println("[NODE] No stored identity found, creating new identity");
        if (!createNewIdentity()) {
            Serial.println("[NODE] Failed to create new identity");
            changeState(STATE_ERROR);
            return false;
        }
    }
    
    Serial.printf("[NODE] Node identity: %s (UUID: %s)\n", 
                 ownAddress.getFullAddress().c_str(),
                 ownAddress.uuid.toString().c_str());
    
    // Message IDs must not repeat after a reboot, or other nodes would take
    // our new messages for copies they have already seen
    RealMeshPacket::seedMessageIds(esp_random());
    
    // Initialize radio
    radio = new RealMeshRadio();
    if (!radio->begin()) {
        Serial.println("[NODE] Failed to initialize radio");
        changeState(STATE_ERROR);
        return false;
    }
    
    // Set radio callbacks
    radio->setOnMessageReceived([this](const MessagePacket& packet, int16_t rssi, float snr) {
        this->onRadioMessageReceived(packet, rssi, snr);
    });
    radio->setOnTransmitComplete([this](bool success, const String& error) {
        this->onRadioTransmitComplete(success, error);
    });
    
    // Initialize router
    router = new RealMeshRouter(ownAddress);
    router->setDutyCyclePercent(regionInfo(RealMeshSettings::instance().activeRegion()).dutyPercent);
    if (!router->begin()) {
        Serial.println("[NODE] Failed to initialize router");
        changeState(STATE_ERROR);
        return false;
    }
    
    // Set router callbacks
    router->setCallbacks(
        [this](const MessagePacket& packet) -> bool {
            return radio->sendPacket(packet);
        },
        [this](const MessagePacket& packet, int16_t rssi, float snr) {
            this->onRouterMessageForUs(packet, rssi, snr);
        },
        [this](const String& update) {
            this->onRouteUpdate(update);
        }
    );
    router->setDeliveryCallback([this](uint32_t messageId, const NodeAddress& destination, DeliveryState state) {
        const char* status = state == DELIVERY_DELIVERED ? "delivered"
                           : state == DELIVERY_RELAYED ? "relayed" : "failed";
        logEvent("INFO", String("Message ") + String(messageId, HEX) + " " + status + ": " +
                 destination.getFullAddress());
        if (deliveryUpdateCallback) {
            deliveryUpdateCallback(messageId, destination.getFullAddress(), status);
        }
    });
    router->setTraceCallback([this](uint32_t id, const NodeAddress& target, bool success,
                                    const std::vector<TraceHop>& forward, const std::vector<TraceHop>& back) {
        logEvent("INFO", String("Trace ") + String(id, HEX) + " to " + target.getFullAddress() +
                 (success ? ": " + String(forward.size()) + " hops there, " + String(back.size()) + " back" : ": no answer"));
        if (traceResultCallback) traceResultCallback(id, target, success, forward, back);
    });
    loadKeys();
    router->setKeys(&keys);
    loadChannels();
    loadAdmins();
    loadBlocked();
    loadStaticRoutes();
    router->setStaticRoutes(&staticRoutes);
    loadNameRegistry();
    loadPriorities();
    loadQuickMessages();
    loadBackboneFilter();
    filesReady = LittleFS.begin(true);   // the "spiffs" partition; formatted once if empty
    if (!filesReady) logEvent("WARN", "No file system: held messages, the board and the archive stay in RAM");
    loadTime();
    loadBoard();
    loadWaypoints();
    loadArchive();
    loadHeld();
    router->setChannels(&channels);
    router->setProbeCallback([this](const std::vector<ProbeResult>& results) {
        logEvent("INFO", "Who hears me: " + String(results.size()) + " neighbours answered");
        if (probeDoneCallback) probeDoneCallback(results);
    });
    router->setNameConflictCallback([this](const NodeUUID& holder, uint32_t holderAgeMin, const NodeAddress& toldBy) {
        nameTakenInfo.taken = true;
        nameTakenInfo.holderUuid = holder.toString();
        nameTakenInfo.holderAgeMin = holderAgeMin;
        nameTakenInfo.toldBy = toldBy.getFullAddress();
        logEvent("WARNING", "Name " + ownAddress.getFullAddress() + " is taken by another node (told by " +
                 nameTakenInfo.toldBy + "). Pick another name.");
        if (nameTakenCallback) nameTakenCallback(nameTakenInfo);
    });
    router->setRouteBackCallback([this](const NodeAddress& destination, uint8_t hops) {
        logEvent("INFO", destination.getFullAddress() + " can be reached again (" + String(hops) + " hops on)");
        if (routeBackCallback) routeBackCallback(destination.getFullAddress(), hops);
    });
    router->setKeyCallback([this](const NodeAddress& peer, RealMeshRouter::KeyEvent event) {
        const char* name = event == RealMeshRouter::KEY_LEARNED ? "learned"
                         : event == RealMeshRouter::KEY_CHANGED ? "changed" : "noAnswer";
        if (event == RealMeshRouter::KEY_LEARNED) savePeerKeys();
        logEvent(event == RealMeshRouter::KEY_CHANGED ? "WARNING" : "INFO",
                 "Key " + String(name) + ": " + peer.getFullAddress());
        if (keyEventCallback) keyEventCallback(peer.getFullAddress(), name);
    });
    router->setRandomSource([](uint32_t upperBound) -> uint32_t {
        return upperBound ? esp_random() % upperBound : 0;
    });
    router->setTelemetrySource([]() { return RealMeshNode::ownTelemetry(); });
    router->setTimeHooks(
        [this](uint32_t& utc, uint8_t& stratum) { return clk.forAnnounce(millis(), utc, stratum); },
        [this](const NodeAddress& from, uint32_t utc, uint8_t stratum, uint8_t hops) {
            onTimeHeard(from, utc, stratum, hops);
        });
    // Settings from the app
    router->setSpreadingFactor(radioProfileSpreadingFactor(RealMeshSettings::instance().activeRadioProfile()));
    router->setOwnStatus(RealMeshSettings::instance().stationary() ? NODE_STATIONARY : NODE_MOBILE);
    
    // Start network discovery
    startNetworkDiscovery();
    
    Serial.println("[NODE] RealMesh node started successfully");
    return true;
}

void RealMeshNode::loop() {
    if (currentState == STATE_ERROR) return;
    
    // Receive, then let the router send what is queued and handle retries
    if (radio) {
        radio->processIncoming();
        // The background level, every 10 s while just listening
        if (millis() - lastNoiseSampleMs >= 10000) {
            lastNoiseSampleMs = millis();
            float dbm = radio->sampleBackgroundRssi();
            if (!isnan(dbm)) noise.add(dbm);
        }
    }
    if (router) {
        router->loop();
        if (isBackbone() && router->nameRegistryDue(millis())) saveNameRegistry();
        // Held messages and the board go to flash a little after they change
        if (router->heldChanges() != heldSavedChanges && millis() - heldSavedAtMs > RM_HELD_SAVE_GAP_MS) saveHeld();
        if (bbs.changed() && millis() - boardSavedAtMs > RM_BOARD_SAVE_GAP_MS) saveBoard();
        if (millis() - waypointsExpiredAtMs > 60000UL) {
            waypointsExpiredAtMs = millis();
            if (wps.expire(clk.now(millis()))) logEvent("INFO", "Expired waypoints removed");
        }
        if (wps.changed() && millis() - waypointsSavedAtMs > RM_BOARD_SAVE_GAP_MS) saveWaypoints();
        if (arc.enabled && millis() - archiveClockSavedAtMs > RM_ARCHIVE_CLOCK_SAVE_MS) saveArchiveClock();
        if (millis() - timeTickAtMs > RM_TIME_SAVE_MS) {
            timeTickAtMs = millis();
            clk.tick(millis());
        }
    }
    
    // Handle state-specific processing
    switch (currentState) {
        case STATE_DISCOVERING:
            handleDiscoveryTimeout();
            break;
            
        case STATE_OPERATIONAL:
            // A remote "reboot": wait so its answer can get out first
            if (rebootAtMs && (int32_t)(millis() - rebootAtMs) >= 0) {
                logEvent("INFO", "Rebooting on an admin command");
                prepareRestart();
                delay(100);
                ESP.restart();
            }
            // Announce rarely: routes are learned from ordinary traffic, so
            // there's no need to spend airtime on heartbeats
            if (autoAnnounce && router && millis() - lastAnnounce > RM_ANNOUNCE_INTERVAL) {
                broadcastPresence();
            }
            break;
            
        default:
            break;
    }
    
    // Run periodic maintenance
    if (millis() - lastMaintenanceRun > 60000) { // Every minute
        runPeriodicMaintenance();
        lastMaintenanceRun = millis();
    }
}

void RealMeshNode::shutdown() {
    Serial.println("[NODE] Shutting down RealMesh node...");
    
    // Store final statistics
    if (preferences.begin(STORAGE_NAMESPACE, false)) {
        uint32_t totalUptime = preferences.getUInt(KEY_TOTAL_UPTIME, 0);
        totalUptime += (millis() - nodeStartTime) / 1000;
        preferences.putUInt(KEY_TOTAL_UPTIME, totalUptime);
        preferences.end();
    }
    
    // Cleanup components
    if (router) {
        delete router;
        router = nullptr;
    }
    
    if (radio) {
        radio->end();
        delete radio;
        radio = nullptr;
    }
    
    Serial.println("[NODE] Shutdown complete");
}

static bool isPublicTarget(const String& target) {
    // "svet" = Serbian for "world/everyone" - the public channel
    return target == "svet" || target == "@" || target.isEmpty();
}

uint32_t RealMeshNode::sendMessage(const String& targetAddress, const String& message, uint8_t priority) {
    lastSendError = "";
    if (!router || currentState == STATE_ERROR) {
        lastSendError = "node not running";
        return 0;
    }
    // Messages can be sent while the node is still listening after boot:
    // they wait in the queue and go out as usual
    
    if (message.isEmpty()) {
        lastSendError = "empty message";
        return 0;
    }
    if (RealMeshAdmin::isAdminText(message)) {
        lastSendError = "messages can't start with ESC";
        return 0;
    }
    if (nameTakenInfo.taken) {
        lastSendError = "name taken: pick another name";
        return 0;
    }
    
    if (isPublicTarget(targetAddress)) {
        return sendPublicMessage(message);
    }
    if (targetAddress.startsWith("#")) {
        String name = targetAddress.substring(1);
        if (channels.find(name) < 0) {
            lastSendError = "unknown channel " + targetAddress;
            return 0;
        }
        NodeAddress everyone;
        if (message.length() > router->maxMessageLength(everyone, true)) {
            lastSendError = "message too long (max " + String(router->maxMessageLength(everyone, true)) + " bytes)";
            return 0;
        }
        uint32_t id = router->sendChannelMessage(name, message);
        if (!id) lastSendError = "message refused";
        return id;
    }
    
    NodeAddress target = parseAddress(targetAddress);
    if (!target.isValid()) {
        lastSendError = "invalid address, use name@subdomain";
        logEvent("ERROR", "Invalid target address: " + targetAddress);
        return 0;
    }
    if (target.getFullAddress() == ownAddress.getFullAddress()) {
        lastSendError = "that is this node's own address";
        return 0;
    }
    bool encrypt = RealMeshSettings::instance().encryptDirect() && keys.ready();
    if (message.length() > router->maxMessageLength(target, encrypt)) {
        lastSendError = "message too long (max " + String(router->maxMessageLength(target, encrypt)) + " bytes)";
        return 0;
    }
    
    uint32_t id = router->sendDirectMessage(target, message, encrypt, priority);
    if (!id) lastSendError = "message refused";
    return id;
}

uint32_t RealMeshNode::sendPublicMessage(const String& message) {
    lastSendError = "";
    if (!router || currentState == STATE_ERROR) {
        lastSendError = "node not running";
        return 0;
    }
    if (nameTakenInfo.taken) {
        lastSendError = "name taken: pick another name";
        return 0;
    }
    NodeAddress everyone;
    if (message.length() > router->maxMessageLength(everyone)) {
        lastSendError = "message too long (max " + String(router->maxMessageLength(everyone)) + " bytes)";
        return 0;
    }
    uint32_t id = router->sendPublicMessage(message);
    if (!id) lastSendError = "message refused";
    else arc.record(ownAddress.getFullAddress(), message, millis(), true);
    return id;
}

uint32_t RealMeshNode::sendEmergencyMessage(const String& message, uint8_t repeats) {
    lastSendError = "";
    // Emergency messages can be sent in any state except ERROR
    if (!router || currentState == STATE_ERROR) {
        lastSendError = "node not running";
        return 0;
    }
    uint32_t id = router->sendEmergencyMessage(message, repeats);
    if (!id) lastSendError = "message refused";
    else arc.record(ownAddress.getFullAddress(), message, millis(), true, true);
    return id;
}

String RealMeshNode::buildSosText() {
    // Plain ASCII so the e-ink screens of other nodes can show it
    RealMeshSettings& settings = RealMeshSettings::instance();
    String where;
    if (settings.hasPosition()) {
        char coords[48];
        snprintf(coords, sizeof(coords), "%.5f,%.5f", settings.latitude(), settings.longitude());
        where = String("Pozicija ") + coords;
        if (settings.positionAgeKnown()) {
            uint32_t minutes = settings.positionAgeSeconds() / 60;
            where += minutes < 1 ? String(" (sada)") : " (pre " + String(minutes) + " min)";
        } else {
            where += " (od pre restarta)";
        }
    } else {
        where = "Pozicija nepoznata";
    }
    String text = "SOS! Treba mi pomoc. " + where;
    NodeAddress everyone;
    size_t maxLen = router ? router->singlePacketLength(everyone) : 0;
    if (router && text.length() > maxLen) {
        text = "SOS! " + where;
    }
    // Rescuers want to know how long the node will keep answering
    RealMeshBattery& battery = RealMeshBattery::instance();
    if (battery.present()) {
        String withBattery = text + ". Baterija " + String(battery.percent()) + "%";
        if (!router || withBattery.length() <= maxLen) text = withBattery;
    }
    return text;
}

uint32_t RealMeshNode::sendTrace(const String& targetAddress) {
    lastSendError = "";
    if (!router || currentState == STATE_ERROR) {
        lastSendError = "node not running";
        return 0;
    }
    NodeAddress target = parseAddress(targetAddress);
    if (!target.isValid()) {
        lastSendError = "invalid address, use name@subdomain";
        return 0;
    }
    if (target.getFullAddress() == ownAddress.getFullAddress()) {
        lastSendError = "that is this node's own address";
        return 0;
    }
    uint32_t id = router->sendTrace(target);
    if (!id) lastSendError = "too many traces running, try again soon";
    return id;
}

String RealMeshNode::nameForShortId(uint8_t id) const {
    if (router) {
        NodeAddress a = router->addressForShortId(id);
        if (a.isValid()) return a.getFullAddress();
    }
    char buf[6];
    snprintf(buf, sizeof(buf), "?%02x", id);
    return String(buf);
}

uint32_t RealMeshNode::sendSOS() {
    String text = buildSosText();
    Serial.printf("[NODE] Sending SOS: %s\n", text.c_str());
    return sendEmergencyMessage(text, RM_SOS_REPEATS);
}

size_t RealMeshNode::maxMessageLength(const String& targetAddress) {
    if (!router) return 0;
    NodeAddress target;
    if (isPublicTarget(targetAddress)) return router->maxMessageLength(target);
    if (targetAddress.startsWith("#")) return router->maxMessageLength(target, true);
    target = parseAddress(targetAddress);
    bool encrypt = RealMeshSettings::instance().encryptDirect() && keys.ready();
    return router->maxMessageLength(target, encrypt);
}

bool RealMeshNode::powerSaveActive() const {
    return RealMeshSettings::instance().powerSave() && !isBackbone();
}

void RealMeshNode::setStationary(bool stationary) {
    RealMeshSettings::instance().setStationary(stationary);
    if (router) {
        router->setOwnStatus(stationary ? NODE_STATIONARY : NODE_MOBILE);
        
        if (networkEventCallback) {
            networkEventCallback("STATUS_CHANGE", stationary ? "STATIONARY" : "MOBILE");
        }
        
        logEvent("INFO", String("Node status changed to ") + (stationary ? "STATIONARY" : "MOBILE"));
    }
}

bool RealMeshNode::setTxPower(int8_t dbm) {
    if (!RealMeshSettings::instance().setTxPower(dbm)) return false;
    if (radio) radio->setTxPower(RealMeshSettings::instance().effectiveTxPower());
    return true;
}

NetworkStats RealMeshNode::getNetworkStats() {
    if (router) {
        return router->getNetworkStats();
    }
    return {};
}

void RealMeshNode::printNodeInfo() {
    Serial.println("========================================");
    Serial.println("           NODE INFORMATION");
    Serial.println("========================================");
    Serial.printf("Address: %s\n", ownAddress.getFullAddress().c_str());
    Serial.printf("Internal: %s\n", ownAddress.getInternalAddress().c_str());
    Serial.printf("UUID: %s\n", ownAddress.uuid.toString().c_str());
    Serial.printf("State: %d\n", currentState);
    Serial.printf("Role: %s%s\n", roleName(), backboneNearby() ? " (backbone node near)" : "");
    Serial.printf("Uptime: %d seconds\n", (millis() - nodeStartTime) / 1000);
    
    if (preferences.begin(STORAGE_NAMESPACE, true)) {
        Serial.printf("Boot count: %d\n", preferences.getUInt(KEY_BOOT_COUNT, 0));
        Serial.printf("Total uptime: %d seconds\n", preferences.getUInt(KEY_TOTAL_UPTIME, 0));
        preferences.end();
    }
    
    if (radio) {
        Serial.printf("Messages sent: %d\n", radio->getMessagesSent());
        Serial.printf("Messages received: %d\n", radio->getMessagesReceived());
        Serial.printf("Current RSSI: %.1f dBm\n", radio->getCurrentRSSI());
    }
    
    if (router) {
        Serial.printf("Routing entries: %d\n", router->getRoutingTableSize());
        Serial.printf("Known subdomains: %d\n", router->getSubdomainCount());
    }
    
    Serial.println("========================================");
}

// Private implementation

bool RealMeshNode::loadStoredIdentity() {
    // Use NVS directly
    nvs_handle_t nvs_handle;
    esp_err_t err = nvs_open(STORAGE_NAMESPACE, NVS_READONLY, &nvs_handle);
    if (err != ESP_OK) {
        return false;
    }
    
    // Try to load node ID
    size_t required_size = 0;
    err = nvs_get_str(nvs_handle, KEY_NODE_ID, NULL, &required_size);
    if (err != ESP_OK || required_size == 0) {
        nvs_close(nvs_handle);
        return false;
    }
    
    char* nodeId = (char*)malloc(required_size);
    err = nvs_get_str(nvs_handle, KEY_NODE_ID, nodeId, &required_size);
    if (err != ESP_OK) {
        free(nodeId);
        nvs_close(nvs_handle);
        return false;
    }
    
    // Try to load subdomain
    required_size = 0;
    err = nvs_get_str(nvs_handle, KEY_SUBDOMAIN, NULL, &required_size);
    if (err != ESP_OK || required_size == 0) {
        free(nodeId);
        nvs_close(nvs_handle);
        return false;
    }
    
    char* subdomain = (char*)malloc(required_size);
    err = nvs_get_str(nvs_handle, KEY_SUBDOMAIN, subdomain, &required_size);
    if (err != ESP_OK) {
        free(nodeId);
        free(subdomain);
        nvs_close(nvs_handle);
        return false;
    }
    
    // Load UUID
    required_size = RM_UUID_LENGTH;
    err = nvs_get_blob(nvs_handle, KEY_UUID, ownAddress.uuid.bytes, &required_size);
    if (err != ESP_OK || required_size != RM_UUID_LENGTH) {
        free(nodeId);
        free(subdomain);
        nvs_close(nvs_handle);
        return false;
    }
    
    nvs_close(nvs_handle);
    
    // Set address from stored values
    ownAddress.nodeId = String(nodeId);
    ownAddress.subdomain = String(subdomain);
    
    free(nodeId);
    free(subdomain);
    
    // Check if there's a pending name change (desired names set)
    if (!desiredNodeId.isEmpty() || !desiredSubdomain.isEmpty()) {
        Serial.println("[NODE] Pending name change detected, applying new identity...");
        Serial.printf("[NODE] Desired: %s@%s\n", desiredNodeId.c_str(), desiredSubdomain.c_str());
        Serial.printf("[NODE] Current: %s@%s\n", ownAddress.nodeId.c_str(), ownAddress.subdomain.c_str());
        
        // Apply desired names
        if (!desiredNodeId.isEmpty()) {
            ownAddress.nodeId = desiredNodeId;
            Serial.printf("[NODE] Updated nodeId to: %s\n", ownAddress.nodeId.c_str());
        }
        if (!desiredSubdomain.isEmpty()) {
            ownAddress.subdomain = desiredSubdomain;
            Serial.printf("[NODE] Updated subdomain to: %s\n", ownAddress.subdomain.c_str());
        }
        
        Serial.printf("[NODE] Final address before store: %s\n", ownAddress.getFullAddress().c_str());
        
        // Save the new identity permanently
        if (storeIdentity()) {
            Serial.printf("[NODE] Identity updated to: %s\n", ownAddress.getFullAddress().c_str());
            
            // Clear desired names from storage (they've been applied)
            nvs_handle_t nvs_write;
            if (nvs_open(STORAGE_NAMESPACE, NVS_READWRITE, &nvs_write) == ESP_OK) {
                nvs_erase_key(nvs_write, "desired_node");
                nvs_erase_key(nvs_write, "desired_sub");
                nvs_commit(nvs_write);
                nvs_close(nvs_write);
            }
        }
    }
    
    // Validate
    if (!validateStoredIdentity()) {
        return false;
    }
    
    hasValidIdentity = true;
    logEvent("INFO", "Loaded stored identity: " + ownAddress.getFullAddress());
    return true;
}

bool RealMeshNode::createNewIdentity() {
    // Use desired names if provided, otherwise generate defaults
    if (desiredNodeId.isEmpty()) {
        desiredNodeId = "node" + String(esp_random() % 9999);
    }
    if (desiredSubdomain.isEmpty()) {
        desiredSubdomain = "mesh" + String(esp_random() % 99);
    }
    
    // Validate names
    Serial.printf("[NODE] Validating nodeId='%s' (len=%d), subdomain='%s' (len=%d)\n", 
                  desiredNodeId.c_str(), desiredNodeId.length(),
                  desiredSubdomain.c_str(), desiredSubdomain.length());
    
    bool nodeIdValid = isValidNodeId(desiredNodeId);
    bool subdomainValid = isValidSubdomain(desiredSubdomain);
    
    Serial.printf("[NODE] nodeIdValid=%s, subdomainValid=%s\n", 
                  nodeIdValid ? "true" : "false", 
                  subdomainValid ? "true" : "false");
    
    if (!nodeIdValid || !subdomainValid) {
        logEvent("ERROR", "Invalid node ID or subdomain");
        return false;
    }
    
    // Generate UUID
    ownAddress.uuid = generateUUID();
    Serial.printf("[NODE] Generated UUID: %02x%02x%02x%02x-%02x%02x%02x%02x\n",
                  ownAddress.uuid.bytes[0], ownAddress.uuid.bytes[1], ownAddress.uuid.bytes[2], ownAddress.uuid.bytes[3],
                  ownAddress.uuid.bytes[4], ownAddress.uuid.bytes[5], ownAddress.uuid.bytes[6], ownAddress.uuid.bytes[7]);
    
    ownAddress.nodeId = desiredNodeId;
    ownAddress.subdomain = desiredSubdomain;
    
    // Store identity
    if (!storeIdentity()) {
        return false;
    }
    
    hasValidIdentity = true;
    logEvent("INFO", "Created new identity: " + ownAddress.getFullAddress());
    return true;
}

bool RealMeshNode::storeIdentity() {
    Serial.println("[NODE] Attempting to store identity...");
    
    // Try to initialize NVS first
    Serial.println("[NODE] Initializing NVS...");
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        Serial.println("[NODE] NVS partition was truncated, erasing...");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    Serial.printf("[NODE] NVS init result: %s\n", esp_err_to_name(err));
    
    // Use NVS directly instead of Preferences
    nvs_handle_t nvs_handle;
    err = nvs_open(STORAGE_NAMESPACE, NVS_READWRITE, &nvs_handle);
    if (err != ESP_OK) {
        Serial.printf("[NODE] ERROR: Failed to open NVS namespace '%s': %s\n", STORAGE_NAMESPACE, esp_err_to_name(err));
        return false;
    }
    
    Serial.printf("[NODE] Storing nodeId: %s\n", ownAddress.nodeId.c_str());
    Serial.printf("[NODE] Storing subdomain: %s\n", ownAddress.subdomain.c_str());
    Serial.printf("[NODE] Storing UUID: %02x%02x%02x%02x...\n", 
                  ownAddress.uuid.bytes[0], ownAddress.uuid.bytes[1], 
                  ownAddress.uuid.bytes[2], ownAddress.uuid.bytes[3]);
    
    // Store using direct NVS calls
    err = nvs_set_str(nvs_handle, KEY_NODE_ID, ownAddress.nodeId.c_str());
    if (err != ESP_OK) {
        Serial.printf("[NODE] ERROR storing nodeId: %s\n", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return false;
    }
    
    err = nvs_set_str(nvs_handle, KEY_SUBDOMAIN, ownAddress.subdomain.c_str());
    if (err != ESP_OK) {
        Serial.printf("[NODE] ERROR storing subdomain: %s\n", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return false;
    }
    
    err = nvs_set_blob(nvs_handle, KEY_UUID, ownAddress.uuid.bytes, RM_UUID_LENGTH);
    if (err != ESP_OK) {
        Serial.printf("[NODE] ERROR storing UUID: %s\n", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return false;
    }
    
    // Mark first boot time if not set
    size_t required_size = 0;
    err = nvs_get_blob(nvs_handle, KEY_FIRST_BOOT, NULL, &required_size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        uint32_t first_boot = millis() / 1000;
        nvs_set_u32(nvs_handle, KEY_FIRST_BOOT, first_boot);
    }
    
    // Commit changes
    err = nvs_commit(nvs_handle);
    if (err != ESP_OK) {
        Serial.printf("[NODE] ERROR committing NVS: %s\n", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return false;
    }
    
    nvs_close(nvs_handle);
    Serial.println("[NODE] Identity stored successfully");
    return true;
}

NodeUUID RealMeshNode::generateUUID() {
    NodeUUID uuid;
    esp_fill_random(uuid.bytes, RM_UUID_LENGTH);
    // The first byte is the short ID in DIRECT next hops; 0 means "none" there
    while (uuid.bytes[0] == 0) uuid.bytes[0] = (uint8_t)esp_random();
    return uuid;
}

bool RealMeshNode::validateStoredIdentity() {
    return isValidNodeId(ownAddress.nodeId) && 
           isValidSubdomain(ownAddress.subdomain) &&
           ownAddress.uuid.bytes[0] != 0; // UUID should not be all zeros
}

void RealMeshNode::setDesiredName(const String& nodeId, const String& subdomain) {
    // Store the desired names for next boot
    desiredNodeId = nodeId;
    desiredSubdomain = subdomain;
    
    // Save to NVS immediately for persistence across reboots
    nvs_handle_t nvs_handle;
    esp_err_t err = nvs_open(STORAGE_NAMESPACE, NVS_READWRITE, &nvs_handle);
    if (err == ESP_OK) {
        nvs_set_str(nvs_handle, "desired_node", nodeId.c_str());
        nvs_set_str(nvs_handle, "desired_sub", subdomain.c_str());
        nvs_commit(nvs_handle);
        nvs_close(nvs_handle);
        
        Serial.printf("[NODE] Stored desired name: %s@%s\n", nodeId.c_str(), subdomain.c_str());
    } else {
        Serial.printf("[NODE] ERROR: Failed to store desired name: %s\n", esp_err_to_name(err));
    }
}

void RealMeshNode::startNetworkDiscovery() {
    changeState(STATE_DISCOVERING);
    discoveryStartTime = millis();
    discoveryComplete = false;
    
    // Listen first: whatever neighbours send in the meantime already fills
    // the routing table. One announce follows at the end.
    logEvent("INFO", "Listening to the network");
}

void RealMeshNode::broadcastPresence() {
    if (!router) return;
    
    if (router->sendAnnounce()) {
        logEvent("INFO", "Announced this node");
    }
    lastAnnounce = millis();
    lastDiscoveryBroadcast = lastAnnounce;
}

void RealMeshNode::handleDiscoveryTimeout() {
    if (millis() - discoveryStartTime > RM_NETWORK_JOIN_TIMEOUT) {
        discoveryComplete = true;
        if (autoAnnounce) {
            broadcastPresence();
        }
        changeState(STATE_OPERATIONAL);
        logEvent("INFO", "Joined the network, " + String(getKnownNodesCount()) + " nodes heard");
    }
}

void RealMeshNode::changeState(NodeState newState) {
    if (currentState != newState) {
        NodeState oldState = currentState;
        currentState = newState;
        
        handleStateTransition(oldState, newState);
        
        if (stateChangedCallback) {
            stateChangedCallback(oldState, newState);
        }
        
        logEvent("INFO", "State changed from " + String(oldState) + " to " + String(newState));
    }
}

void RealMeshNode::handleStateTransition(NodeState oldState, NodeState newState) {
    switch (newState) {
        case STATE_OPERATIONAL:
            if (networkEventCallback) {
                networkEventCallback("NODE_READY", "Node is now operational");
            }
            break;
            
        case STATE_ERROR:
            if (networkEventCallback) {
                networkEventCallback("NODE_ERROR", "Node encountered an error");
            }
            break;
            
        default:
            break;
    }
}

void RealMeshNode::onRadioMessageReceived(const MessagePacket& packet, int16_t rssi, float snr) {
    if (verboseLogging) {
        logEvent("DEBUG", "Radio received: " + RealMeshPacket::packetToString(packet));
    }
    
    // Pass to router for processing
    if (router) {
        router->processIncomingPacket(packet, rssi, snr);
    }
}

void RealMeshNode::onRouterMessageForUs(const MessagePacket& packet, int16_t rssi, float snr) {
    if (packet.header.messageType != MSG_DATA) return;
    nodeStats.messagesReceived++;
    
    ReceivedMessage message;
    message.id = packet.header.messageId;
    message.from = packet.source.getFullAddress();
    message.text = String((const char*)packet.payload, packet.header.payloadLength);
    if (packet.header.routingFlags & ROUTE_SEGMENT) {
        // One part of a long message: show it once all parts are here
        uint16_t group;
        uint8_t index, total;
        if (!RealMeshSegment::readHeader(packet.payload, packet.header.payloadLength, group, index, total)) return;
        String chunk((const char*)packet.payload + RealMeshSegment::HEADER_SIZE,
                     packet.header.payloadLength - RealMeshSegment::HEADER_SIZE);
        RealMeshReassembler::Result whole;
        if (!reassembler.add(packet.source.getInternalAddress(), group, index, total, chunk,
                             packet.header.messageId, millis(), whole)) {
            return;
        }
        message.id = whole.firstMessageId;
        message.text = whole.text;
    }
    message.isPublic = packet.destination.nodeId.isEmpty();
    message.isEmergency = packet.header.priority == PRIORITY_EMERGENCY;
    message.priority = packet.header.priority;
    message.isEncrypted = (packet.header.routingFlags & ROUTE_ENCRYPTED) != 0;
    if (packet.channelSlot > 0 && packet.channelSlot <= channels.count()) {
        message.channel = channels.at(packet.channelSlot - 1).name;
    }
    message.hops = packet.header.hopCount + 1;
    message.rssi = rssi;
    message.snr = snr;
    message.receivedAtMs = millis();
    if (packet.header.routingFlags & ROUTE_HISTORY) {
        // A replay: its path history holds the age in minutes, not a path
        message.fromHistory = true;
        message.ageMinutes = (uint16_t)(packet.header.pathHistory[0] | (packet.header.pathHistory[1] << 8));
        message.hops = 0;
    }
    bool system = RealMeshAdmin::isAdminText(message.text);
    bool waypoint = RealMeshWaypointText::isWaypointText(message.text);
    bool neighbourText = RealMeshNeighbourInfo::isNeighbourText(message.text);
    if (system && !waypoint && !neighbourText) {
        handleAdminText(message);   // never shown as chat
        return;
    }
    if (blocked.hides(message.from, message.isEmergency)) {
        hiddenMessages++;
        return;
    }
    if (waypoint) {
        handleWaypointText(message);
        return;
    }
    if (neighbourText) {
        handleNeighbourText(message);
        return;
    }
    if (message.isPublic && !message.channel.length() && arc.enabled) {
        arc.ownSubdomain = ownAddress.subdomain;   // the name can change at run time
        arc.ownSubdomain.toLowerCase();
        arc.record(message.from, message.text, millis(), false, message.isEmergency,
                   message.fromHistory ? message.ageMinutes : 0);
    }
    if (serveArchive(message)) return;
    if (serveBoard(message)) return;
    if (messageReceivedCallback) messageReceivedCallback(message);
}

// ----------------------------------------------------------------------------
// Keys for encrypted direct messages ("rmkeys" in NVS)
// ----------------------------------------------------------------------------

void RealMeshNode::loadKeys() {
    Preferences prefs;
    uint8_t own[RealMeshCrypto::KEY_SIZE];
    bool haveOwn = false;
    if (prefs.begin("rmkeys", true)) {
        haveOwn = prefs.getBytes("self", own, sizeof(own)) == sizeof(own);
        prefs.end();
    }
    if (!haveOwn) {
        RealMeshCrypto::randomBytes(own, sizeof(own));
        if (prefs.begin("rmkeys", false)) {
            prefs.putBytes("self", own, sizeof(own));
            prefs.end();
        }
    }
    if (!keys.begin(own)) {
        logEvent("ERROR", "Encryption keys could not be set up");
    }
    memset(own, 0, sizeof(own));

    if (prefs.begin("rmkeys", true)) {
        size_t length = prefs.getBytesLength("peers");
        if (length > 0 && length <= RealMeshKeys::MAX_PEERS * 40) {
            std::vector<uint8_t> blob(length);
            prefs.getBytes("peers", blob.data(), length);
            keys.loadPeers(blob.data(), length);
        }
        prefs.end();
    }
    Serial.printf("[NODE] Key %s, %u peer keys\n", keyFingerprint().c_str(), (unsigned)keys.peerCount());
}

void RealMeshNode::loadChannels() {
    Preferences prefs;
    if (!prefs.begin("rmchan", true)) return;
    size_t length = prefs.getBytesLength("list");
    if (length > 0 && length <= 512) {
        std::vector<uint8_t> blob(length);
        prefs.getBytes("list", blob.data(), length);
        channels.load(blob.data(), length);
    }
    prefs.end();
}

void RealMeshNode::saveChannels() {
    Preferences prefs;
    if (!prefs.begin("rmchan", false)) return;
    std::vector<uint8_t> blob = channels.save();
    if (blob.empty()) prefs.remove("list");
    else prefs.putBytes("list", blob.data(), blob.size());
    prefs.end();
}

bool RealMeshNode::addChannel(const String& name, const uint8_t* key) {
    uint8_t fresh[RealMeshChannels::KEY_SIZE];
    if (!key) {
        RealMeshCrypto::randomBytes(fresh, sizeof(fresh));
        key = fresh;
    }
    bool ok = channels.add(name, key);
    memset(fresh, 0, sizeof(fresh));
    if (ok) {
        saveChannels();
        logEvent("INFO", "Channel #" + name + " added");
    }
    return ok;
}

bool RealMeshNode::removeChannel(const String& name) {
    if (!channels.remove(name)) return false;
    saveChannels();
    logEvent("INFO", "Channel #" + name + " removed");
    return true;
}

void RealMeshNode::savePeerKeys() {
    Preferences prefs;
    if (!prefs.begin("rmkeys", false)) return;
    std::vector<uint8_t> blob = keys.savePeers();
    if (blob.empty()) prefs.remove("peers");
    else prefs.putBytes("peers", blob.data(), blob.size());
    prefs.end();
}

NodeAddress RealMeshNode::resolveAddress(const String& address) {
    NodeAddress target = parseAddress(address);
    if (router && target.isValid()) {
        RoutingEntry* route = router->findRoute(target);
        if (route) target.uuid = route->destination.uuid;
    }
    return target;
}

String RealMeshNode::securityCode(const String& address) {
    return keys.pairCode(resolveAddress(address));
}

bool RealMeshNode::hasKeyFor(const String& address) {
    return keys.hasKey(resolveAddress(address));
}

bool RealMeshNode::forgetKey(const String& address) {
    if (!keys.forget(resolveAddress(address))) return false;
    savePeerKeys();
    return true;
}

bool RealMeshNode::requestKey(const String& address) {
    NodeAddress target = resolveAddress(address);
    return router && target.isValid() && router->requestKey(target);
}

void RealMeshNode::onRouteUpdate(const String& update) {
    if (networkEventCallback) {
        networkEventCallback("ROUTE_UPDATE", update);
    }
}

void RealMeshNode::runPeriodicMaintenance() {
    updateNodeStatistics();
    
    if (verboseLogging) {
        logEvent("DEBUG", "Periodic maintenance completed");
    }
}

bool RealMeshNode::isValidNodeId(const String& nodeId) {
    if (nodeId.length() < 3 || nodeId.length() > 20) return false;
    
    for (int i = 0; i < nodeId.length(); i++) {
        char c = nodeId.charAt(i);
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || 
              (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return false;
        }
    }
    
    return true;
}

bool RealMeshNode::isValidSubdomain(const String& subdomain) {
    return isValidNodeId(subdomain); // Same rules apply
}

NodeAddress RealMeshNode::parseAddress(const String& addressString) {
    NodeAddress addr;
    
    int atIndex = addressString.indexOf('@');
    if (atIndex == -1) return addr; // Invalid format
    
    addr.nodeId = addressString.substring(0, atIndex);
    addr.subdomain = addressString.substring(atIndex + 1);
    
    return addr;
}

void RealMeshNode::logEvent(const String& level, const String& message) {
    Serial.printf("[%s] %s\n", level.c_str(), message.c_str());
    
    if (networkEventCallback) {
        networkEventCallback("LOG_" + level, message);
    }
}

void RealMeshNode::printNetworkInfo() {
    Serial.println("========================================");
    Serial.println("         NETWORK INFORMATION");
    Serial.println("========================================");
    
    if (router) {
        Serial.printf("Routing entries: %d\n", router->getRoutingTableSize());
        Serial.printf("Known subdomains: %d\n", router->getSubdomainCount());
        Serial.printf("Waiting to send: %d, awaiting ACK: %d\n",
                      router->getTxQueueSize(), router->getPendingDeliveryCount());
        
        // Print routing table
        router->printRoutingTable();
        
        // Print subdomain info
        router->printSubdomainInfo();
    } else {
        Serial.println("Router not initialized");
    }
    
    Serial.println("========================================");
}

void RealMeshNode::runDiagnostics() {
    Serial.println("========================================");
    Serial.println("         SYSTEM DIAGNOSTICS");
    Serial.println("========================================");
    
    // Node diagnostics
    printNodeInfo();
    
    // Radio diagnostics
    if (radio) {
        radio->runRadioTest();
    } else {
        Serial.println("[DIAG] Radio not initialized");
    }
    
    // Network diagnostics
    printNetworkInfo();
    
    // Memory diagnostics
    Serial.printf("[DIAG] Free heap: %d bytes\n", ESP.getFreeHeap());
    Serial.printf("[DIAG] Largest free block: %d bytes\n", ESP.getMaxAllocHeap());
    Serial.printf("[DIAG] Total PSRAM: %d bytes\n", ESP.getPsramSize());
    Serial.printf("[DIAG] Free PSRAM: %d bytes\n", ESP.getFreePsram());
    
    Serial.println("========================================");
}

void RealMeshNode::factoryReset() {
    Serial.println("[RESET] Performing factory reset...");
    
    // Clear all stored preferences
    if (preferences.begin(STORAGE_NAMESPACE, false)) {
        preferences.clear();
        preferences.end();
        Serial.println("[RESET] Storage cleared");
    }
    
    // Reset network state
    hasValidIdentity = false;
    
    Serial.println("[RESET] Factory reset complete - device will restart");
}

// Missing method implementations
void RealMeshNode::onRadioTransmitComplete(bool success, const String& error) {
    if (success) {
        Serial.println("[TX] Transmission completed successfully");
    } else {
        Serial.print("[TX] Transmission failed: ");
        Serial.println(error);
    }
}

void RealMeshNode::updateNodeStatistics() {
    // Routing table and caches clean themselves up in router->loop()
    nodeStats.uptimeSeconds = millis() / 1000;
    nodeStats.lastHeartbeat = lastAnnounce;
}

// Network information methods
size_t RealMeshNode::getKnownNodesCount() {
    if (!router) {
        return 0;
    }
    return router->getRoutingTableSize();
}

std::vector<KnownNode> RealMeshNode::getKnownNodes() {
    if (!router) {
        return {};
    }
    return router->getKnownNodes();
}

// ----------------------------------------------------------------------------
// Remote administration ("rmadmin" in NVS)
// ----------------------------------------------------------------------------

void RealMeshNode::loadAdmins() {
    Preferences prefs;
    if (!prefs.begin("rmadmin", true)) return;
    admins.load(prefs.getString("list", ""));
    prefs.end();
}

void RealMeshNode::saveAdmins() {
    Preferences prefs;
    if (!prefs.begin("rmadmin", false)) return;
    prefs.putString("list", admins.save());
    prefs.end();
}

bool RealMeshNode::addAdmin(const String& address) {
    if (!admins.add(address)) return false;
    saveAdmins();
    logEvent("INFO", "Admin allowed: " + address);
    return true;
}

void RealMeshNode::loadBlocked() {
    Preferences prefs;
    if (!prefs.begin("rmblock", true)) return;
    blocked.load(prefs.getString("list", ""));
    prefs.end();
}

void RealMeshNode::saveBlocked() {
    Preferences prefs;
    if (!prefs.begin("rmblock", false)) return;
    prefs.putString("list", blocked.save());
    prefs.end();
}

RealMeshNode::AirStats RealMeshNode::getAirStats() const {
    AirStats a = {};
    a.noiseKnown = noise.known();
    a.noiseFloor = noise.floor();
    if (radio) {
        a.received = radio->getMessagesReceived();
        a.receiveErrors = radio->getReceiveErrors();
        a.channelBusy = radio->getChannelBusyCount();
        a.transmitted = radio->getMessagesSent();
        a.transmitErrors = radio->getTransmitErrors();
    }
    return a;
}

bool RealMeshNode::block(const String& address) {
    if (!blocked.add(address)) return false;
    saveBlocked();
    logEvent("INFO", "Blocked: " + address);
    return true;
}

bool RealMeshNode::unblock(const String& address) {
    if (!blocked.remove(address)) return false;
    saveBlocked();
    return true;
}

bool RealMeshNode::removeAdmin(const String& address) {
    if (!admins.remove(address)) return false;
    saveAdmins();
    return true;
}

uint16_t RealMeshNode::sendAdminCommand(const String& targetAddress, const String& command) {
    lastSendError = "";
    if (!router || currentState == STATE_ERROR) {
        lastSendError = "node not running";
        return 0;
    }
    if (!keys.ready()) {
        lastSendError = "encryption keys are not ready";
        return 0;
    }
    NodeAddress target = parseAddress(targetAddress);
    if (!target.isValid() || target.getFullAddress() == ownAddress.getFullAddress()) {
        lastSendError = "invalid address, use name@subdomain";
        return 0;
    }
    String cmd = command;
    cmd.trim();
    if (cmd.isEmpty() || cmd.length() > 120) {
        lastSendError = "empty or too long command";
        return 0;
    }
    if (++nextAdminTag == 0) nextAdminTag = 1;
    if (nextAdminTag == 1) nextAdminTag = (uint16_t)(1 + esp_random() % 60000);
    uint16_t tag = nextAdminTag;
    // Always encrypted: the key is what proves to the other node who asks
    if (!router->sendDirectMessage(target, RealMeshAdmin::buildRequest(tag, cmd), true)) {
        lastSendError = "message refused";
        return 0;
    }
    adminRequests.remember(tag, target.getFullAddress(), millis());
    return tag;
}

bool RealMeshNode::handleAdminText(const ReceivedMessage& message) {
    char kind;
    uint16_t tag;
    String body;
    if (!RealMeshAdmin::parse(message.text, kind, tag, body)) return false;
    // Only encrypted direct messages count: the pairwise key proves the
    // sender. Anything else is dropped without an answer.
    if (!message.isEncrypted || message.isPublic || !message.channel.isEmpty()) {
        logEvent("WARNING", "Unencrypted admin text from " + message.from + " ignored");
        return false;
    }
    if (kind == RealMeshAdmin::REPLY) {
        if (!adminRequests.take(tag, message.from, millis())) return false;
        if (adminReplyCallback) adminReplyCallback(message.from, tag, body);
        return true;
    }
    String answer;
    if (!admins.contains(message.from)) {
        logEvent("WARNING", "Admin command from " + message.from + " refused (not an admin)");
        answer = "{\"err\":\"not allowed\"}";
    } else {
        logEvent("INFO", "Admin command from " + message.from + ": " + body);
        answer = runAdminCommand(message.from, body);
    }
    NodeAddress back = parseAddress(message.from);
    if (back.isValid()) {
        router->sendDirectMessage(back, RealMeshAdmin::buildReply(tag, answer), true);
    }
    return true;
}

String RealMeshNode::runAdminCommand(const String& from, const String& command) {
    String cmd = command;
    cmd.trim();
    String rest;
    int space = cmd.indexOf(' ');
    if (space > 0) {
        rest = cmd.substring(space + 1);
        rest.trim();
        cmd = cmd.substring(0, space);
    }
    cmd.toLowerCase();
    RealMeshSettings& settings = RealMeshSettings::instance();
    JsonDocument out;
    out["c"] = cmd;

    if (cmd == "status") {
        out["v"] = RM_FIRMWARE_VERSION;
        out["up"] = (millis() - nodeStartTime) / 1000;
        out["role"] = roleName();
        out["region"] = regionName(settings.activeRegion());
        out["tx"] = settings.effectiveTxPower();
        out["nodes"] = getKnownNodesCount();
        out["queue"] = getTxQueueSize();
        NetworkStats stats = getNetworkStats();
        out["duty"] = stats.networkLoad;   // % of the hourly airtime budget
        if (isBackbone()) out["held"] = stats.heldMessages;   // kept for nodes out of reach
        RealMeshBattery& battery = RealMeshBattery::instance();
        if (battery.present()) {
            out["mv"] = battery.millivolts();
            out["bat"] = battery.percent();
        }
    } else if (cmd == "air") {
        // How the radio neighbourhood looks from here (short keys: the
        // answer has to fit in one message)
        AirStats air = getAirStats();
        NetworkStats stats = getNetworkStats();
        if (air.noiseKnown) out["nf"] = (int)lroundf(air.noiseFloor);
        out["rssi"] = (int)lroundf(stats.avgRSSI);
        out["rx"] = air.received;
        out["rxErr"] = air.receiveErrors;
        out["busy"] = air.channelBusy;
        out["sent"] = air.transmitted;
        out["sendErr"] = air.transmitErrors;
        out["airS"] = stats.airtimeUsedMs / 1000;   // our airtime in the last hour
        out["duty"] = stats.networkLoad;
        out["fwd"] = stats.messagesForwarded;
        out["skip"] = stats.relaysCancelled;
        out["again"] = stats.hopResends;
        out["dup"] = stats.messagesDropped;
        out["nodes"] = getKnownNodesCount();
    } else if (cmd == "get") {
        out["role"] = roleName();
        out["tx"] = settings.txPower();
        out["power"] = settings.powerSave() ? "save" : "full";
        out["region"] = regionName(settings.region());
        out["encrypt"] = settings.encryptDirect();
    } else if (cmd == "set") {
        int split = rest.indexOf(' ');
        String key = split > 0 ? rest.substring(0, split) : rest;
        String value = split > 0 ? rest.substring(split + 1) : String("");
        key.toLowerCase();
        value.trim();
        bool ok = false;
        bool reboot = false;
        if (key == "tx") {
            ok = value.length() > 0 && setTxPower((int8_t)value.toInt());
        } else if (key == "role") {
            value.toLowerCase();
            if (value == "client" || value == "backbone") {
                setStationary(value == "backbone");
                ok = true;
            }
        } else if (key == "power") {
            value.toLowerCase();
            if (value == "save" || value == "full") ok = settings.setPowerSave(value == "save");
        } else if (key == "region") {
            int region = regionFromName(value.c_str());
            if (region >= 0) {
                ok = settings.setRegion((uint8_t)region);
                reboot = ok && settings.region() != settings.activeRegion();
            }
        } else {
            out["err"] = "unknown setting";
            String json;
            serializeJson(out, json);
            return json;
        }
        if (!ok) out["err"] = "bad value";
        else {
            out["ok"] = true;
            out["key"] = key;
            if (reboot) out["reboot"] = true;
        }
    } else if (cmd == "probe") {
        // Start "who hears me?" there; read the answers later with "heard"
        bool ok = probeNeighbours();
        out["ok"] = ok;
        if (ok) out["s"] = (probeWindowMs() + 999) / 1000;
        else out["err"] = probeRunning() ? "running" : "too soon";
    } else if (cmd == "heard") {
        // Last "who hears me?" answers, best first: [name, SNR there, SNR here]
        out["run"] = probeRunning();
        JsonArray list = out["n"].to<JsonArray>();
        const std::vector<ProbeResult>& results = lastProbeResults();
        for (size_t i = 0; i < results.size() && i < 10; i++) {
            JsonArray row = list.add<JsonArray>();
            row.add(results[i].address.getFullAddress());
            row.add((int)lroundf(results[i].theirSnr));
            row.add((int)lroundf(results[i].ourSnr));
        }
        if (results.size() > 10) out["more"] = results.size() - 10;
    } else if (cmd == "routes") {
        JsonArray list = out["r"].to<JsonArray>();
        for (const auto& r : staticRoutes.routes()) list.add(r.pattern + ">" + r.via);
        out["used"] = getNetworkStats().staticRouted;
    } else if (cmd == "route") {
        // "route <pattern> <via>" sets, "route del <pattern>" removes
        int split = rest.indexOf(' ');
        String first = split > 0 ? rest.substring(0, split) : rest;
        String second = split > 0 ? rest.substring(split + 1) : String("");
        second.trim();
        bool ok = first == "del" ? removeStaticRoute(second) : addStaticRoute(first, second);
        if (ok) out["ok"] = true;
        else out["err"] = "bad route";
    } else if (cmd == "filter") {
        // "filter" shows; "filter block x@y", "filter public on", "filter clear"
        // change (backbone filtering, RealMeshBackboneFilter.h)
        if (rest.length()) {
            RealMeshBackboneFilter f = backboneFilter();
            if (f.command(rest)) {
                setBackboneFilter(f);
                out["ok"] = true;
            } else {
                out["err"] = "bad filter";
            }
        }
        const RealMeshBackboneFilter& f = backboneFilter();
        out["t"] = f.serialize().substring(0, 4);   // public, channels, traces, announces
        JsonArray list = out["s"].to<JsonArray>();
        for (const auto& s : f.senders()) list.add(s);
        NetworkStats stats = getNetworkStats();
        out["fs"] = stats.filteredSenders;
        out["ft"] = stats.filteredTypes;
        if (!isBackbone()) out["client"] = true;    // the filter waits until it is a backbone node
    } else if (cmd == "board") {
        // "board" shows; "board on|off|sr|en|days N|del N|clear" changes
        // the bulletin board (RealMeshBbs.h)
        if (rest.length()) {
            if (boardCommand(rest)) out["ok"] = true;
            else out["err"] = "bad board command";
        }
        out["on"] = bbs.enabled;
        out["n"] = bbs.posts().size();
        out["lang"] = bbs.language == RealMeshBbs::ENGLISH ? "en" : "sr";
        out["days"] = bbs.maxAgeDays;
        out["a"] = bbs.answered;
        out["r"] = bbs.refused;
    } else if (cmd == "archive") {
        // "archive" shows; "archive on|off|sub|all|sr|en|clear" changes the
        // archive of the public channel (RealMeshArchive.h)
        if (rest.length()) {
            if (archiveCommand(rest)) out["ok"] = true;
            else out["err"] = "bad archive command";
        }
        out["on"] = arc.enabled;
        out["n"] = arc.count();
        out["all"] = arc.scope == RealMeshArchive::EVERYTHING;
        out["lang"] = arc.language == RealMeshBbs::ENGLISH ? "en" : "sr";
        out["kb"] = (uint32_t)(arc.bytes() / 1024);
        out["a"] = arc.answered;
        out["r"] = arc.refused;
    } else if (cmd == "reboot") {
        rebootAtMs = millis() + 20000;   // time for the answer to arrive
        if (rebootAtMs == 0) rebootAtMs = 1;
        out["ok"] = true;
    } else {
        out["err"] = "unknown command";
    }
    String json;
    serializeJson(out, json);
    return json;
}

// ----------------------------------------------------------------------------
// Telemetry for the map (sent in announces)
// ----------------------------------------------------------------------------

NodeTelemetry RealMeshNode::ownTelemetry() {
    NodeTelemetry t;
    RealMeshBattery& battery = RealMeshBattery::instance();
    if (battery.present()) t.setBattery(battery.millivolts(), battery.percent());
#if SOC_TEMP_SENSOR_SUPPORTED
    t.setTemperature(temperatureRead());   // the chip's own sensor: a few degrees above the air
#endif
    RealMeshSettings& settings = RealMeshSettings::instance();
    if (settings.sharePosition() && settings.hasPosition()) {
        t.setPosition(settings.latitude(), settings.longitude());
    }
    t.setBbs(boardAnnounced());
    t.setArchive(archiveAnnounced());
    return t;
}

bool RealMeshNode::requestHistory() {
    if (!router || currentState != STATE_OPERATIONAL) return false;
    return router->requestHistory(true);
}

bool RealMeshNode::announceNow() {
    if (!router || currentState != STATE_OPERATIONAL) return false;
    // At most once every few minutes: each announce costs airtime on every node nearby
    if (lastAnnounce != 0 && millis() - lastAnnounce < RM_ANNOUNCE_MIN_GAP_MS) return false;
    bool sent = router->sendAnnounce();
    lastAnnounce = millis();
    return sent;
}

bool RealMeshNode::getNodeTelemetry(const NodeAddress& node, NodeTelemetry& out, uint32_t& heardMs) const {
    return router && router->getTelemetry(node, out, heardMs);
}

std::vector<RealMeshRouter::HeardTelemetry> RealMeshNode::getHeardTelemetry() const {
    if (!router) return {};
    return router->getHeardTelemetry();
}

// ----------------------------------------------------------------------------
// "Who hears me?" and static routes ("rmroutes" in NVS)
// ----------------------------------------------------------------------------

bool RealMeshNode::probeNeighbours() {
    if (!router || currentState == STATE_ERROR) return false;
    return router->probeNeighbours();
}

const std::vector<ProbeResult>& RealMeshNode::lastProbeResults() const {
    static const std::vector<ProbeResult> none;
    return router ? router->getProbeResults() : none;
}

void RealMeshNode::prepareRestart() {
    if (router && isBackbone() && router->nameRegistryDue(millis() + RM_NAME_REFRESH_SAVE_MS)) saveNameRegistry();
    if (router && router->heldChanges() != heldSavedChanges) saveHeld();
    if (bbs.changed()) saveBoard();
    if (wps.changed()) saveWaypoints();
    if (arc.enabled) saveArchiveClock();
}

// ----------------------------------------------------------------------------
// Files in flash (LittleFS on the "spiffs" partition): written to a
// temporary name first, so a power cut never leaves half a file
// ----------------------------------------------------------------------------

static bool readBlob(const char* path, std::vector<uint8_t>& out) {
    File f = LittleFS.open(path, "r");
    if (!f) return false;
    size_t size = f.size();
    if (size > 32768) { f.close(); return false; }
    out.resize(size);
    size_t got = size ? f.read(out.data(), size) : 0;
    f.close();
    return got == size;
}

static bool writeBlob(const char* path, const std::vector<uint8_t>& data) {
    String temp = String(path) + ".new";
    File f = LittleFS.open(temp, "w");
    if (!f) return false;
    size_t wrote = data.empty() ? 0 : f.write(data.data(), data.size());
    f.close();
    if (wrote != data.size()) { LittleFS.remove(temp); return false; }
    LittleFS.remove(path);
    return LittleFS.rename(temp, path);
}

// ----------------------------------------------------------------------------
// Held messages (store and forward) kept across a restart
// ----------------------------------------------------------------------------

void RealMeshNode::loadHeld() {
    if (!filesReady || !router) return;
    std::vector<uint8_t> blob;
    if (!readBlob("/held.bin", blob)) return;
    size_t kept = router->importHeld(blob, millis());
    heldSavedChanges = router->heldChanges();
    if (kept) logEvent("INFO", "Store and forward: " + String((unsigned)kept) + " messages kept from before the restart");
}

void RealMeshNode::saveHeld() {
    heldSavedAtMs = millis();
    if (!router) return;
    heldSavedChanges = router->heldChanges();
    if (!filesReady) return;
    if (!writeBlob("/held.bin", router->exportHeld(millis()))) logEvent("WARN", "Could not save held messages");
}

// ----------------------------------------------------------------------------
// Bulletin board (RealMeshBbs.h)
// ----------------------------------------------------------------------------

static bool boardOn = false;   // read by ownTelemetry(), which is static

bool RealMeshNode::boardAnnounced() { return boardOn; }

void RealMeshNode::loadBoard() {
    bbs.owner = getOwnAddress().getFullAddress();
    std::vector<uint8_t> blob;
    if (filesReady && readBlob("/bbs.bin", blob)) bbs.deserialize(blob, millis());
    boardLoadedAtMs = millis();
    boardOn = bbs.enabled;
    if (bbs.enabled) {
        logEvent("INFO", "Bulletin board on, " + String((unsigned)bbs.posts().size()) + " posts");
    }
}

void RealMeshNode::saveBoard() {
    boardSavedAtMs = millis();
    bbs.markSaved();
    if (!filesReady) return;
    if (!writeBlob("/bbs.bin", bbs.serialize(millis()))) {
        logEvent("WARN", "Could not save the board");
        return;
    }
    // The real time of this save (0 when unknown): the ages just written are
    // as of then, and the time since is added once the time is known again
    Preferences prefs;
    if (!prefs.begin("rmtime", false)) return;
    prefs.putUInt("bbs", clk.now(millis()));
    prefs.end();
}

bool RealMeshNode::serveBoard(const ReceivedMessage& message) {
    if (!bbs.enabled || message.isPublic || message.channel.length() || message.fromHistory) return false;
    RealMeshBbs::Result r = bbs.handle(message.from, message.text, millis());
    if (r.answer.length()) {
        if (!sendMessage(message.from, r.answer)) {
            logEvent("WARN", "Board answer to " + message.from + " not sent: " + lastSendError);
        }
    }
    return r.command;
}

void RealMeshNode::setBoardEnabled(bool on) {
    bbs.owner = getOwnAddress().getFullAddress();
    bool was = bbs.enabled;
    bbs.setEnabled(on);
    boardOn = bbs.enabled;
    saveBoard();
    if (was != on) {
        logEvent("INFO", String("Bulletin board ") + (on ? "on" : "off"));
        announceNow();   // so nearby nodes see the change (rate-limited)
    }
}

void RealMeshNode::setBoardLanguage(RealMeshBbs::Language language) {
    bbs.setLanguage(language);
    saveBoard();
}

void RealMeshNode::setBoardMaxAgeDays(uint8_t days) {
    bbs.setMaxAgeDays(days);
    bbs.expire(millis());
    saveBoard();
}

bool RealMeshNode::removeBoardPost(uint16_t id) {
    bool removed = bbs.remove(id);
    if (removed) saveBoard();
    return removed;
}

bool RealMeshNode::boardCommand(const String& argsIn) {
    String args = argsIn;
    args.trim();
    args.toLowerCase();
    int space = args.indexOf(' ');
    String word = space > 0 ? args.substring(0, space) : args;
    String value = space > 0 ? args.substring(space + 1) : String("");
    value.trim();
    if (word == "on" || word == "off") {
        if (value.length()) return false;
        setBoardEnabled(word == "on");
        return true;
    }
    if (word == "sr" || word == "en") {
        if (value.length()) return false;
        setBoardLanguage(word == "en" ? RealMeshBbs::ENGLISH : RealMeshBbs::SERBIAN);
        return true;
    }
    if (word == "days") {
        long d = value.toInt();
        if (value != "0" && (d <= 0 || d > 255)) return false;
        setBoardMaxAgeDays((uint8_t)d);
        return true;
    }
    if (word == "del") {
        long id = value.toInt();
        return id > 0 && id <= 0xFFFF && removeBoardPost((uint16_t)id);
    }
    if (word == "clear" && !value.length()) {
        clearBoard();
        return true;
    }
    return false;
}

void RealMeshNode::clearBoard() {
    bbs.clear();
    saveBoard();
}

// ----------------------------------------------------------------------------
// Archive of the public channel (RealMeshArchive.h): two segment files in
// LittleFS, settings and the archive clock in NVS ("rmarc")
// ----------------------------------------------------------------------------

namespace {

class LittleFsArchiveStorage : public ArchiveStorage {
public:
    size_t size(uint8_t s) override {
        s &= 1;
        if (!known[s]) {
            File f = LittleFS.open(path(s), "r");
            sizes[s] = f ? f.size() : 0;
            if (f) f.close();
            known[s] = true;
        }
        return sizes[s];
    }
    size_t read(uint8_t s, size_t offset, uint8_t* buffer, size_t n) override {
        s &= 1;
        if (offset >= size(s)) return 0;
        // One reader per segment stays open: a query reads every record in turn
        if (!readers[s]) readers[s] = LittleFS.open(path(s), "r");
        if (!readers[s] || !readers[s].seek(offset)) return 0;
        return readers[s].read(buffer, n);
    }
    bool append(uint8_t s, const uint8_t* data, size_t n) override {
        s &= 1;
        size(s);
        if (readers[s]) readers[s].close();
        File f = LittleFS.open(path(s), "a");
        if (!f) return false;
        size_t wrote = f.write(data, n);
        f.close();
        known[s] = false;   // a short write may still have added something
        return wrote == n;
    }
    void erase(uint8_t s) override {
        s &= 1;
        if (readers[s]) readers[s].close();
        LittleFS.remove(path(s));
        sizes[s] = 0;
        known[s] = true;
    }

private:
    File readers[2];
    size_t sizes[2] = {0, 0};
    bool known[2] = {false, false};
    static const char* path(uint8_t s) { return s ? "/arc1.bin" : "/arc0.bin"; }
};

}  // namespace

static bool archiveOn = false;   // read by ownTelemetry(), which is static

bool RealMeshNode::archiveAnnounced() { return archiveOn; }

void RealMeshNode::loadArchive() {
    Preferences prefs;
    uint32_t clock = 0;
    if (prefs.begin("rmarc", true)) {
        arc.enabled = prefs.getBool("on", false);
        arc.scope = prefs.getUChar("scope", 0) ? RealMeshArchive::EVERYTHING : RealMeshArchive::OWN_SUBDOMAIN;
        arc.language = prefs.getUChar("lang", 0) ? RealMeshBbs::ENGLISH : RealMeshBbs::SERBIAN;
        clock = prefs.getUInt("clock", 0);
        arcSavedUnix = prefs.getUInt("unix", 0);
        prefs.end();
    }
    arc.ownSubdomain = getOwnAddress().subdomain;
    arc.ownSubdomain.toLowerCase();
    if (filesReady) {
        arcStorage = new LittleFsArchiveStorage();
    } else {
        // No file system: a small archive in RAM until the next restart
        arcStorage = new MemoryArchiveStorage();
        arc.segmentBytes = 8 * 1024;
    }
    arc.begin(arcStorage, clock, millis());
    arcLoadedAtMs = millis();
    archiveOn = arc.enabled;
    archiveClockSavedAtMs = millis();
    if (arc.enabled) logEvent("INFO", "Archive on, " + String((unsigned long)arc.count()) + " messages");
}

void RealMeshNode::saveArchiveSettings() {
    Preferences prefs;
    if (!prefs.begin("rmarc", false)) return;
    prefs.putBool("on", arc.enabled);
    prefs.putUChar("scope", arc.scope == RealMeshArchive::EVERYTHING ? 1 : 0);
    prefs.putUChar("lang", arc.language == RealMeshBbs::ENGLISH ? 1 : 0);
    prefs.end();
}

void RealMeshNode::saveArchiveClock() {
    archiveClockSavedAtMs = millis();
    Preferences prefs;
    if (!prefs.begin("rmarc", false)) return;
    prefs.putUInt("clock", arc.clock(millis()));
    prefs.putUInt("unix", clk.now(millis()));   // 0 when the time is not known
    prefs.end();
}

bool RealMeshNode::serveArchive(const ReceivedMessage& message) {
    if (!arc.enabled || message.isPublic || message.channel.length() || message.fromHistory) return false;
    RealMeshArchive::Result r = arc.handle(message.from, message.text, millis());
    if (r.answer.length() && !sendMessage(message.from, r.answer)) {
        logEvent("WARN", "Archive answer to " + message.from + " not sent: " + lastSendError);
    }
    return r.command;
}

void RealMeshNode::setArchiveEnabled(bool on) {
    bool was = arc.enabled;
    arc.enabled = on;
    archiveOn = on;
    saveArchiveSettings();
    saveArchiveClock();
    if (was != on) {
        logEvent("INFO", String("Archive ") + (on ? "on" : "off"));
        announceNow();   // so nearby nodes see the change (rate-limited)
    }
}

void RealMeshNode::setArchiveScope(RealMeshArchive::Scope scope) {
    arc.scope = scope;
    saveArchiveSettings();
}

void RealMeshNode::setArchiveLanguage(RealMeshBbs::Language language) {
    arc.language = language;
    saveArchiveSettings();
}

void RealMeshNode::clearArchive() {
    arc.clear();
    logEvent("INFO", "Archive cleared");
}

bool RealMeshNode::archiveCommand(const String& argsIn) {
    String args = argsIn;
    args.trim();
    args.toLowerCase();
    if (args == "on" || args == "off") setArchiveEnabled(args == "on");
    else if (args == "sub" || args == "all") setArchiveScope(args == "all" ? RealMeshArchive::EVERYTHING : RealMeshArchive::OWN_SUBDOMAIN);
    else if (args == "sr" || args == "en") setArchiveLanguage(args == "en" ? RealMeshBbs::ENGLISH : RealMeshBbs::SERBIAN);
    else if (args == "clear") clearArchive();
    else return false;
    return true;
}

void RealMeshNode::loadNameRegistry() {
    Preferences prefs;
    if (!prefs.begin("rmnames", true)) return;
    size_t kept = router->loadNameRegistry(prefs.getString("list", ""));
    prefs.end();
    if (kept) logEvent("INFO", "Name registry: " + String(kept) + " names kept from before the restart");
}

void RealMeshNode::saveNameRegistry() {
    Preferences prefs;
    if (prefs.begin("rmnames", false)) {
        prefs.putString("list", router->saveNameRegistry());
        prefs.end();
    }
    router->nameRegistrySaved(millis());   // even on failure: don't retry every loop
}

void RealMeshNode::loadStaticRoutes() {
    Preferences prefs;
    if (!prefs.begin("rmroutes", true)) return;
    staticRoutes.deserialize(prefs.getString("list", ""));
    prefs.end();
}

void RealMeshNode::saveStaticRoutes() {
    Preferences prefs;
    if (!prefs.begin("rmroutes", false)) return;
    prefs.putString("list", staticRoutes.serialize());
    prefs.end();
}

void RealMeshNode::loadPriorities() {
    Preferences prefs;
    if (!prefs.begin("rmprio", true)) return;
    String text = prefs.getString("p", "");
    prefs.end();
    if (text.length() && router) router->setPriorities(RealMeshPriorities::deserialize(text));
}

const RealMeshPriorities& RealMeshNode::priorities() const {
    static const RealMeshPriorities defaults;
    return router ? router->getPriorities() : defaults;
}

void RealMeshNode::setPriorities(const RealMeshPriorities& p) {
    if (!router) return;
    router->setPriorities(p);
    Preferences prefs;
    if (!prefs.begin("rmprio", false)) return;
    prefs.putString("p", router->getPriorities().serialize());
    prefs.end();
    logEvent("INFO", "Priorities: " + router->getPriorities().serialize());
}

void RealMeshNode::loadQuickMessages() {
    Preferences prefs;
    if (!prefs.begin("rmquick", true)) return;
    String text = prefs.getString("q", "");
    prefs.end();
    quick = RealMeshQuickMessages::deserialize(text);
}

void RealMeshNode::setQuickMessages(const RealMeshQuickMessages& q) {
    quick = q;
    Preferences prefs;
    if (!prefs.begin("rmquick", false)) return;
    if (quick.isDefault()) prefs.remove("q");
    else prefs.putString("q", quick.serialize());
    prefs.end();
    logEvent("INFO", "Quick messages: " + String((unsigned)quick.size()));
}

// ----------------------------------------------------------------------------
// Waypoints and neighbour info (0.15.0)
// ----------------------------------------------------------------------------

uint32_t RealMeshNode::sendSystemText(const String& to, const String& text) {
    lastSendError = "";
    if (!router || currentState == STATE_ERROR) {
        lastSendError = "node not running";
        return 0;
    }
    if (nameTakenInfo.taken) {
        lastSendError = "name taken: pick another name";
        return 0;
    }
    NodeAddress everyone;
    if (isPublicTarget(to) || to.isEmpty()) {
        if (text.length() > router->maxMessageLength(everyone)) {
            lastSendError = "too long";
            return 0;
        }
        uint32_t id = router->sendPublicMessage(text);   // not put in the archive
        if (!id) lastSendError = "message refused";
        return id;
    }
    if (to.startsWith("#")) {
        String name = to.substring(1);
        if (channels.find(name) < 0) {
            lastSendError = "unknown channel " + to;
            return 0;
        }
        if (text.length() > router->maxMessageLength(everyone, true)) {
            lastSendError = "too long";
            return 0;
        }
        uint32_t id = router->sendChannelMessage(name, text);
        if (!id) lastSendError = "message refused";
        return id;
    }
    NodeAddress target = parseAddress(to);
    if (!target.isValid()) {
        lastSendError = "invalid address, use name@subdomain";
        return 0;
    }
    if (target.getFullAddress() == ownAddress.getFullAddress()) {
        lastSendError = "that is this node's own address";
        return 0;
    }
    bool encrypt = RealMeshSettings::instance().encryptDirect() && keys.ready();
    if (text.length() > router->maxMessageLength(target, encrypt)) {
        lastSendError = "too long";
        return 0;
    }
    uint32_t id = router->sendDirectMessage(target, text, encrypt);
    if (!id) lastSendError = "message refused";
    return id;
}

uint32_t RealMeshNode::sendWaypoint(RealMeshWaypoint& w) {
    lastSendError = "";
    wps.owner = ownAddress.getFullAddress();
    w.author = wps.owner;
    if (isPublicTarget(w.to)) w.to = "";
    w.name.trim();
    w.note.trim();
    String problem = RealMeshWaypointText::problem(w);
    if (problem.length()) {
        lastSendError = problem;
        return 0;
    }
    uint32_t nowUnix = clk.now(millis());
    if (w.expires && nowUnix && w.expires <= nowUnix) {
        lastSendError = "Expiry is in the past";
        return 0;
    }
    const RealMeshWaypoint* existing = w.id ? wps.get(w.author, w.id) : nullptr;
    if (!existing && wps.countBy(w.author) >= RealMeshWaypointStore::MAX_PER_AUTHOR) {
        lastSendError = "At most 8 own waypoints: delete one first";
        return 0;
    }
    if (!w.id) w.id = wps.freeId((uint16_t)esp_random());
    uint32_t id = sendSystemText(w.to, RealMeshWaypointText::encode(w));
    if (!id) return 0;
    w.heardAtMs = millis();
    wps.put(w, nowUnix);
    if (waypointCallback) waypointCallback(w, false);
    logEvent("INFO", "Waypoint " + RealMeshWaypointText::hex4(w.id) + " \"" + w.name + "\" sent");
    return id;
}

uint32_t RealMeshNode::deleteWaypoint(uint16_t id) {
    lastSendError = "";
    wps.owner = ownAddress.getFullAddress();
    const RealMeshWaypoint* w = wps.get(wps.owner, id);
    if (!w) {
        lastSendError = "No own waypoint with that id";
        return 0;
    }
    RealMeshWaypoint gone = *w;
    uint32_t sent = sendSystemText(gone.to, RealMeshWaypointText::encodeDelete(id));
    if (!sent) return 0;
    wps.remove(gone.author, id);
    if (waypointCallback) waypointCallback(gone, true);
    return sent;
}

bool RealMeshNode::handleWaypointText(const ReceivedMessage& message) {
    RealMeshWaypoint w;
    RealMeshWaypointText::Kind kind = RealMeshWaypointText::parse(message.text, w);
    if (kind == RealMeshWaypointText::BAD || kind == RealMeshWaypointText::NOT_WAYPOINT) {
        logEvent("WARNING", "Bad waypoint text from " + message.from);
        return true;
    }
    wps.owner = ownAddress.getFullAddress();
    w.author = message.from;
    w.to = message.channel.length() ? "#" + message.channel : message.isPublic ? String("") : ownAddress.getFullAddress();
    w.heardAtMs = millis();
    if (kind == RealMeshWaypointText::DELETE) {
        const RealMeshWaypoint* had = wps.get(w.author, w.id);
        if (had) {
            RealMeshWaypoint gone = *had;
            wps.remove(w.author, w.id);
            if (waypointCallback) waypointCallback(gone, true);
        }
        return true;
    }
    RealMeshWaypointStore::Result r = wps.put(w, clk.now(millis()));
    if (r == RealMeshWaypointStore::ADDED || r == RealMeshWaypointStore::UPDATED) {
        if (waypointCallback) waypointCallback(w, false);
    } else if (r == RealMeshWaypointStore::DELETED) {
        if (waypointCallback) waypointCallback(w, true);
    } else if (r == RealMeshWaypointStore::REFUSED) {
        logEvent("WARNING", "Waypoint from " + message.from + " not kept (limit reached)");
    }
    return true;
}

void RealMeshNode::loadWaypoints() {
    wps.owner = ownAddress.getFullAddress();
    std::vector<uint8_t> blob;
    if (filesReady && readBlob("/waypoints.txt", blob)) {
        wps.deserialize(String((const char*)blob.data(), blob.size()), millis());
    }
    Preferences prefs;
    if (prefs.begin("rmnb", true)) {
        nbGuard.enabled = prefs.getBool("on", true);
        prefs.end();
    }
    if (wps.all().size()) logEvent("INFO", String((unsigned)wps.all().size()) + " waypoints loaded");
}

void RealMeshNode::saveWaypoints() {
    waypointsSavedAtMs = millis();
    if (!filesReady) return;
    wps.markSaved();
    String text = wps.serialize();
    std::vector<uint8_t> blob((const uint8_t*)text.c_str(), (const uint8_t*)text.c_str() + text.length());
    if (!writeBlob("/waypoints.txt", blob)) logEvent("WARNING", "Waypoints not saved");
}

void RealMeshNode::setNeighbourInfoEnabled(bool on) {
    nbGuard.enabled = on;
    Preferences prefs;
    if (prefs.begin("rmnb", false)) {
        if (on) prefs.remove("on");
        else prefs.putBool("on", false);
        prefs.end();
    }
}

RealMeshNeighbourInfo::Answer RealMeshNode::ownNeighbours() const {
    RealMeshNeighbourInfo::Answer a;
    a.backbone = isBackbone();
    if (!router) return a;
    uint32_t now = millis();
    for (const KnownNode& n : router->getKnownNodes()) {
        if (n.hops != 1) continue;
        uint32_t age = now - n.lastHeardMs;
        if (age > RealMeshNeighbourInfo::MAX_AGE_MS) continue;
        RealMeshNeighbourInfo::Entry e;
        e.address = n.address.getFullAddress();
        float snr = n.snr * 10.0f;
        e.snrTenths = (int16_t)(snr < -500 ? -500 : snr > 500 ? 500 : snr + (snr >= 0 ? 0.5f : -0.5f));
        e.rssi = n.rssi > 0 ? 0 : n.rssi < -200 ? -200 : n.rssi;
        e.ageMin = (uint16_t)(age / 60000UL);
        a.entries.push_back(e);
    }
    return a;
}

uint32_t RealMeshNode::askNeighbours(const String& address) {
    NodeAddress target = parseAddress(address);
    if (!target.isValid()) {
        lastSendError = "invalid address, use name@subdomain";
        return 0;
    }
    return sendSystemText(target.getFullAddress(), RealMeshNeighbourInfo::question());
}

bool RealMeshNode::handleNeighbourText(const ReceivedMessage& message) {
    // Only direct messages: a question on svet would make every node answer
    if (message.isPublic || message.channel.length() || message.fromHistory) return true;
    if (RealMeshNeighbourInfo::isQuestion(message.text)) {
        if (!nbGuard.allow(message.from, millis())) return true;
        RealMeshNeighbourInfo::Answer own = ownNeighbours();
        uint32_t id = sendSystemText(message.from, RealMeshNeighbourInfo::answer(own.backbone, own.entries));
        if (!id) logEvent("WARNING", "Neighbour info for " + message.from + " not sent: " + lastSendError);
        return true;
    }
    RealMeshNeighbourInfo::Answer answer;
    if (RealMeshNeighbourInfo::parseAnswer(message.text, answer)) {
        if (neighbourInfoCallback) neighbourInfoCallback(message.from, answer);
    } else {
        logEvent("WARNING", "Bad neighbour info from " + message.from);
    }
    return true;
}

uint32_t RealMeshNode::sendQuick(const String& text, const String& to) {
    return to.isEmpty() ? sendPublicMessage(text) : sendMessage(to, text);
}

void RealMeshNode::loadBackboneFilter() {
    Preferences prefs;
    if (!prefs.begin("rmfilt", true)) return;
    String text = prefs.getString("f", "");
    prefs.end();
    if (text.length() && router) router->setBackboneFilter(RealMeshBackboneFilter::deserialize(text));
}

const RealMeshBackboneFilter& RealMeshNode::backboneFilter() const {
    static const RealMeshBackboneFilter none;
    return router ? router->getBackboneFilter() : none;
}

void RealMeshNode::setBackboneFilter(const RealMeshBackboneFilter& f) {
    if (!router) return;
    router->setBackboneFilter(f);
    Preferences prefs;
    if (!prefs.begin("rmfilt", false)) return;
    prefs.putString("f", f.serialize());
    prefs.end();
    logEvent("INFO", "Backbone filter: " + f.serialize());
}

bool RealMeshNode::addStaticRoute(const String& pattern, const String& via) {
    if (!staticRoutes.set(pattern, via)) return false;
    saveStaticRoutes();
    logEvent("INFO", "Static route: " + pattern + " via " + via);
    return true;
}

bool RealMeshNode::removeStaticRoute(const String& pattern) {
    if (!staticRoutes.remove(pattern)) return false;
    saveStaticRoutes();
    return true;
}

void RealMeshNode::clearStaticRoutes() {
    staticRoutes.clear();
    saveStaticRoutes();
}

// ----------------------------------------------------------------------------
// Real time (RealMeshClock.h)
// ----------------------------------------------------------------------------

void RealMeshNode::loadTime() {
    Preferences prefs;
    if (prefs.begin("rmtime", true)) {
        clk.setTimeZone(prefs.getShort("tz", 0));
        boardSavedUnix = prefs.getUInt("bbs", 0);
        prefs.end();
    }
}

bool RealMeshNode::setTime(uint32_t utc, RealMeshClock::Source source) {
    if (!clk.set(utc, millis(), source)) return false;
    logEvent("INFO", String("Time set from ") + RealMeshClock::sourceName(source) + ": " + clk.text(millis()));
    timeLearnt();
    return true;
}

bool RealMeshNode::setTimeZone(int minutes) {
    if (!clk.setTimeZone(minutes)) return false;
    Preferences prefs;
    if (prefs.begin("rmtime", false)) {
        prefs.putShort("tz", (int16_t)minutes);
        prefs.end();
    }
    return true;
}

void RealMeshNode::onTimeHeard(const NodeAddress& from, uint32_t utc, uint8_t stratum, uint8_t hops) {
    RealMeshClock::Heard h = clk.heard(utc, stratum, millis(), hops);
    if (h == RealMeshClock::TAKEN) {
        logEvent("INFO", "Time from " + from.getFullAddress() + ": " + clk.text(millis()));
        timeLearnt();
    } else if (h == RealMeshClock::TOO_FAR) {
        logEvent("WARN", "Time from " + from.getFullAddress() + " is far from ours, not taken");
    }
}

// The first time this boot that the time is known: the archive and the
// board get the minutes the node was switched off
void RealMeshNode::timeLearnt() {
    if (timeCaughtUp) return;
    timeCaughtUp = true;
    uint32_t nowMs = millis();
    uint32_t nowUnix = clk.now(nowMs);
    uint32_t arcMissed = RealMeshClock::catchUpMinutes(arcSavedUnix, nowUnix, (nowMs - arcLoadedAtMs) / 60000UL);
    if (arcMissed) {
        arc.advance(arcMissed);
        caughtUpMin = arcMissed;
    }
    if (arc.enabled || arcMissed) saveArchiveClock();
    uint32_t boardMissed = RealMeshClock::catchUpMinutes(boardSavedUnix, nowUnix, (nowMs - boardLoadedAtMs) / 60000UL);
    if (boardMissed && !bbs.posts().empty()) {
        bbs.advance(boardMissed, nowMs);
        saveBoard();
    }
    if (boardMissed > caughtUpMin) caughtUpMin = boardMissed;
    if (caughtUpMin) logEvent("INFO", "Was off for about " + String((unsigned long)caughtUpMin) + " min: ages updated");
}
