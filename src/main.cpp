#include <Arduino.h>
#include <SPI.h>
#include <GxEPD2_BW.h>
#include <GxEPD2_3C.h>
#include <Fonts/FreeMonoBold9pt7b.h>
#include "RealMeshTypes.h"
#include "RealMeshNode.h"
#include "RealMeshDisplay.h"
#include "RealMeshMobileAPI.h"
#include "RealMeshSettings.h"
#include "RealMeshBattery.h"
#include "RealMeshMqtt.h"
#include "RealMeshConfig.h"
#include <ArduinoJson.h>
#include <algorithm>
#include <esp_random.h>
#include <esp_gap_ble_api.h>

// Display is managed through displayManager

// ============================================================================
// Global Variables
// ============================================================================

RealMeshNode* meshNode;
RealMeshAPI* mobileAPI;
String inputBuffer = "";
bool cliActive = false;

// Enhanced managers (declared in RealMeshDisplay.cpp)
extern RealMeshDisplayManager* displayManager;
extern RealMeshLEDManager* ledManager;  
extern RealMeshButtonManager* buttonManager;

// ============================================================================
// Function Declarations
// ============================================================================

void processCLI();
void processCommand(const String& command);
void showHelp();
void showStatus();
void changeName(const String& args);
void changeType(const String& args);
void changePower(const String& args);
void updatePowerMode();
void controlWiFi(const String& args);
void controlBluetooth(const String& args);
void controlLED(const String& args);
void controlScreen(const String& args);
void sendMessage(const String& args, uint8_t priority = 0);
void controlPriorities(const String& args);
void controlFilter(const String& args);
void controlBoard(const String& args);
void controlArchive(const String& args);
void controlTime(const String& args);
void controlQuick(const String& args);
void controlWaypoints(const String& args);
void controlNeighbours(const String& args);
void controlPacketLog(const String& args);
bool packetLogLive = false;   // "log live": print each packet as it is logged
void showQuickView();
void quickLongPress();
void updateDisplayNeighbours();

// The quick message screen's button logic (RealMeshQuickMessages.h)
RealMeshQuickMenu quickMenu;
void broadcastMessage(const String& message);
void scanNetwork();
void controlPin(const String& args);
void rebootDevice();
void controlMqtt(const String& args);
void showPrompt();
String formatUptime(uint32_t seconds);

// ============================================================================
// Setup Function
// ============================================================================

void setup() {
  // A test script sends whole API commands (up to a 400-byte message) at once
  Serial.setRxBufferSize(2048);
  Serial.begin(115200);
  // Radio profile, transmit power, last position: needed before the radio starts
  RealMeshSettings::instance().load();
  delay(100);
  
  Serial.println("=== RealMesh Node Starting ===");
  
  // Initialize enhanced hardware managers
  displayManager = new RealMeshDisplayManager();
  ledManager = new RealMeshLEDManager();
  buttonManager = new RealMeshButtonManager();
  
  // Initialize display system
  if (!displayManager->begin()) {
    Serial.println("ERROR: Failed to initialize display manager");
    return;
  }
  
  // Initialize LED system
  ledManager->begin();
  ledManager->setHeartbeatEnabled(true);
  ledManager->flashSuccess(2); // Startup success indication
  
  // Initialize button system with callbacks
  buttonManager->begin();
  // Short press: next screen; on the quick message screen, the next text first
  buttonManager->setUSRPressCallback([]() {
    if (!displayManager) return;
    if (displayManager->getCurrentScreen() == SCREEN_QUICK && meshNode) {
      if (quickMenu.shortPress(meshNode->quickMessages().size()) == RealMeshQuickMenu::SHOW) {
        showQuickView();
        displayManager->updateContent();
        return;
      }
    }
    DisplayScreen next = (DisplayScreen)((displayManager->getCurrentScreen() + 1) % SCREEN_COUNT);
    if (next == SCREEN_QUICK) {
      quickMenu.enter();
      showQuickView();
    } else if (next == SCREEN_NODES) {
      updateDisplayNeighbours();
    }
    displayManager->nextScreen();
  });
  
  // Holding USR for 3 seconds sends an SOS to everyone
  buttonManager->setUSRHoldCallback(RM_SOS_HOLD_MS, []() {
    Serial.println("USR button held - SOS");
    if (!meshNode) return;
    String text = meshNode->buildSosText();
    uint32_t id = meshNode->sendSOS();
    if (displayManager) {
      displayManager->showTemporaryMessage(id ? "SOS poslat" : "SOS NIJE poslat",
        id ? text : meshNode->getLastSendError(), id ? DISPLAY_MSG_WARNING : DISPLAY_MSG_ERROR, 10000);
    }
    if (ledManager) {
      if (id) ledManager->flashWarning(6); else ledManager->flashError(3);
    }
    if (id && mobileAPI) {
      mobileAPI->notifySosSent(id, text);
    }
  });
  
  // Battery: measure now, then warn on the screen, the LED and the phone
  // when the level falls low or critical
  RealMeshBattery::instance().onLevelChange([](BatteryLevel level, uint8_t percent, uint32_t mv) {
    if (level != BATTERY_OK) {
      if (displayManager) {
        displayManager->showTemporaryMessage(level == BATTERY_CRITICAL ? "Baterija skoro prazna" : "Slaba baterija",
          String(percent) + "% (" + String(mv / 1000.0f, 2) + " V). Napuni uredjaj.",
          level == BATTERY_CRITICAL ? DISPLAY_MSG_ERROR : DISPLAY_MSG_WARNING, 15000);
      }
      if (ledManager) ledManager->flashWarning(3);
    }
    if (mobileAPI) mobileAPI->notifyBattery();
  });
  RealMeshBattery::instance().begin();
  displayManager->updateBatteryLevel();

  // Long press (1-3 s): send the quick message shown, or on the messages
  // screen answer the newest direct message; elsewhere the LED heartbeat
  buttonManager->setUSRLongPressCallback([]() {
    DisplayScreen screen = displayManager ? displayManager->getCurrentScreen() : SCREEN_HOME;
    if (screen == SCREEN_QUICK && meshNode) {
      quickLongPress();
      return;
    }
    if (screen == SCREEN_MESSAGES && meshNode) {
      String who = displayManager->newestDirectSender();
      if (who.isEmpty()) {
        displayManager->showTemporaryMessage("Nema kome", "Nema direktnih poruka za odgovor", DISPLAY_MSG_INFO, 4000);
        return;
      }
      quickMenu.setReplyTarget(who, millis());
      quickMenu.enter();
      showQuickView();
      displayManager->setCurrentScreen(SCREEN_QUICK);
      return;
    }
    Serial.println("USR button long press - toggle LED heartbeat");
    if (ledManager) {
      ledManager->setHeartbeatEnabled(!ledManager->isHeartbeatEnabled());
      Serial.println("LED heartbeat: " + String(ledManager->isHeartbeatEnabled() ? "ON" : "OFF"));
    }
  });
  
  // Initialize mesh node
  Serial.println("Initializing mesh node...");
  
  meshNode = new RealMeshNode();
  
  // Don't pass hardcoded names - let it load from storage or use stored desired names
  if (!meshNode->begin("", "")) {
    Serial.println("ERROR: Failed to initialize mesh node");
    if (displayManager) {
      displayManager->showTemporaryMessage("Error", "Node Init Failed", DISPLAY_MSG_ERROR, 10000);
    }
    if (ledManager) {
      ledManager->flashError(5);
    }
    return;
  }
  
  // Update display with node identity immediately after initialization
  if (displayManager && meshNode) {
    displayManager->setNodeName(meshNode->getOwnAddress().nodeId);
    displayManager->setNodeAddress(meshNode->getOwnAddress().getFullAddress());
    displayManager->setNodeType(meshNode->isBackbone() ? "Backbone" : "Client");
    Serial.printf("[DEBUG] Initial display update - nodeId: %s, fullAddress: %s\n", 
                  meshNode->getOwnAddress().nodeId.c_str(), 
                  meshNode->getOwnAddress().getFullAddress().c_str());
    
    // Force immediate display update to show the loaded node identity
    displayManager->updateContent();
    Serial.println("[DEBUG] Forced display update with loaded node identity");
  }
  
  // Set up mesh event callbacks (messages are wired below, once the
  // mobile API exists, so the display, the app and the LED all get them)
  meshNode->setOnNetworkEvent([](const String& event, const String& details) {
    Serial.println("🌐 Network: " + event + " - " + details);
    
    // Update display with network information
    if (displayManager && meshNode) {
      String uptime = formatUptime(millis() / 1000);
      displayManager->setNetworkInfo(meshNode->getKnownNodesCount(), uptime);
    }
  });
  
  meshNode->setOnStateChanged([](RealMeshNode::NodeState oldState, RealMeshNode::NodeState newState) {
    Serial.println("🔄 State changed from " + String(oldState) + " to " + String(newState));
    
    // Update node info on display
    if (displayManager && meshNode) {
      displayManager->setNodeName(meshNode->getOwnAddress().nodeId);
      displayManager->setNodeAddress(meshNode->getOwnAddress().getFullAddress());
      displayManager->setNodeType(meshNode->isBackbone() ? "Backbone" : "Client");
    }
  });
  
  // Initialize mobile API
  Serial.println("Initializing mobile API...");
  mobileAPI = new RealMeshAPI(meshNode);
  if (displayManager) {
    displayManager->setBlePin(RealMeshSettings::instance().blePin());
  }
  mobileAPI->setOnPairing([](RealMeshAPI::PairingEvent event) {
    if (!displayManager) return;
    char pin[8];
    snprintf(pin, sizeof(pin), "%06u", (unsigned)RealMeshSettings::instance().blePin());
    if (event == RealMeshAPI::PAIRING_SHOW_PIN) {
      displayManager->showTemporaryMessage("Upari telefon", String("PIN: ") + pin, DISPLAY_MSG_INFO, 30000);
    } else if (event == RealMeshAPI::PAIRING_OK) {
      displayManager->showTemporaryMessage("Telefon uparen", "", DISPLAY_MSG_SUCCESS, 3000);
    } else if (event == RealMeshAPI::PAIRING_FAILED) {
      displayManager->showTemporaryMessage("Uparivanje nije uspelo", String("PIN: ") + pin, DISPLAY_MSG_ERROR, 10000);
    }
  });
  
  // Received messages go to the app, the display and the LED
  meshNode->setOnMessageReceived([](const ReceivedMessage& message) {
    Serial.printf("📨 %s from %s (%d hops, RSSI %d): %s\n",
                  message.isPublic ? "Public message" : "Message", message.from.c_str(),
                  message.hops, message.rssi, message.text.c_str());
    
    if (mobileAPI) {
      mobileAPI->notifyMessageReceived(message);
    }
    if (!message.fromHistory) {   // a replayed old message was published when it was new
      String to = !message.channel.isEmpty() ? "#" + message.channel
                : message.isPublic ? String("svet") : meshNode->getOwnAddress().getFullAddress();
      RealMeshMqtt::instance().publishMessage(message.from, message.text, to, message.hops,
                                              message.rssi, message.snr, message.isEmergency);
    }
    
    if (displayManager) {
      // Public messages show as "svet: sender" so they can't be mistaken for personal ones
      String displayFrom = !message.channel.isEmpty() ? "#" + message.channel + ": " + message.from
                         : message.isPublic ? "svet: " + message.from : message.from;
      bool direct = message.channel.isEmpty() && !message.isPublic;
      displayManager->addMessage(displayFrom, message.text, true, direct ? message.from : String());
      if (!message.fromHistory) displayManager->showTemporaryMessage(message.isEmergency ? "EMERGENCY" : "New Message",
        "From: " + displayFrom, message.isEmergency ? DISPLAY_MSG_ERROR : DISPLAY_MSG_INFO, 5000);
    }
    
    if (ledManager) {
      ledManager->flashSuccess(2);
    }
  });
  
  // Personal messages report whether they arrived
  meshNode->setOnDeliveryUpdate([](uint32_t messageId, const String& to, const char* status) {
    bool failed = strcmp(status, "failed") == 0;
    Serial.printf("Message %08x to %s: %s\n", messageId, to.c_str(), status);
    if (mobileAPI) {
      mobileAPI->notifyDelivery(messageId, to, status);
    }
    if (displayManager && failed) {
      displayManager->showTemporaryMessage("Not delivered", "To: " + to, DISPLAY_MSG_WARNING, 5000);
    }
  });
  
  // Encryption keys: a changed key is worth a warning on the screen
  meshNode->setOnKeyEvent([](const String& peer, const String& event) {
    Serial.printf("Key %s: %s\n", event.c_str(), peer.c_str());
    if (mobileAPI) mobileAPI->notifyKeyEvent(peer, event);
    if (displayManager && event == "changed") {
      displayManager->showTemporaryMessage("Kljuc promenjen!", peer, DISPLAY_MSG_WARNING, 8000);
    }
  });

  // "Who hears me?" answers
  meshNode->setOnProbeDone([](const std::vector<ProbeResult>& results) {
    Serial.printf("Who hears me: %u neighbour(s)\n", (unsigned)results.size());
    for (const ProbeResult& r : results) {
      Serial.printf("  %s%s: hears us %d dBm / %.1f dB, we hear it %d dBm / %.1f dB\n",
                    r.address.getFullAddress().c_str(), r.backbone ? " (backbone)" : "",
                    r.theirRssi, r.theirSnr, r.ourRssi, r.ourSnr);
    }
    if (mobileAPI) mobileAPI->notifyProbe(results);
    if (displayManager) {
      displayManager->showTemporaryMessage("Ko me cuje", String(results.size()) + " suseda", DISPLAY_MSG_INFO, 5000);
    }
  });

  // Our name is held by another node: say so until it is changed
  meshNode->setOnNameTaken([](const RealMeshNode::NameTakenInfo& info) {
    Serial.printf("NAME TAKEN: %s is used by another node (told by %s). Pick another name with: name <new>\n",
                  meshNode->getOwnAddress().getFullAddress().c_str(), info.toldBy.c_str());
    if (mobileAPI) mobileAPI->notifyNameTaken(info);
    if (displayManager) {
      displayManager->showTemporaryMessage("Ime zauzeto!", "Promeni ime", DISPLAY_MSG_WARNING, 15000);
    }
  });

  // A node we couldn't reach is reachable again
  meshNode->setOnWaypoint([](const RealMeshWaypoint& w, bool deleted) {
    Serial.printf("WAYPOINT %s: %s %04x \"%s\" %.5f,%.5f\n", deleted ? "deleted" : "kept", w.author.c_str(), w.id,
                  w.name.c_str(), w.lat / 1e7, w.lon / 1e7);
    if (mobileAPI) mobileAPI->notifyWaypoint(w, deleted);
    bool own = meshNode && w.author == meshNode->getOwnAddress().getFullAddress();
    if (!deleted && !own && displayManager) {
      displayManager->showTemporaryMessage("Nova tacka", w.author + ": " + w.name, DISPLAY_MSG_INFO, 5000);
    }
  });
  meshNode->setOnPacketLogged([](const PacketLogEntry& e) {
    if (packetLogLive) Serial.println("PKT " + RealMeshPacketLog::line(e, millis()));
  });
  meshNode->setOnNeighbourInfo([](const String& from, const RealMeshNeighbourInfo::Answer& answer) {
    Serial.printf("NEIGHBOURS of %s (%s): %u\n", from.c_str(), answer.backbone ? "backbone" : "client",
                  (unsigned)answer.entries.size());
    for (const auto& e : answer.entries) {
      Serial.printf("  %-28s SNR %5.1f dB  RSSI %4d  %u min ago\n", e.address.c_str(), e.snrTenths / 10.0, e.rssi, e.ageMin);
    }
    if (mobileAPI) mobileAPI->notifyNeighbourInfo(from, answer);
  });
  meshNode->setOnRouteBack([](const String& address, uint8_t hops) {
    Serial.printf("ROUTE BACK: %s can be reached again\n", address.c_str());
    if (mobileAPI) mobileAPI->notifyRouteBack(address, hops);
  });

  // MQTT bridge (Home Assistant): messages from MQTT go out on the mesh
  RealMeshMqtt::instance().load();
  RealMeshMqtt::instance().setSendHandler([](const String& to, const String& text) -> String {
    if (!meshNode) return "node not running";
    return meshNode->sendMessage(to, text) ? String("") : meshNode->getLastSendError();
  });
  RealMeshMqtt::instance().setTelemetrySource([]() -> String {
    if (!meshNode) return String("");
    JsonDocument doc;
    RealMeshBattery& battery = RealMeshBattery::instance();
    if (battery.present()) {
      doc["bat"] = battery.percent();
      doc["mv"] = battery.millivolts();
    }
    NodeTelemetry own = RealMeshNode::ownTelemetry();
    if (own.hasTemperature()) doc["temp"] = own.temperature();
    NetworkStats stats = meshNode->getNetworkStats();
    doc["nodes"] = meshNode->getKnownNodesCount();
    doc["duty"] = stats.networkLoad;
    doc["held"] = stats.heldMessages;
    doc["role"] = meshNode->roleName();
    doc["up"] = millis() / 1000;
    doc["v"] = RM_FIRMWARE_VERSION;
    String json;
    serializeJson(doc, json);
    return json;
  });

  // Answers to admin commands this node sent
  meshNode->setOnAdminReply([](const String& from, uint16_t tag, const String& json) {
    Serial.printf("Admin answer #%u from %s: %s\n", tag, from.c_str(), json.c_str());
    if (mobileAPI) mobileAPI->notifyAdminReply(from, tag, json);
  });

  // Traceroute answers go to the serial console and the phone
  meshNode->setOnTraceResult([](uint32_t id, const NodeAddress& target, bool success,
                                const std::vector<TraceHop>& forward, const std::vector<TraceHop>& back) {
    if (!success) {
      Serial.printf("Trace %08x to %s: no answer\n", id, target.getFullAddress().c_str());
    } else {
      Serial.printf("Trace %08x to %s:\n  there:", id, target.getFullAddress().c_str());
      for (const TraceHop& h : forward) Serial.printf(" -> %s (%d dBm, %.1f dB)", meshNode->nameForShortId(h.id).c_str(), h.rssi, h.snr);
      Serial.print("\n  back: ");
      for (const TraceHop& h : back) Serial.printf(" -> %s (%d dBm, %.1f dB)", meshNode->nameForShortId(h.id).c_str(), h.rssi, h.snr);
      Serial.println();
    }
    if (mobileAPI) mobileAPI->notifyTrace(id, target, success, forward, back);
  });

  // Start BLE for mobile API by default
  // Use node's address if set, otherwise use last 4 characters of MAC address
  String deviceName;
  if (meshNode && meshNode->getOwnAddress().getFullAddress() != "@") {
    // Node has a custom address set - use it as device name
    deviceName = meshNode->getOwnAddress().getFullAddress();
  } else {
    // Fallback to MAC-based name
    uint64_t mac = ESP.getEfuseMac();
    char macStr[13];
    snprintf(macStr, sizeof(macStr), "%012llX", mac);
    // Take LAST 4 characters (2 bytes)
    deviceName = "RealMesh-" + String(&macStr[8]);
  }
  
  if (mobileAPI->beginBLE(deviceName)) {
    Serial.println("✅ BLE API ready");
    Serial.printf("   Device: %s\n", deviceName.c_str());
    
    // Update display with BLE info
    if (displayManager) {
      displayManager->setBluetoothInfo(deviceName, false);
      displayManager->showTemporaryMessage("BLE Ready", "Device: " + deviceName, DISPLAY_MSG_SUCCESS, 3000);
    }
    
    if (ledManager) {
      ledManager->flashSuccess(1);
    }
  } else {
    Serial.println("❌ BLE API failed");
    if (displayManager) {
      displayManager->showTemporaryMessage("Error", "BLE Failed", DISPLAY_MSG_ERROR, 5000);
    }
    if (ledManager) {
      ledManager->flashError(3);
    }
  }
  
  Serial.println("=== RealMesh Node Ready ===");
  Serial.println("CLI Commands available:");
  Serial.println("  help      - Show available commands");
  Serial.println("  status    - Show node status");
  Serial.println("  send <addr> <msg> - Send message (use 'svet' for public)");
  Serial.println("  important <addr> <msg> - Direct message that goes ahead of others");
  Serial.println("  prio [public|channel|direct|announce|cap <n> | reset] - Priorities by type");
  Serial.println("  filter [block|unblock <who@sub|@sub> | public|channels|traces|announces on|off | clear] - Backbone filter");
  Serial.println("  board [on|off|sr|en|days N|del N|clear] - Bulletin board others reach by direct message");
  Serial.println("  archive [on|off|sub|all|sr|en|clear|ask TEXT] - Archive of the public channel");
  Serial.println("  time [set UNIX|tz MINUTES]  - Real time (from the phone, the mesh or here)");
  Serial.println("  quick [add|set N|del N|reset|send N [addr]] - Quick messages the button sends");
  Serial.println("  wp [add <lat> <lon> <name>[ | note]|del <id>] - Waypoints (points on the map)");
  Serial.println("  nb [<addr>|on|off] - Neighbours: ask a node which nodes it hears");
  Serial.println("  log [N|on|off|clear|live|quiet] - Packet log: last packets heard, sent, dropped");
  Serial.println("  api <json>        - Run an app (BLE) command, answer on one line: API {...}");
  Serial.println("  events on|off     - Also print app notifications as EVT {...} lines");
  Serial.println("  echo on|off       - Echo typing and show the prompt (off for scripts)");
  Serial.println("  trace <addr>     - Show the path to a node and the signal on each hop");
  Serial.println("  broadcast <msg>   - Send to public channel");
  Serial.println("  scan      - Scan for nodes");
  Serial.println("  reboot    - Restart device");
  Serial.println("");
  Serial.println("Mobile API:");
  Serial.printf("  BLE: %s (ready for pairing)\n", deviceName.c_str());
  Serial.println("  WiFi: OFF (use 'wifi on' to enable)");
  Serial.println("");
  showPrompt();
  
  cliActive = true;
}

// ============================================================================
// Main Loop
// ============================================================================

void loop() {
  // Process hardware managers
  if (ledManager) {
    ledManager->loop();
  }
  
  if (buttonManager) {
    buttonManager->loop();
  }
  
  // Measure the battery now and then; the display shows the result
  RealMeshBattery::instance().loop();
  if (displayManager) {
    displayManager->updateBatteryLevel();
  }
  
  // Process CLI input
  if (cliActive) {
    processCLI();
  } else if (Serial.available()) {
    // If CLI not active due to setup failure, activate it manually
    Serial.println("\n=== RealMesh CLI Activated ===");
    showPrompt();
    cliActive = true;
    processCLI();
  }
  
  // Process mesh node operations
  if (meshNode) {
    meshNode->loop();
  }
  
  // Process mobile API
  if (mobileAPI) {
    mobileAPI->loop();
  }

  updatePowerMode();

  // MQTT bridge, once the node has its name
  if (meshNode && meshNode->getCurrentState() == RealMeshNode::STATE_OPERATIONAL) {
    RealMeshMqtt::instance().loop(meshNode->getOwnAddress().getFullAddress());
  } else {
    RealMeshMqtt::instance().loop("");
  }
  
  // The screen is redrawn when what it shows has changed (at most every
  // few seconds; button presses redraw at once)
  if (displayManager) {
    static uint32_t lastScreenData = 0;
    if (meshNode && millis() - lastScreenData > 5000) {
      lastScreenData = millis();
      showQuickView();
      updateDisplayNeighbours();
    }
    displayManager->refresh();
  }
  
  delay(10);
}

// ============================================================================
// CLI Functions
// ============================================================================

// Typed characters are echoed and a prompt is shown, unless "echo off" (for scripts)
bool cliEcho = true;

void processCLI() {
  while (Serial.available()) {
    char c = Serial.read();
    
    if (c == '\r' || c == '\n') {
      if (inputBuffer.length() > 0) {
        if (cliEcho) Serial.println();
        processCommand(inputBuffer);
        inputBuffer = "";
        if (cliEcho) showPrompt();
      } else if (cliEcho) {
        Serial.println();
        showPrompt();
      }
    } else if (c == '\b' || c == 127) { // Backspace
      if (inputBuffer.length() > 0) {
        inputBuffer.remove(inputBuffer.length() - 1);
        if (!cliEcho) continue;
        Serial.write('\b');
        Serial.write(' ');
        Serial.write('\b');
      }
    } else if ((uint8_t)c >= 32 && c != 127) { // Printable characters (UTF-8 bytes too)
      if (cliEcho) Serial.write(c); // Echo character
      if (inputBuffer.length() < 2048) inputBuffer += c;
    }
  }
}

void processCommand(const String& command) {
  if (command.length() == 0) return;
  
  String cmd = command;
  String args = "";
  
  int spaceIndex = command.indexOf(' ');
  if (spaceIndex > 0) {
    cmd = command.substring(0, spaceIndex);
    args = command.substring(spaceIndex + 1);
    args.trim();
  }
  
  cmd.toLowerCase();
  
  if (cmd == "help") {
    showHelp();
  } else if (cmd == "status") {
    showStatus();
  } else if (cmd == "name") {
    changeName(args);
  } else if (cmd == "type" || cmd == "role") {
    changeType(args);
  } else if (cmd == "power") {
    changePower(args);
  } else if (cmd == "region") {
    RealMeshSettings& settings = RealMeshSettings::instance();
    if (args.isEmpty()) {
      Serial.printf("Region: %s (%.3f MHz, up to %d dBm, %d%% of each hour)\n",
                    regionName(settings.activeRegion()), regionInfo(settings.activeRegion()).frequencyMHz,
                    regionInfo(settings.activeRegion()).maxTxPowerDbm, regionInfo(settings.activeRegion()).dutyPercent);
      Serial.print("Choices:");
      for (uint8_t r = 0; r < REGION_COUNT; r++) Serial.printf(" %s", regionName(r));
      Serial.println();
    } else {
      int r = regionFromName(args.c_str());
      if (r < 0 || !settings.setRegion((uint8_t)r)) {
        Serial.println("Unknown region: " + args);
      } else {
        Serial.printf("Region %s saved. Restart (reboot) to use it; every node in the network needs the same region.\n",
                      regionName(r));
      }
    }
  } else if (cmd == "wifi") {
    controlWiFi(args);
  } else if (cmd == "ble") {
    controlBluetooth(args);
  } else if (cmd == "led") {
    controlLED(args);
  } else if (cmd == "screen") {
    controlScreen(args);
  } else if (cmd == "send") {
    sendMessage(args);
  } else if (cmd == "important") {
    sendMessage(args, PRIORITY_IMPORTANT);
  } else if (cmd == "prio") {
    controlPriorities(args);
  } else if (cmd == "filter") {
    controlFilter(args);
  } else if (cmd == "board") {
    controlBoard(args);
  } else if (cmd == "archive") {
    controlArchive(args);
  } else if (cmd == "time") {
    controlTime(args);
  } else if (cmd == "quick") {
    controlQuick(args);
  } else if (cmd == "wp") {
    controlWaypoints(args);
  } else if (cmd == "nb") {
    controlNeighbours(args);
  } else if (cmd == "log") {
    controlPacketLog(args);
  } else if (cmd == "api") {
    // The phone's JSON API over the console, for test scripts:
    // api {"command":"status"}  ->  API {"success":true,...}
    if (!mobileAPI) {
      Serial.println("API {\"success\":false,\"error\":\"Mobile API not running\"}");
      return;
    }
    Serial.print("API ");
    Serial.println(mobileAPI->processJsonCommand(args));
  } else if (cmd == "events") {
    // events on: every notification the app would get is also printed as "EVT {json}"
    if (mobileAPI && (args == "on" || args == "off")) mobileAPI->setSerialEvents(args == "on");
    Serial.printf("Events on the console: %s\n", mobileAPI && mobileAPI->serialEventsOn() ? "on" : "off");
  } else if (cmd == "echo") {
    if (args == "on" || args == "off") cliEcho = args == "on";
    Serial.printf("Echo: %s\n", cliEcho ? "on" : "off");
  } else if (cmd == "broadcast") {
    broadcastMessage(args);
  } else if (cmd == "trace") {
    if (!meshNode) return;
    uint32_t id = meshNode->sendTrace(args);
    if (id) Serial.printf("Trace %08x sent to %s, waiting for the answer...\n", id, args.c_str());
    else Serial.println("Trace not sent: " + meshNode->getLastSendError());
  } else if (cmd == "range") {
    if (!mobileAPI) return;
    if (args == "stop") {
      String e = mobileAPI->stopRangeTest();
      if (!e.isEmpty()) Serial.println(e);
      return;
    }
    // range <addr> [count] [interval seconds]
    String a = args + " ";
    int s1 = a.indexOf(' ');
    String target = a.substring(0, s1);
    String rest = a.substring(s1 + 1);
    rest.trim();
    int count = 20, interval = 30;
    if (rest.length()) {
      int s2 = rest.indexOf(' ');
      count = rest.substring(0, s2 < 0 ? rest.length() : s2).toInt();
      if (s2 > 0) interval = rest.substring(s2 + 1).toInt();
    }
    String e = mobileAPI->startRangeTest(target, count > 0 ? count : 20, interval > 0 ? interval : 30);
    if (e.isEmpty()) Serial.printf("Range test to %s started\n", target.c_str());
    else Serial.println(e);
  } else if (cmd == "pin") {
    controlPin(args);
  } else if (cmd == "forget") {
    int n = mobileAPI ? mobileAPI->forgetPhones() : 0;
    Serial.printf("Forgot %d paired phone(s); each must enter the PIN again\n", n);
  } else if (cmd == "channel" || cmd == "channels") {
    if (!meshNode) return;
    int space = args.indexOf(' ');
    String action = space < 0 ? args : args.substring(0, space);
    String rest = space < 0 ? String("") : args.substring(space + 1);
    rest.trim();
    if (action == "add") {
      int sp = rest.indexOf(' ');
      String name = sp < 0 ? rest : rest.substring(0, sp);
      String keyText = sp < 0 ? String("") : rest.substring(sp + 1);
      if (name.startsWith("#")) name = name.substring(1);
      uint8_t key[RealMeshChannels::KEY_SIZE];
      bool haveKey = !keyText.isEmpty();
      if (haveKey && !RealMeshChannels::keyFromText(keyText, key)) {
        Serial.println("The key must be 22 characters (base64)");
      } else if (!meshNode->addChannel(name, haveKey ? key : nullptr)) {
        Serial.println("Not added: name must be 2-16 lowercase letters, digits, _ or -, at most 8 channels");
      } else {
        Serial.println("Channel #" + name + " ready. Send with: send #" + name + " <text>");
      }
    } else if (action == "remove") {
      if (rest.startsWith("#")) rest = rest.substring(1);
      Serial.println(meshNode->removeChannel(rest) ? "Channel removed" : "No such channel");
    } else {
      const RealMeshChannels& list = meshNode->channelList();
      if (list.count() == 0) Serial.println("No private channels. Add one: channel add <name> [key]");
      for (size_t i = 0; i < list.count(); i++) {
        Serial.printf("  #%s  key %s\n", list.at(i).name.c_str(), RealMeshChannels::keyToText(list.at(i).key).c_str());
      }
    }
  } else if (cmd == "admin") {
    if (!meshNode) return;
    int space = args.indexOf(' ');
    String action = space < 0 ? args : args.substring(0, space);
    String rest = space < 0 ? String("") : args.substring(space + 1);
    rest.trim();
    if (action == "add") {
      Serial.println(meshNode->addAdmin(rest) ? "Admin allowed: " + rest
                                               : String("Not added: use name@subdomain, at most 8 admins"));
    } else if (action == "remove") {
      Serial.println(meshNode->removeAdmin(rest) ? "Admin removed" : "Not on the list");
    } else if (action == "send") {
      int sp = rest.indexOf(' ');
      String target = sp < 0 ? rest : rest.substring(0, sp);
      String command = sp < 0 ? String("status") : rest.substring(sp + 1);
      uint16_t tag = meshNode->sendAdminCommand(target, command);
      if (tag) Serial.printf("Admin command #%u sent to %s\n", tag, target.c_str());
      else Serial.println("Not sent: " + meshNode->getLastSendError());
    } else {
      const RealMeshAdminList& list = meshNode->adminList();
      if (list.count() == 0) Serial.println("Nobody may administer this node remotely. Allow: admin add <name@subdomain>");
      for (size_t i = 0; i < list.count(); i++) Serial.println("  " + list.at(i));
    }
  } else if (cmd == "block" || cmd == "unblock") {
    String addr = args;
    addr.trim();
    if (addr.length() == 0) {
      const RealMeshBlockList& list = meshNode->blockList();
      if (list.count() == 0) Serial.println("Nobody is blocked. Block: block <name@subdomain>");
      for (size_t i = 0; i < list.count(); i++) Serial.println("  " + list.at(i));
      Serial.printf("%u messages hidden since start\n", (unsigned)meshNode->hiddenCount());
    } else if (cmd == "block") {
      Serial.println(meshNode->block(addr) ? "Blocked: " + addr + " (an SOS still gets through)"
                                           : String("Not blocked: use name@subdomain, at most 16"));
    } else {
      Serial.println(meshNode->unblock(addr) ? "Unblocked: " + addr : String("Not blocked: ") + addr);
    }
  } else if (cmd == "whohears" || cmd == "probe") {
    // Neighbours answer one by one in their own time slot; results print when done
    if (meshNode->probeRunning()) {
      Serial.println("Already asking, wait for the answers");
    } else if (meshNode->probeNeighbours()) {
      Serial.printf("Asking who hears us; answers within %u s\n", (unsigned)((meshNode->probeWindowMs() + 999) / 1000));
    } else {
      Serial.println("Asked less than a minute ago; try again later");
    }
  } else if (cmd == "route" || cmd == "routes") {
    String a = args;
    a.trim();
    int sp = a.indexOf(' ');
    String action = sp < 0 ? a : a.substring(0, sp);
    String rest = sp < 0 ? String("") : a.substring(sp + 1);
    rest.trim();
    if (action == "add") {
      int sp2 = rest.indexOf(' ');
      String pattern = sp2 < 0 ? rest : rest.substring(0, sp2);
      String via = sp2 < 0 ? String("") : rest.substring(sp2 + 1);
      via.trim();
      Serial.println(meshNode->addStaticRoute(pattern, via) ? "Route: " + pattern + " via " + via
                     : String("Not added: route add <*|@subdomain|name@subdomain> <neighbour name@subdomain>, at most 8"));
    } else if (action == "del" || action == "remove") {
      Serial.println(meshNode->removeStaticRoute(rest) ? "Route removed" : "No such route");
    } else if (action == "clear") {
      meshNode->clearStaticRoutes();
      Serial.println("Static routes cleared");
    } else {
      const RealMeshStaticRoutes& list = meshNode->staticRouteList();
      if (list.size() == 0) Serial.println("No static routes. Add: route add * <neighbour name@subdomain>");
      for (const auto& r : list.routes()) Serial.println("  " + r.pattern + " -> " + r.via);
      Serial.printf("%u messages sent along static routes since start\n", (unsigned)meshNode->getNetworkStats().staticRouted);
    }
  } else if (cmd == "history") {
    // Missed public messages arrive as ordinary messages, marked as old
    Serial.println(meshNode->requestHistory() ? "Asked a backbone node nearby for missed public messages"
                                              : "No backbone node nearby (or asked less than 30 s ago)");
  } else if (cmd == "mqtt") {
    controlMqtt(args);
  } else if (cmd == "map") {
    // What this node puts in its announces, and what it heard from others
    RealMeshSettings& settings = RealMeshSettings::instance();
    if (args == "share on" || args == "share off") {
      settings.setSharePosition(args == "share on");
      if (settings.sharePosition() && settings.hasPosition()) meshNode->announceNow();
    } else if (args == "announce") {
      Serial.println(meshNode->announceNow() ? "Announce queued" : "Announced a few minutes ago; try later");
    }
    Serial.printf("Position %s, %s\n",
                  settings.hasPosition() ? (String(settings.latitude(), 5) + ", " + String(settings.longitude(), 5)).c_str() : "not set",
                  settings.sharePosition() ? "shared in announces" : "not shared");
    uint32_t now = millis();
    for (const auto& h : meshNode->getHeardTelemetry()) {
      const NodeTelemetry& t = h.telemetry;
      Serial.printf("  %s:", h.address.getFullAddress().c_str());
      if (t.hasBattery()) Serial.printf(" %u%% %umV", t.batteryPercent, t.millivolts);
      if (t.hasTemperature()) Serial.printf(" %.1fC", t.temperature());
      if (t.hasPosition()) Serial.printf(" %.5f,%.5f", t.latitude(), t.longitude());
      Serial.printf(" (%lu min ago)\n", (unsigned long)((now - h.heardMs) / 60000));
    }
  } else if (cmd == "key") {
    Serial.printf("Encryption key %s, %u keys of other nodes, direct messages %s\n",
                  meshNode->keyFingerprint().c_str(), (unsigned)meshNode->knownKeyCount(),
                  RealMeshSettings::instance().encryptDirect() ? "encrypted" : "NOT encrypted");
  } else if (cmd == "code") {
    String code = meshNode->securityCode(args);
    if (code.isEmpty()) Serial.println("No key for " + args + " yet (send it a message first)");
    else Serial.println("Security code with " + args + ": " + code + " (must be the same on both nodes)");
  } else if (cmd == "forgetkey") {
    Serial.println(meshNode->forgetKey(args) ? "Forgot the key of " + args : "No key for " + args);
  } else if (cmd == "encrypt") {
    if (args == "on" || args == "off") RealMeshSettings::instance().setEncryptDirect(args == "on");
    Serial.printf("Direct messages %s\n", RealMeshSettings::instance().encryptDirect() ? "encrypted" : "NOT encrypted");
  } else if (cmd == "scan") {
    scanNetwork();
  } else if (cmd == "reboot") {
    rebootDevice();
  } else {
    Serial.println("Unknown command: " + cmd + ". Type 'help' for available commands.");
  }
}

void showHelp() {
  Serial.println("RealMesh CLI Commands:");
  Serial.println("");
  Serial.println("System:");
  Serial.println("  help              - Show this help");
  Serial.println("  status            - Show node status");
  Serial.println("  reboot            - Restart device");
  Serial.println("");
  Serial.println("Configuration:");
  Serial.println("  name <id> <domain> - Change node name and domain");
  Serial.println("  role <client|backbone> - Client (carried, saves power) or backbone (fixed, relays for others)");
  Serial.println("  power <save|full>  - Power saving on a client node (slower CPU and Bluetooth, no LED blink)");
  Serial.println("  region [EU_868|US_915|ANZ_915|IN_865] - Show or set the radio region (after restart)");
  Serial.println("");
  Serial.println("Hardware:");
  Serial.println("  led on|off|toggle - Control LED state");
  Serial.println("  led heartbeat on|off - Enable/disable heartbeat");
  Serial.println("  led interval <ms> - Set heartbeat interval");
  Serial.println("  screen next|prev  - Change display screen");
  Serial.println("  screen <0-4>      - Home, messages, quick, neighbours, node info");
  Serial.println("");
  Serial.println("Connectivity:");
  Serial.println("  wifi on           - Enable WiFi AP");
  Serial.println("  wifi off          - Disable WiFi AP");
  Serial.println("  ble on            - Enable BLE");
  Serial.println("  ble off           - Disable BLE");
  Serial.println("  pin               - Show the pairing PIN");
  Serial.println("  pin new|<6 digits> - New random PIN, or set one");
  Serial.println("  forget            - Forget all paired phones");
  Serial.println("  key               - Own encryption key fingerprint");
  Serial.println("  code <addr>       - Security code with a node (compare in person)");
  Serial.println("  forgetkey <addr>  - Forget a node's key (after it was reset)");
  Serial.println("  encrypt on|off    - Encrypt direct messages (default on)");
  Serial.println("  channel           - List private channels with their keys");
  Serial.println("  channel add <name> [key] - Join a channel (new random key without one)");
  Serial.println("  channel remove <name>    - Leave a channel");
  Serial.println("  mqtt              - MQTT bridge for Home Assistant (state and settings)");
  Serial.println("  mqtt wifi <ssid> [password] / mqtt server <host> [port] [user] [password]");
  Serial.println("  mqtt prefix <p> / mqtt on / mqtt off");
  Serial.println("  history           - Ask a backbone node for public messages missed");
  Serial.println("  map               - Battery and positions heard from nodes nearby");
  Serial.println("  map share on|off  - Put this node's position in its announces");
  Serial.println("  map announce      - Send battery and position now (at most every 5 min)");
  Serial.println("  block [addr]      - Hide messages from a node (no addr: list)");
  Serial.println("  unblock <addr>    - Show its messages again");
  Serial.println("  whohears          - Ask the neighbours how well they hear this node");
  Serial.println("  routes            - Static routes (used when no route was learned)");
  Serial.println("  route add <*|@sub|name@sub> <via> - e.g. route add * kula@divcibare");
  Serial.println("  route del <pattern> / route clear");
  Serial.println("  admin             - Who may send admin commands to this node");
  Serial.println("  admin add|remove <addr>  - Allow or stop an admin");
  Serial.println("  admin send <addr> <cmd>  - status, air, get, set <tx|role|power|region> <value>, reboot,");
  Serial.println("                             probe, heard, routes, route <pattern> <via>, route del <pattern>");
  Serial.println("");
  Serial.println("Messaging:");
  Serial.println("  send <addr> <msg> - Send message (use 'svet' for public)");
  Serial.println("  important <addr> <msg> - Direct message that goes ahead of others");
  Serial.println("  prio [public|channel|direct|announce|cap <n> | reset] - Priorities by type");
  Serial.println("  filter [block|unblock <who@sub|@sub> | public|channels|traces|announces on|off | clear] - Backbone filter");
  Serial.println("  board [on|off|sr|en|days N|del N|clear] - Bulletin board others reach by direct message");
  Serial.println("  archive [on|off|sub|all|sr|en|clear|ask TEXT] - Archive of the public channel");
  Serial.println("  time [set UNIX|tz MINUTES]  - Real time (from the phone, the mesh or here)");
  Serial.println("  quick [add|set N|del N|reset|send N [addr]] - Quick messages the button sends");
  Serial.println("  wp [add <lat> <lon> <name>[ | note]|del <id>] - Waypoints (points on the map)");
  Serial.println("  nb [<addr>|on|off] - Neighbours: ask a node which nodes it hears");
  Serial.println("  log [N|on|off|clear|live|quiet] - Packet log: last packets heard, sent, dropped");
  Serial.println("  api <json>        - Run an app (BLE) command, answer on one line: API {...}");
  Serial.println("  events on|off     - Also print app notifications as EVT {...} lines");
  Serial.println("  echo on|off       - Echo typing and show the prompt (off for scripts)");
  Serial.println("  broadcast <msg>   - Send to public channel");
  Serial.println("");
  Serial.println("Network:");
  Serial.println("  scan              - Scan for nearby nodes");
  Serial.println("  trace <addr>      - Path to a node with the signal per hop");
  Serial.println("  range <addr> [n] [s] - Range test: n probes every s seconds");
  Serial.println("  range stop        - Stop the range test");
  Serial.println("");
  Serial.println("📱 Mobile Connection:");
  Serial.println("   Open the RealMesh app; the phone asks for the PIN once");
  Serial.println("   (shown on the node's info screen and with 'pin').");
  Serial.println("");
}

void showStatus() {
  Serial.println("=== Node Status ===");
  if (meshNode) {
    // Use the actual mesh node methods
    meshNode->printNodeInfo();
    Serial.println();
    meshNode->printNetworkInfo();
    Serial.println("Free Heap: " + String(ESP.getFreeHeap()) + " bytes");
    
    // Show mobile API status
    if (mobileAPI) {
      Serial.println();
      Serial.println("=== Mobile API Status ===");
      Serial.printf("BLE Enabled: %s\n", mobileAPI->isBLEEnabled() ? "YES" : "NO");
      if (mobileAPI->isBLEEnabled()) {
        Serial.printf("BLE Device Name: %s\n", mobileAPI->getBLEDeviceName().c_str());
        Serial.println("BLE Status: Advertising and ready for connections");
      }
      Serial.printf("WiFi Enabled: %s\n", mobileAPI->isWiFiEnabled() ? "YES" : "NO");
    }
  } else {
    Serial.println("ERROR: Node not initialized");
  }
}

void sendMessage(const String& args, uint8_t priority) {
  int spaceIndex = args.indexOf(' ');
  if (spaceIndex <= 0) {
    Serial.println("Usage: send <address> <message>");
    Serial.println("  address: node address (e.g., 'dale@dale') or 'svet' for public channel");
    return;
  }
  
  String address = args.substring(0, spaceIndex);
  String message = args.substring(spaceIndex + 1);
  
  if (meshNode) {
    uint32_t id = meshNode->sendMessage(address, message, priority);
    if (id) {
      if (address == "svet" || address == "@") {
        Serial.printf("📢 Public message %08x queued (svet)\n", id);
      } else {
        Serial.printf("✉️  Message %08x queued for %s, waiting for confirmation\n", id, address.c_str());
      }
      if (displayManager) {
        String displayTo = (address == "@") ? "Public" : address;
        displayManager->showTemporaryMessage("Message Sent", "To: " + displayTo, DISPLAY_MSG_SUCCESS, 5000);
      }
      if (ledManager) {
        ledManager->flashSuccess(1);
      }
    } else {
      Serial.println("❌ Not sent: " + meshNode->getLastSendError());
      if (displayManager) {
        displayManager->showTemporaryMessage("Send Failed", "To: " + address, DISPLAY_MSG_ERROR, 5000);
      }
      if (ledManager) {
        ledManager->flashError(2);
      }
    }
  } else {
    Serial.println("ERROR: Node not initialized");
  }
}

void broadcastMessage(const String& message) {
  if (message.length() == 0) {
    Serial.println("Usage: broadcast <message>");
    Serial.println("  Sends message to public channel (same as 'send svet <message>')");
    return;
  }
  
  if (meshNode) {
    uint32_t id = meshNode->sendMessage("svet", message);
    if (id) {
      Serial.printf("📢 Public message %08x queued (svet)\n", id);
      if (displayManager) {
        displayManager->showTemporaryMessage("Broadcast", "Message sent", DISPLAY_MSG_SUCCESS, 5000);
      }
      if (ledManager) {
        ledManager->flashSuccess(1);
      }
    } else {
      Serial.println("❌ Not sent: " + meshNode->getLastSendError());
      if (displayManager) {
        displayManager->showTemporaryMessage("Broadcast Failed", "", DISPLAY_MSG_ERROR, 5000);
      }
      if (ledManager) {
        ledManager->flashError(2);
      }
    }
  } else {
    Serial.println("ERROR: Node not initialized");
  }
}

void scanNetwork() {
  Serial.println("Scanning for nearby nodes...");
  if (meshNode) {
    // Show current known nodes
    auto knownNodes = meshNode->getKnownNodes();
    Serial.println("Known nodes (" + String(meshNode->getKnownNodesCount()) + "):");
    
    if (knownNodes.empty()) {
      Serial.println("  No nodes discovered yet");
    } else {
      uint32_t now = millis();
      for (const KnownNode& node : knownNodes) {
        Serial.printf("  - %-28s %d hop%s, RSSI %d, SNR %.1f, heard %lus ago%s\n",
                      node.address.getFullAddress().c_str(), node.hops, node.hops == 1 ? "" : "s",
                      node.rssi, node.snr, (unsigned long)((now - node.lastHeardMs) / 1000),
                      node.status == NODE_STATIONARY ? " [backbone]" : "");
      }
    }
    
    // Show network statistics
    Serial.println();
    meshNode->printNetworkInfo();
  } else {
    Serial.println("ERROR: Node not initialized");
  }
}

void changeName(const String& args) {
  if (args.isEmpty()) {
    Serial.println("Usage: name <nodeId> <domain>");
    Serial.println("Example: name mynode home");
    return;
  }
  
  int spaceIndex = args.indexOf(' ');
  if (spaceIndex <= 0) {
    Serial.println("Error: Both nodeId and domain required");
    Serial.println("Usage: name <nodeId> <domain>");
    return;
  }
  
  String nodeId = args.substring(0, spaceIndex);
  String domain = args.substring(spaceIndex + 1);
  nodeId.trim();
  domain.trim();
  
  if (nodeId.isEmpty() || domain.isEmpty()) {
    Serial.println("Error: Both nodeId and domain must be non-empty");
    return;
  }
  
  if (meshNode) {
    Serial.printf("Changing name from %s to %s@%s\n", 
                  meshNode->getOwnAddress().getFullAddress().c_str(),
                  nodeId.c_str(), domain.c_str());
    
    meshNode->setDesiredName(nodeId, domain);
    Serial.println("Name change initiated. Reboot required to apply changes.");
    Serial.println("Use 'reboot' command to restart with new identity.");
    
    if (displayManager) {
      displayManager->showTemporaryMessage("Name Changed", "New: " + nodeId + "@" + domain, DISPLAY_MSG_INFO, 5000);
    }
  } else {
    Serial.println("ERROR: Node not initialized");
  }
}

void changeType(const String& args) {
  // "role client|backbone"; the older "type mobile|stationary" still works
  String role = args;
  role.trim();
  role.toLowerCase();
  if (role == "mobile") role = "client";
  if (role == "stationary") role = "backbone";
  if (role != "client" && role != "backbone") {
    Serial.println("Usage: role <client|backbone>");
    Serial.println("  client   - carried around; leaves relaying to backbone nodes when one is near");
    Serial.println("  backbone - fixed and powered; relays for others and answers route requests");
    if (meshNode) {
      Serial.printf("Now: %s%s\n", meshNode->roleName(),
                    meshNode->backboneNearby() ? " (a backbone node is near)" : "");
    }
    return;
  }
  if (!meshNode) {
    Serial.println("ERROR: Node not initialized");
    return;
  }
  bool backbone = role == "backbone";
  if (backbone == meshNode->isBackbone()) {
    Serial.printf("Node is already a %s node\n", meshNode->roleName());
    return;
  }
  meshNode->setStationary(backbone);
  Serial.printf("Role changed to %s\n", meshNode->roleName());
  if (displayManager) {
    displayManager->setNodeType(backbone ? "Backbone" : "Client");
    displayManager->showTemporaryMessage("Role", backbone ? "Now: Backbone" : "Now: Client", DISPLAY_MSG_INFO, 3000);
  }
}

// Applies the power mode when the setting or the role changed (the app,
// the CLI or a restart). Light sleep is not used: the node must hear every
// LoRa packet and stay reachable for the phone.
static int appliedPowerSave = -1;
void updatePowerMode() {
  static uint32_t lastCheck = 0;
  if (appliedPowerSave >= 0 && millis() - lastCheck < 1000) return;
  lastCheck = millis();
  if (!meshNode) return;
  bool save = meshNode->powerSaveActive();
  if ((int)save == appliedPowerSave) return;
  appliedPowerSave = save;
  // 80 MHz is the lowest speed Bluetooth works at; the radio and the
  // display don't need more
  setCpuFrequencyMhz(save ? 80 : 240);
  if (ledManager) ledManager->setHeartbeatEnabled(!save);
  if (mobileAPI) mobileAPI->setSlowAdvertising(save);
  Serial.printf("Power: %s (CPU %u MHz)\n", save ? "saving" : "full", (unsigned)getCpuFrequencyMhz());
}

void changePower(const String& args) {
  String mode = args;
  mode.trim();
  mode.toLowerCase();
  if (mode == "save" || mode == "on") {
    RealMeshSettings::instance().setPowerSave(true);
  } else if (mode == "full" || mode == "off") {
    RealMeshSettings::instance().setPowerSave(false);
  } else if (!mode.isEmpty()) {
    Serial.println("Usage: power <save|full>");
    return;
  }
  updatePowerMode();
  Serial.printf("Power saving %s%s\n", RealMeshSettings::instance().powerSave() ? "on" : "off",
                meshNode && meshNode->isBackbone() ? " (backbone nodes always run at full power)" : "");
}

void controlWiFi(const String& args) {
  if (args.isEmpty()) {
    Serial.println("Usage: wifi <on|off>");
    return;
  }
  
  String action = args;
  action.trim();
  action.toLowerCase();
  
  if (!mobileAPI) {
    Serial.println("ERROR: Mobile API not initialized");
    return;
  }
  
  if (action == "on") {
    if (mobileAPI->isWiFiEnabled()) {
      Serial.println("WiFi is already enabled");
      return;
    }
    
    String wifiSSID = "RealMesh-" + String(ESP.getEfuseMac(), HEX);
    // Same secret as Bluetooth: "RM" and the pairing PIN
    char wifiPassBuf[12];
    snprintf(wifiPassBuf, sizeof(wifiPassBuf), "RM%06u", (unsigned)RealMeshSettings::instance().blePin());
    String wifiPassword = wifiPassBuf;
    
    if (mobileAPI->beginWiFi(wifiSSID, wifiPassword, 8080)) {
      Serial.println("✅ WiFi AP enabled");
      Serial.printf("   SSID: %s\n", wifiSSID.c_str());
      Serial.printf("   Password: %s\n", wifiPassword.c_str());
      Serial.println("   Port: 8080");
      
      if (displayManager) {
        displayManager->setWiFiInfo(wifiSSID, "192.168.4.1");
        displayManager->showTemporaryMessage("WiFi Enabled", "SSID: " + wifiSSID, DISPLAY_MSG_SUCCESS, 5000);
      }
    } else {
      Serial.println("❌ Failed to enable WiFi AP");
      if (displayManager) {
        displayManager->showTemporaryMessage("Error", "WiFi Failed", DISPLAY_MSG_ERROR, 5000);
      }
    }
  } else if (action == "off") {
    if (!mobileAPI->isWiFiEnabled()) {
      Serial.println("WiFi is already disabled");
      return;
    }
    
    mobileAPI->stopWiFi();
    Serial.println("WiFi AP disabled");
    if (displayManager) {
      displayManager->setWiFiInfo("", "");
      displayManager->showTemporaryMessage("WiFi Disabled", "AP stopped", DISPLAY_MSG_INFO, 3000);
    }
  } else {
    Serial.println("Error: Invalid action '" + action + "'");
    Serial.println("Valid actions: on, off");
  }
}

void controlBluetooth(const String& args) {
  if (args.isEmpty()) {
    Serial.println("Usage: ble <on|off>");
    return;
  }
  
  String action = args;
  action.trim();
  action.toLowerCase();
  
  if (!mobileAPI) {
    Serial.println("ERROR: Mobile API not initialized");
    return;
  }
  
  if (action == "on") {
    if (mobileAPI->isBLEEnabled()) {
      Serial.println("BLE is already enabled");
      return;
    }
    
    // Use node's address if set, otherwise use last 4 characters of MAC address
    String deviceName;
    if (meshNode && meshNode->getOwnAddress().getFullAddress() != "@") {
      // Node has a custom address set - use it as device name
      deviceName = meshNode->getOwnAddress().getFullAddress();
    } else {
      // Fallback to MAC-based name
      uint64_t mac = ESP.getEfuseMac();
      char macStr[13];
      snprintf(macStr, sizeof(macStr), "%012llX", mac);
      // Take LAST 4 characters (2 bytes)
      deviceName = "RealMesh-" + String(&macStr[8]);
    }
    
    if (mobileAPI->beginBLE(deviceName)) {
      Serial.println("✅ BLE enabled");
      Serial.printf("   Device: %s\n", deviceName.c_str());
      
      if (displayManager) {
        displayManager->setBluetoothInfo(deviceName, false);
        displayManager->showTemporaryMessage("BLE Enabled", "Device: " + deviceName, DISPLAY_MSG_SUCCESS, 5000);
      }
    } else {
      Serial.println("❌ Failed to enable BLE");
      if (displayManager) {
        displayManager->showTemporaryMessage("Error", "BLE Failed", DISPLAY_MSG_ERROR, 5000);
      }
    }
  } else if (action == "off") {
    if (!mobileAPI->isBLEEnabled()) {
      Serial.println("BLE is already disabled");
      return;
    }
    
    mobileAPI->stopBLE();
    Serial.println("BLE disabled");
    if (displayManager) {
      displayManager->setBluetoothInfo("", false);
      displayManager->showTemporaryMessage("BLE Disabled", "Disconnected", DISPLAY_MSG_INFO, 3000);
    }
  } else {
    Serial.println("Error: Invalid action '" + action + "'");
    Serial.println("Valid actions: on, off");
  }
}

void controlLED(const String& args) {
  if (args.isEmpty()) {
    Serial.println("Usage: led <on|off|toggle|heartbeat|interval>");
    Serial.println("  on                - Turn LED on");
    Serial.println("  off               - Turn LED off");
    Serial.println("  toggle            - Toggle LED state");
    Serial.println("  heartbeat on|off  - Control heartbeat");
    Serial.println("  interval <ms>     - Set heartbeat interval");
    return;
  }
  
  if (!ledManager) {
    Serial.println("ERROR: LED manager not initialized");
    return;
  }
  
  String arg1, arg2;
  int spaceIndex = args.indexOf(' ');
  if (spaceIndex > 0) {
    arg1 = args.substring(0, spaceIndex);
    arg2 = args.substring(spaceIndex + 1);
    arg2.trim();
  } else {
    arg1 = args;
  }
  arg1.trim();
  arg1.toLowerCase();
  
  if (arg1 == "on") {
    ledManager->setLED(true);
    Serial.println("LED turned on");
  } else if (arg1 == "off") {
    ledManager->setLED(false);
    Serial.println("LED turned off");
  } else if (arg1 == "toggle") {
    ledManager->toggleLED();
    Serial.println("LED toggled to " + String(ledManager->getLEDState() ? "ON" : "OFF"));
  } else if (arg1 == "heartbeat") {
    if (arg2.isEmpty()) {
      Serial.println("Current heartbeat: " + String(ledManager->isHeartbeatEnabled() ? "ON" : "OFF"));
      Serial.println("Interval: " + String(ledManager->getHeartbeatInterval()) + "ms");
      return;
    }
    
    arg2.toLowerCase();
    if (arg2 == "on") {
      ledManager->setHeartbeatEnabled(true);
      Serial.println("LED heartbeat enabled");
    } else if (arg2 == "off") {
      ledManager->setHeartbeatEnabled(false);
      Serial.println("LED heartbeat disabled");
    } else {
      Serial.println("Invalid heartbeat option. Use 'on' or 'off'");
    }
  } else if (arg1 == "interval") {
    if (arg2.isEmpty()) {
      Serial.println("Current interval: " + String(ledManager->getHeartbeatInterval()) + "ms");
      return;
    }
    
    int interval = arg2.toInt();
    if (interval >= 100 && interval <= 10000) {
      ledManager->setHeartbeatInterval(interval);
      Serial.println("Heartbeat interval set to " + String(interval) + "ms");
    } else {
      Serial.println("Invalid interval. Use 100-10000ms");
    }
  } else {
    Serial.println("Invalid LED command. Use 'help' for available options");
  }
}

void controlScreen(const String& args) {
  if (args.isEmpty()) {
    Serial.println("Usage: screen <next|prev|0|1|2>");
    Serial.println("  next    - Go to next screen");
    Serial.println("  prev    - Go to previous screen");
    Serial.println("  0       - Home screen");
    Serial.println("  1       - Messages screen");
    Serial.println("  2       - Node info screen");
    return;
  }
  
  if (!displayManager) {
    Serial.println("ERROR: Display manager not initialized");
    return;
  }
  
  String action = args;
  action.trim();
  action.toLowerCase();
  
  if (action == "next") {
    displayManager->nextScreen();
    Serial.println("Switched to next screen");
  } else if (action == "prev") {
    displayManager->previousScreen();
    Serial.println("Switched to previous screen");
  } else if (action.length() == 1 && action[0] >= '0' && action[0] < '0' + SCREEN_COUNT) {
    int screenNum = action[0] - '0';
    displayManager->setCurrentScreen((DisplayScreen)screenNum);
    
    String screenNames[] = {"Home", "Messages", "Quick message", "Neighbours", "Node info"};
    Serial.println("Switched to " + screenNames[screenNum] + " screen");
  } else {
    Serial.println("Invalid screen command. Use 'help' for available options");
  }
}

void rebootDevice() {
  Serial.println("Rebooting in 3 seconds...");
  if (displayManager) {
    displayManager->showTemporaryMessage("Rebooting", "Please wait...", DISPLAY_MSG_INFO, 3000);
  }
  if (ledManager) {
    ledManager->flashWarning(5);
  }
  delay(3000);
  if (meshNode) meshNode->prepareRestart();
  ESP.restart();
}

void showPrompt() {
  Serial.print("realmesh> ");
}

// ============================================================================
// Utility Functions
// ============================================================================

String formatUptime(uint32_t seconds) {
  uint32_t hours = seconds / 3600;
  uint32_t mins = (seconds % 3600) / 60;
  uint32_t secs = seconds % 60;
  
  return String(hours) + ":" + 
         (mins < 10 ? "0" : "") + String(mins) + ":" +
         (secs < 10 ? "0" : "") + String(secs);
}
void controlPin(const String& args) {
  RealMeshSettings& settings = RealMeshSettings::instance();
  String a = args;
  a.trim();
  if (a.length() > 0) {
    uint32_t pin = (a == "new") ? blePinFromRandom(esp_random()) : (uint32_t)a.toInt();
    if (!isValidBlePin(pin)) {
      Serial.println("PIN must have 6 digits and not start with 0");
      return;
    }
    settings.setBlePin(pin);
    uint32_t passkey = pin;
    esp_ble_gap_set_security_param(ESP_BLE_SM_SET_STATIC_PASSKEY, &passkey, sizeof(passkey));
    if (displayManager) displayManager->setBlePin(pin);
    Serial.println("New PIN saved. Phones already paired keep working; use 'forget' to remove them.");
  }
  Serial.printf("Pairing PIN: %06u (%d phone(s) paired)\n", (unsigned)settings.blePin(),
                mobileAPI ? mobileAPI->pairedPhoneCount() : 0);
}

void controlMqtt(const String& args) {
  RealMeshMqtt& bridge = RealMeshMqtt::instance();
  MqttConfig cfg = bridge.config();
  String rest = args;
  rest.trim();
  int space = rest.indexOf(' ');
  String action = space < 0 ? rest : rest.substring(0, space);
  rest = space < 0 ? String("") : rest.substring(space + 1);
  rest.trim();
  // Splits the rest into words (passwords with spaces can be set from the app)
  auto argAt = [&rest](int n) -> String {
    String r = rest;
    for (int i = 0; i < n; i++) {
      int sp = r.indexOf(' ');
      if (sp < 0) return String("");
      r = r.substring(sp + 1);
      r.trim();
    }
    int sp = r.indexOf(' ');
    return sp < 0 ? r : r.substring(0, sp);
  };
  bool change = true;
  if (action == "on") cfg.enabled = true;
  else if (action == "off") cfg.enabled = false;
  else if (action == "wifi") { cfg.ssid = argAt(0); cfg.wifiPass = argAt(1); }
  else if (action == "server") {
    cfg.host = argAt(0);
    if (!argAt(1).isEmpty()) cfg.port = (uint16_t)argAt(1).toInt();
    cfg.user = argAt(2);
    cfg.pass = argAt(3);
  } else if (action == "prefix") cfg.prefix = argAt(0);
  else change = false;
  if (change && !bridge.save(cfg)) {
    Serial.println("Not saved: turning it on needs Wi-Fi (mqtt wifi) and a server (mqtt server); the prefix can't hold # + / or spaces");
    return;
  }
  const MqttConfig& now = bridge.config();
  Serial.printf("MQTT %s, state: %s\n", now.enabled ? "on" : "off", bridge.stateName());
  Serial.printf("  Wi-Fi %s, server %s:%u%s, topics %s/...\n", now.ssid.isEmpty() ? "(not set)" : now.ssid.c_str(),
                now.host.isEmpty() ? "(not set)" : now.host.c_str(), now.port,
                now.user.isEmpty() ? "" : (" as " + now.user).c_str(), now.prefix.c_str());
}

// "prio": show; "prio direct 150", "prio cap 100", "prio reset"
void controlPriorities(const String& args) {
  if (!meshNode) return;
  RealMeshPriorities p = meshNode->priorities();
  String a = args;
  a.trim();
  if (a == "reset") {
    meshNode->setPriorities(RealMeshPriorities());
  } else if (a.length()) {
    int space = a.indexOf(' ');
    String type = space > 0 ? a.substring(0, space) : a;
    int value = space > 0 ? a.substring(space + 1).toInt() : -1;
    uint8_t* field = type == "public" ? &p.publicMsg : type == "channel" ? &p.channel
                   : type == "direct" ? &p.direct : type == "announce" ? &p.announce
                   : type == "cap" ? &p.globalCap : nullptr;
    if (!field || value < 0 || value > 255) {
      Serial.println("Usage: prio public|channel|direct|announce|cap <n>, or prio reset");
      return;
    }
    *field = (uint8_t)value;
    meshNode->setPriorities(p);   // clamped to the allowed range
  }
  const RealMeshPriorities& now = meshNode->priorities();
  Serial.printf("Priorities: public %u, channel %u, direct %u, announce %u; global cap %u%s\n",
                now.publicMsg, now.channel, now.direct, now.announce, now.globalCap,
                now.isDefault() ? " (defaults)" : "");
  Serial.printf("Important messages %u, SOS 255\n", (unsigned)PRIORITY_IMPORTANT);
}

// "filter": show; "filter block ana@beograd", "filter block @spam",
// "filter public on", "filter clear" (backbone nodes only act on it)
void controlFilter(const String& args) {
  if (!meshNode) return;
  String a = args;
  a.trim();
  if (a.length()) {
    RealMeshBackboneFilter f = meshNode->backboneFilter();
    if (!f.command(a)) {
      Serial.println("Usage: filter block|unblock <name@sub|@sub>, filter public|channels|traces|announces on|off, filter clear");
      return;
    }
    meshNode->setBackboneFilter(f);
  }
  const RealMeshBackboneFilter& f = meshNode->backboneFilter();
  Serial.printf("Backbone filter%s\n", meshNode->isBackbone() ? "" : " (waits: this node is a client)");
  Serial.printf("  Other subdomains' public %s, channels %s, traces %s, announces %s\n",
                f.dropPublic ? "stay here" : "pass", f.dropChannels ? "stay here" : "pass",
                f.dropTraces ? "stay here" : "pass", f.dropAnnounces ? "stay here" : "pass");
  if (f.senders().empty()) {
    Serial.println("  No blocked senders");
  } else {
    for (const auto& s : f.senders()) Serial.printf("  Blocked: %s\n", s.c_str());
  }
  NetworkStats stats = meshNode->getNetworkStats();
  Serial.printf("  Kept here so far: %u from blocked senders, %u by type\n", stats.filteredSenders, stats.filteredTypes);
}

// "board": show the bulletin board; "board on", "board off", "board sr|en",
// "board days 14" (0: keep forever), "board del 3", "board clear"
void controlBoard(const String& args) {
  if (!meshNode) return;
  String a = args;
  a.trim();
  if (a.length() && !meshNode->boardCommand(a)) {
    Serial.println("Usage: board on|off|sr|en|days N|del N|clear");
    return;
  }
  const RealMeshBbs& b = meshNode->board();
  Serial.printf("Bulletin board: %s, %s, posts kept %s\n", b.enabled ? "on" : "off",
                b.language == RealMeshBbs::ENGLISH ? "English" : "Serbian",
                b.maxAgeDays ? (String(b.maxAgeDays) + " days").c_str() : "forever");
  Serial.printf("  Answers sent %u, refused over the limit %u\n", (unsigned)b.answered, (unsigned)b.refused);
  uint32_t now = millis();
  for (const auto& p : b.posts()) {
    Serial.printf("  #%u %s%s%s (%u min): %s\n", p.id, p.author.c_str(), p.topic.length() ? " #" : "",
                  p.topic.c_str(), (unsigned)b.ageMinutes(p, now), p.text.c_str());
  }
  if (b.posts().empty()) Serial.println("  No posts");
}

// "archive": show the archive of the public channel and its newest messages;
// "archive on|off", "archive sub|all" (own subdomain or everything heard),
// "archive sr|en", "archive clear"; "archive ask find voda" answers a
// question the way it would answer one sent over the air
void controlArchive(const String& args) {
  if (!meshNode) return;
  String a = args;
  a.trim();
  RealMeshArchive& arc = meshNode->archive();
  if (a.startsWith("ask ")) {
    String question = a.substring(4);
    bool was = arc.enabled;
    arc.enabled = true;   // so it can be tried before switching it on
    RealMeshArchive::Result r = arc.handle(meshNode->getOwnAddress().getFullAddress(), question, millis());
    arc.enabled = was;
    Serial.println(r.command ? r.answer : String("Not an archive command (archive, find, from)"));
    return;
  }
  if (a.length() && !meshNode->archiveCommand(a)) {
    Serial.println("Usage: archive on|off|sub|all|sr|en|clear|ask TEXT");
    return;
  }
  Serial.printf("Archive: %s, %s, %s answers\n", arc.enabled ? "on" : "off",
                arc.scope == RealMeshArchive::EVERYTHING ? "everything heard" : "own subdomain",
                arc.language == RealMeshBbs::ENGLISH ? "English" : "Serbian");
  Serial.printf("  %u messages, %u of %u KB, clock %u min\n", (unsigned)arc.count(), (unsigned)(arc.bytes() / 1024),
                (unsigned)(arc.maxBytes() / 1024), (unsigned)arc.clock(millis()));
  Serial.printf("  Recorded %u, skipped %u, answers %u, refused %u, write errors %u\n", (unsigned)arc.recorded,
                (unsigned)arc.skipped, (unsigned)arc.answered, (unsigned)arc.refused, (unsigned)arc.writeErrors);
  uint32_t now = arc.clock(millis());
  std::vector<RealMeshArchive::Entry> newest = arc.page(RealMeshArchive::Query(), 0, 5, nullptr);
  for (const auto& e : newest) {
    Serial.printf("  #%u %s (%u min)%s: %s\n", (unsigned)e.id, e.author.c_str(),
                  (unsigned)(now > e.minute ? now - e.minute : 0), e.emergency ? " SOS" : "", e.text.c_str());
  }
}

// "time": the node's time and where it came from; "time set 1767225600"
// sets it (seconds since 1970, UTC); "time tz 60" sets the local offset
void controlTime(const String& args) {
  if (!meshNode) return;
  String a = args;
  a.trim();
  if (a.startsWith("set ")) {
    String v = a.substring(4);
    v.trim();
    uint32_t utc = (uint32_t)strtoul(v.c_str(), nullptr, 10);
    Serial.println(meshNode->setTime(utc, RealMeshClock::MANUAL) ? "Time set" : "Not a time after 2026 (seconds since 1970, UTC)");
  } else if (a.startsWith("tz ")) {
    String v = a.substring(3);
    v.trim();
    Serial.println(meshNode->setTimeZone(v.toInt()) ? "Time zone set" : "Time zone is minutes from UTC, -840 to 840");
  } else if (a.length()) {
    Serial.println("Usage: time [set UNIX|tz MINUTES]");
    return;
  }
  const RealMeshClock& c = meshNode->clock();
  uint32_t now = millis();
  if (!c.valid()) {
    Serial.println("Time: not known yet (the app sends it when it connects; nodes nearby share it)");
  } else {
    Serial.printf("Time: %s (UTC%+d min), from %s, stratum %u, set %lu min ago\n", c.text(now).c_str(), (int)c.tzMinutes,
                  RealMeshClock::sourceName(c.source()), (unsigned)c.stratum(now), (unsigned long)(c.ageSeconds(now) / 60));
  }
  Serial.printf("From the phone %lu, from the mesh %lu, refused %lu, answers to nodes that asked %lu\n",
                (unsigned long)c.fromPhone, (unsigned long)c.fromMesh, (unsigned long)c.refused,
                (unsigned long)meshNode->timeAnswersSent());
  if (meshNode->caughtUpMinutes()) {
    Serial.printf("Archive and board ages moved on by %lu min for the time the node was off\n",
                  (unsigned long)meshNode->caughtUpMinutes());
  }
}

// ============================================================================
// Quick messages from the button
// ============================================================================

// Tells the display which quick message is shown and where it would go
void showQuickView() {
  if (!displayManager || !meshNode) return;
  const RealMeshQuickMessages& q = meshNode->quickMessages();
  size_t i = quickMenu.index(q.size());
  displayManager->setQuickView(i, q.size(), q.size() ? q.texts[i] : String(), quickMenu.target(millis()));
}

// Long press on the quick message screen: send the text shown
void quickLongPress() {
  if (!meshNode) return;
  const RealMeshQuickMessages& q = meshNode->quickMessages();
  String text, to;
  if (quickMenu.longPress(millis(), q, text, to) != RealMeshQuickMenu::SEND) {
    if (displayManager) displayManager->showTemporaryMessage("Vec poslato", "Ista poruka je otisla pre par sekundi", DISPLAY_MSG_INFO, 3000);
    return;
  }
  int index = (int)quickMenu.index(q.size());
  uint32_t id = meshNode->sendQuick(text, to);
  if (id) {
    quickMenu.sent(millis(), text, to);
    Serial.printf("Quick message %08x to %s: %s\n", id, to.isEmpty() ? "svet" : to.c_str(), text.c_str());
    if (displayManager) displayManager->showTemporaryMessage("Poslato", (to.isEmpty() ? String("svet") : to) + ": " + text, DISPLAY_MSG_SUCCESS, 4000);
    if (ledManager) ledManager->flashSuccess(1);
    if (mobileAPI) mobileAPI->notifyQuickSent(id, index, text, to, true);
  } else {
    if (displayManager) displayManager->showTemporaryMessage("Nije poslato", meshNode->getLastSendError(), DISPLAY_MSG_ERROR, 6000);
    if (ledManager) ledManager->flashError(2);
  }
}

// Neighbours heard directly, best signal first, for the neighbours screen
void updateDisplayNeighbours() {
  if (!displayManager || !meshNode) return;
  std::vector<RealMeshScreens::ScreenNeighbour> list;
  uint32_t now = millis();
  for (const KnownNode& n : meshNode->getKnownNodes()) {
    if (n.hops != 1) continue;
    list.push_back({n.address.getFullAddress(), n.snr, (now - n.lastHeardMs) / 1000});
  }
  std::sort(list.begin(), list.end(), [](const RealMeshScreens::ScreenNeighbour& a, const RealMeshScreens::ScreenNeighbour& b) {
    return a.snr > b.snr;
  });
  if (list.size() > 8) list.resize(8);
  displayManager->setNeighbours(list);
}

// "quick": list; "quick set 2 Stizem", "quick add Hvala", "quick del 3",
// "quick reset", "quick send 2 [ana@beograd]" (numbers from 1)
void controlWaypoints(const String& argsIn) {
  if (!meshNode) return;
  String args = argsIn;
  args.trim();
  int space = args.indexOf(' ');
  String action = space < 0 ? args : args.substring(0, space);
  String rest = space < 0 ? String("") : args.substring(space + 1);
  rest.trim();
  if (action == "add") {
    // wp add 45.2671 19.8335 Kod mosta | Ponesi vodu
    int s1 = rest.indexOf(' ');
    int s2 = s1 < 0 ? -1 : rest.indexOf(' ', s1 + 1);
    if (s2 < 0) {
      Serial.println("Usage: wp add <lat> <lon> <name>[ | note]");
      return;
    }
    RealMeshWaypoint w;
    double lat = rest.substring(0, s1).toDouble();
    double lon = rest.substring(s1 + 1, s2).toDouble();
    w.lat = (int32_t)(lat * 1e7 + (lat >= 0 ? 0.5 : -0.5));
    w.lon = (int32_t)(lon * 1e7 + (lon >= 0 ? 0.5 : -0.5));
    String text = rest.substring(s2 + 1);
    int bar = text.indexOf('|');
    w.name = bar < 0 ? text : text.substring(0, bar);
    w.note = bar < 0 ? String("") : text.substring(bar + 1);
    w.name.trim();
    w.note.trim();
    if (!(lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180)) {
      Serial.println("Not sent: latitude -90..90, longitude -180..180");
      return;
    }
    uint32_t id = meshNode->sendWaypoint(w);
    if (id) Serial.printf("Waypoint %04x sent to svet\n", w.id);
    else Serial.println("Not sent: " + meshNode->getLastSendError());
    return;
  }
  if (action == "del") {
    long id = strtol(rest.c_str(), nullptr, 16);
    if (id <= 0 || id > 0xFFFF) {
      Serial.println("Usage: wp del <id> (the 4 hex digits from 'wp')");
      return;
    }
    uint32_t sent = meshNode->deleteWaypoint((uint16_t)id);
    Serial.println(sent ? "Deleted for everyone it was sent to" : "Not deleted: " + meshNode->getLastSendError());
    return;
  }
  const auto& all = meshNode->waypoints().all();
  if (all.empty()) Serial.println("No waypoints. Add one: wp add <lat> <lon> <name>");
  for (const auto& w : all) {
    Serial.printf("  %04x %-24s %10.6f %11.6f %s%s%s\n", w.id, w.author.c_str(), w.lat / 1e7, w.lon / 1e7,
                  w.name.c_str(), w.note.length() ? " | " : "", w.note.c_str());
  }
}

void controlPacketLog(const String& argsIn) {
  if (!meshNode || !meshNode->packetLog()) return;
  RealMeshPacketLog& log = *meshNode->packetLog();
  String args = argsIn;
  args.trim();
  if (args == "on" || args == "off") {
    log.enabled = args == "on";
  } else if (args == "clear") {
    log.clear();
  } else if (args == "live" || args == "quiet") {
    packetLogLive = args == "live";
    Serial.printf("Packets %s printed as they come (PKT ...)\n", packetLogLive ? "are" : "are not");
    return;
  }
  size_t count = 20;
  if (args.length() && isDigit(args[0])) count = (size_t)args.toInt();
  if (count < 1) count = 1;
  if (count > RealMeshPacketLog::CAPACITY) count = RealMeshPacketLog::CAPACITY;
  uint32_t now = millis();
  Serial.printf("Packet log %s: %u kept of %u, heard %lu, sent %lu, dropped %lu\n", log.enabled ? "on" : "off",
                (unsigned)log.size(), (unsigned)RealMeshPacketLog::CAPACITY, (unsigned long)log.received(),
                (unsigned long)log.sent(), (unsigned long)log.dropped());
  for (uint8_t r = 1; r < RealMeshPacketLog::REASON_COUNT; r++) {
    uint32_t n = log.dropped((RealMeshPacketLog::Reason)r);
    if (n) Serial.printf("  dropped %-12s %lu\n", RealMeshPacketLog::reasonName(r), (unsigned long)n);
  }
  Serial.println(" seq   age   dir type  from > to id#part hop size prio signal");
  for (const PacketLogEntry& e : log.last(count)) Serial.println(RealMeshPacketLog::line(e, now));
}

void controlNeighbours(const String& argsIn) {
  if (!meshNode) return;
  String args = argsIn;
  args.trim();
  if (args == "on" || args == "off") {
    meshNode->setNeighbourInfoEnabled(args == "on");
  } else if (args.length()) {
    uint32_t id = meshNode->askNeighbours(args);
    if (id) Serial.printf("Asked %s which nodes it hears; the answer comes as NEIGHBOURS\n", args.c_str());
    else Serial.println("Not asked: " + meshNode->getLastSendError());
    return;
  }
  RealMeshNeighbourInfo::Answer own = meshNode->ownNeighbours();
  Serial.printf("Answering others: %s (%u answered, %u not)\n", meshNode->neighbourInfoEnabled() ? "on" : "off",
                (unsigned)meshNode->neighbourInfoStats().answered, (unsigned)meshNode->neighbourInfoStats().refused);
  for (const auto& e : own.entries) {
    Serial.printf("  %-28s SNR %5.1f dB  RSSI %4d  %u min ago\n", e.address.c_str(), e.snrTenths / 10.0, e.rssi, e.ageMin);
  }
}

void controlQuick(const String& args) {
  if (!meshNode) return;
  String a = args;
  a.trim();
  RealMeshQuickMessages q = meshNode->quickMessages();
  String error;
  String verb = a.indexOf(' ') > 0 ? a.substring(0, a.indexOf(' ')) : a;
  String rest = a.indexOf(' ') > 0 ? a.substring(a.indexOf(' ') + 1) : String();
  rest.trim();
  int number = rest.toInt();
  String after = rest.indexOf(' ') > 0 ? rest.substring(rest.indexOf(' ') + 1) : String();
  after.trim();
  if (verb == "reset") {
    meshNode->setQuickMessages(RealMeshQuickMessages());
  } else if (verb == "add") {
    if (!q.setAt(q.size(), rest, error)) { Serial.println("Not added: " + error); return; }
    meshNode->setQuickMessages(q);
  } else if (verb == "set") {
    if (number < 1 || !q.setAt((size_t)number - 1, after, error)) {
      Serial.println("Not changed: " + (error.isEmpty() ? String("quick set <1-8> <text>") : error));
      return;
    }
    meshNode->setQuickMessages(q);
  } else if (verb == "del") {
    if (number < 1 || !q.remove((size_t)number - 1, error)) {
      Serial.println("Not removed: " + (error.isEmpty() ? String("quick del <number>") : error));
      return;
    }
    meshNode->setQuickMessages(q);
  } else if (verb == "send") {
    if (number < 1 || (size_t)number > q.size()) { Serial.println("Usage: quick send <number> [address]"); return; }
    uint32_t id = meshNode->sendQuick(q.texts[number - 1], after);
    if (!id) { Serial.println("Not sent: " + meshNode->getLastSendError()); return; }
    if (mobileAPI) mobileAPI->notifyQuickSent(id, number - 1, q.texts[number - 1], after, false);
    Serial.printf("Sent %08x to %s\n", id, after.isEmpty() ? "svet" : after.c_str());
    return;
  } else if (a.length()) {
    Serial.println("Usage: quick | quick add <text> | quick set <n> <text> | quick del <n> | quick reset | quick send <n> [address]");
    return;
  }
  const RealMeshQuickMessages& now = meshNode->quickMessages();
  Serial.printf("Quick messages%s (button: short press = next, long press = send):\n", now.isDefault() ? " (defaults)" : "");
  for (size_t i = 0; i < now.size(); i++) Serial.printf("  %u. %s\n", (unsigned)(i + 1), now.texts[i].c_str());
}
