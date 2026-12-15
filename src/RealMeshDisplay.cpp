#include "RealMeshDisplay.h"
#include "RealMeshBattery.h"
#include "RealMeshConfig.h"
#include "EInkDisplay.h"
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeMonoBold12pt7b.h>
#include <Fonts/FreeMono9pt7b.h>
#include <GxEPD2_BW.h>
#include <epd/GxEPD2_213_FC1.h>
#include <Adafruit_GFX.h>

// ============================================================================
// Global Display Variables
// ============================================================================

EInkDisplay* einkDisplay = nullptr;

// Global manager instances
RealMeshDisplayManager* displayManager = nullptr;
RealMeshLEDManager* ledManager = nullptr;
RealMeshButtonManager* buttonManager = nullptr;

// ============================================================================
// Display Manager Implementation
// ============================================================================

RealMeshDisplayManager::RealMeshDisplayManager()
    : displayInitialized(false),
      currentScreen(SCREEN_HOME), needsUpdate(true), autoRefreshEnabled(false), lastUpdate(0),
      tempMessageActive(false), tempMessageTimeout(0),
      messageCount(0), unreadMessageCount(0), currentMessageIndex(0),
      batteryPercentage(0), batteryVoltage(0), lastBatteryUpdate(0), batteryPresent(false), batteryLow(false) {
    nodeName = "";
    nodeAddress = "";
    nodeType = "";
    knownNodes = 0;
    networkUptime = "0:00:00";
    bleDeviceName = "";
    bleConnected = false;
    wifiSSID = "";
    wifiIP = "";
    for (uint8_t i = 0; i < MAX_STORED_MESSAGES; i++) {
        messages[i] = {"", "", "", 0, true};
    }
}

bool RealMeshDisplayManager::begin() {
    Serial.println("[DISPLAY] Initializing e-ink display...");
    einkDisplay = new EInkDisplay(GEOMETRY_RAWMODE);
    // init() does: BufferOffset setup, connect(), allocateBuffer(), sendInitCommands(), resetDisplay()
    if (!einkDisplay->init()) {
        Serial.println("[DISPLAY] Failed to initialize display!");
        return false;
    }
    displayInitialized = true;
    currentScreen = SCREEN_HOME;
    needsUpdate = true;
    Serial.println("[DISPLAY] Display manager initialized");
    return true;
}

void RealMeshDisplayManager::end() {
    if (einkDisplay) {
        delete einkDisplay;
        einkDisplay = nullptr;
    }
    displayInitialized = false;
}

void RealMeshDisplayManager::nextScreen() {
    currentScreen = (DisplayScreen)((currentScreen + 1) % SCREEN_COUNT);
    needsUpdate = true;
    updateContent();
}

void RealMeshDisplayManager::previousScreen() {
    currentScreen = (DisplayScreen)((currentScreen - 1 + SCREEN_COUNT) % SCREEN_COUNT);
    needsUpdate = true;
    updateContent();
}

void RealMeshDisplayManager::setCurrentScreen(DisplayScreen screen) {
    if (screen != currentScreen && screen < SCREEN_COUNT) {
        currentScreen = screen;
        needsUpdate = true;
        updateContent();
    }
}

void RealMeshDisplayManager::setQuickView(size_t index, size_t count, const String& text, const String& target) {
    if (quickIndex == index && quickCount == count && quickText == text && quickTarget == target) return;
    quickIndex = index;
    quickCount = count;
    quickText = text;
    quickTarget = target;
    if (currentScreen == SCREEN_QUICK) needsUpdate = true;
}

void RealMeshDisplayManager::setNeighbours(const std::vector<RealMeshScreens::ScreenNeighbour>& list) {
    // The screen is redrawn when who we hear changes, or a signal changes
    // by more than 3 dB; ages alone don't cause a refresh
    bool changed = list.size() != neighbours.size();
    for (size_t i = 0; !changed && i < list.size(); i++) {
        changed = list[i].address != neighbours[i].address || fabsf(list[i].snr - neighbours[i].snr) > 3.0f;
    }
    neighbourHeardAt.clear();
    uint32_t now = millis();
    for (const auto& n : list) neighbourHeardAt.push_back(now - n.ageSec * 1000UL);
    neighbours = list;
    if (changed && currentScreen == SCREEN_NODES) needsUpdate = true;
}

String RealMeshDisplayManager::newestDirectSender() const {
    for (int i = (int)messageCount - 1; i >= 0; i--) {
        if (messages[i].replyTo.length()) return messages[i].replyTo;
    }
    return String();
}

RealMeshScreens::ScreenState RealMeshDisplayManager::screenState() const {
    RealMeshScreens::ScreenState s;
    uint32_t now = millis();
    s.screen = currentScreen;
    s.nodeName = nodeName;
    s.address = nodeAddress;
    s.role = nodeType;
    s.uptime = networkUptime;
    s.battery = batteryText();
    s.knownNodes = knownNodes;
    s.blePin = blePin;
    s.phoneConnected = bleConnected;
    for (uint8_t i = 0; i < messageCount; i++) {
        s.messages.push_back({messages[i].from, messages[i].content, (now - messages[i].timestamp) / 1000,
                              !messages[i].isRead, messages[i].replyTo.length() > 0});
    }
    s.quickIndex = quickIndex;
    s.quickCount = quickCount;
    s.quickText = quickText;
    s.quickTarget = quickTarget;
    s.neighbours = neighbours;
    for (size_t i = 0; i < s.neighbours.size() && i < neighbourHeardAt.size(); i++) {
        s.neighbours[i].ageSec = (now - neighbourHeardAt[i]) / 1000;
    }
    s.tempActive = tempMessageActive;
    s.tempTitle = tempTitle;
    s.tempText = tempMessage;
    return s;
}

void RealMeshDisplayManager::updateContent() {
    if (!displayInitialized || !einkDisplay) return;
    auto* gx = einkDisplay->getGxEPD2();
    if (!gx) {
        Serial.println("[DISPLAY] ERROR: GxEPD2 is NULL!");
        return;
    }
    // What to show comes from RealMeshScreens.h; here it is only drawn
    std::vector<RealMeshScreens::ScreenLine> lines = RealMeshScreens::layout(screenState());
    gx->setFullWindow();
    gx->firstPage();
    do {
        gx->fillScreen(GxEPD_WHITE);
        gx->setTextColor(GxEPD_BLACK);
        gx->setTextWrap(false);
        for (const auto& line : lines) {
            gx->setFont(line.font == RealMeshScreens::FONT_LARGE ? &FreeMonoBold12pt7b
                        : line.font == RealMeshScreens::FONT_BOLD ? &FreeMonoBold9pt7b : &FreeMono9pt7b);
            gx->setCursor(line.x, line.y);
            gx->print(line.text);
        }
        gx->drawLine(0, 12, 249, 12, GxEPD_BLACK);
        gx->drawLine(0, 107, 249, 107, GxEPD_BLACK);
        // One small square per screen, the current one filled
        for (int i = 0; i < SCREEN_COUNT; i++) {
            int dotX = (250 / 2) - ((SCREEN_COUNT * DOT_SPACING) / 2) + (i * DOT_SPACING);
            if (i == currentScreen && !tempMessageActive) gx->fillRect(dotX, 110, DOT_SIZE, DOT_SIZE, GxEPD_BLACK);
            else gx->drawRect(dotX, 110, DOT_SIZE, DOT_SIZE, GxEPD_BLACK);
        }
    } while (gx->nextPage());
    gx->hibernate();
    // Messages count as read once their screen was shown
    if (currentScreen == SCREEN_MESSAGES && !tempMessageActive) markAllMessagesAsRead();
    lastUpdate = millis();
    needsUpdate = false;
}

void RealMeshDisplayManager::showTemporaryMessage(const String& title, const String& message, DisplayMessageType type, uint32_t durationMs) {
    tempTitle = title;
    tempMessage = message;
    tempType = type;
    tempMessageActive = true;
    tempMessageTimeout = millis() + durationMs;
    lastUpdate = 0;
    needsUpdate = true;
    updateContent();
}

void RealMeshDisplayManager::clearTemporaryMessage() {
    if (tempMessageActive) {
        tempMessageActive = false;
        updateContent();
    }
}

void RealMeshDisplayManager::addMessage(const String& from, const String& content, bool isNew, const String& replyTo) {
    // The notice about a new message comes from the caller; the screen in
    // use stays, so a message never interrupts picking a quick message
    if (messageCount >= MAX_STORED_MESSAGES) removeOldestMessage();
    messages[messageCount] = {from, content, replyTo, millis(), !isNew};
    messageCount++;
    if (isNew) unreadMessageCount++;
    needsUpdate = true;
}

void RealMeshDisplayManager::removeOldestMessage() {
    if (messageCount == 0) return;
    if (!messages[0].isRead && unreadMessageCount) unreadMessageCount--;
    for (uint8_t i = 1; i < messageCount; i++) {
        messages[i - 1] = messages[i];
    }
    messageCount--;
}

void RealMeshDisplayManager::markAllMessagesAsRead() {
    for (uint8_t i = 0; i < messageCount; i++) {
        messages[i].isRead = true;
    }
    unreadMessageCount = 0;
}

void RealMeshDisplayManager::updateBatteryLevel() {
    // The battery module measures the cell; this only picks up its result.
    // The screen is redrawn when the shown text changes, not on every
    // reading, because each e-ink refresh is slow and visible.
    RealMeshBattery& battery = RealMeshBattery::instance();
    batteryPresent = battery.present();
    batteryVoltage = battery.millivolts() / 1000.0f;
    uint8_t percent = battery.present() ? battery.percent() : 0;
    bool low = battery.present() && battery.level() != BATTERY_OK;
    if (percent != batteryPercentage || low != batteryLow) {
        // Small changes wait for the next redraw; a new warning shows at once
        if (low != batteryLow || abs((int)percent - (int)batteryPercentage) >= 5) {
            needsUpdate = true;
        }
        batteryPercentage = percent;
        batteryLow = low;
    }
    lastBatteryUpdate = millis();
}

String RealMeshDisplayManager::batteryText() const {
    if (!batteryPresent) return "USB";
    return String(batteryLow ? "!" : "") + String(batteryPercentage) + "%";
}

void RealMeshDisplayManager::refresh() {
    uint32_t now = millis();
    // A notice goes away when its time is up
    if (tempMessageActive && (int32_t)(now - tempMessageTimeout) >= 0) {
        tempMessageActive = false;
        needsUpdate = true;
    }
    // Each e-ink refresh takes a moment, so changes are drawn at most every
    // few seconds; button presses and notices draw at once elsewhere
    if ((needsUpdate && now - lastUpdate >= DISPLAY_UPDATE_INTERVAL) ||
        (autoRefreshEnabled && (now - lastUpdate > 300000))) {
        updateContent();
    }
}

// ============================================================================
// LED Manager Implementation  
// ============================================================================

RealMeshLEDManager::RealMeshLEDManager()
    : ledState(false), heartbeatEnabled(true), heartbeatInterval(1000), lastHeartbeat(0),
      statusPatternActive(false), patternStartTime(0), patternDuration(0), patternIndex(0) {
}

void RealMeshLEDManager::begin() {
    pinMode(LED_PIN, OUTPUT);
    setLEDInternal(false);
    Serial.println("LED manager initialized");
}

void RealMeshLEDManager::end() {
    setLEDInternal(false);
}

void RealMeshLEDManager::setHeartbeatEnabled(bool enabled) {
    heartbeatEnabled = enabled;
    if (!enabled) {
        setLEDInternal(false);
    }
}

void RealMeshLEDManager::setLED(bool on) {
    if (!statusPatternActive) {
        setLEDInternal(on);
        ledState = on;
    }
}

void RealMeshLEDManager::toggleLED() {
    setLED(!ledState);
}

void RealMeshLEDManager::showStatus(const String& pattern, uint32_t durationMs) {
    currentPattern = pattern;
    statusPatternActive = true;
    patternStartTime = millis();
    patternDuration = durationMs;
    patternIndex = 0;
}

void RealMeshLEDManager::flashError(uint8_t count) {
    String pattern = "";
    for (uint8_t i = 0; i < count; i++) {
        pattern += "1010"; // Fast blink
    }
    pattern += "0000000000"; // Long pause
    showStatus(pattern, 3000);
}

void RealMeshLEDManager::flashSuccess(uint8_t count) {
    String pattern = "";
    for (uint8_t i = 0; i < count; i++) {
        pattern += "1100"; // Slower blink
    }
    pattern += "000000"; // Pause
    showStatus(pattern, 2000);
}

void RealMeshLEDManager::flashWarning(uint8_t count) {
    String pattern = "";
    for (uint8_t i = 0; i < count; i++) {
        pattern += "101010"; // Medium blink
    }
    showStatus(pattern, 2500);
}

void RealMeshLEDManager::loop() {
    if (statusPatternActive) {
        processStatusPattern();
    } else if (heartbeatEnabled) {
        processHeartbeat();
    }
}

void RealMeshLEDManager::processHeartbeat() {
    uint32_t now = millis();
    if (now - lastHeartbeat >= heartbeatInterval) {
        setLEDInternal(!ledState);
        ledState = !ledState;
        lastHeartbeat = now;
    }
}

void RealMeshLEDManager::processStatusPattern() {
    uint32_t now = millis();
    uint32_t elapsed = now - patternStartTime;
    
    // Check if pattern duration expired
    if (patternDuration > 0 && elapsed >= patternDuration) {
        statusPatternActive = false;
        setLEDInternal(false);
        return;
    }
    
    // Process pattern (100ms per character)
    uint32_t patternPos = (elapsed / 100) % currentPattern.length();
    if (patternPos != patternIndex) {
        patternIndex = patternPos;
        char c = currentPattern.charAt(patternIndex);
        setLEDInternal(c == '1');
    }
}

void RealMeshLEDManager::setLEDInternal(bool on) {
    digitalWrite(LED_PIN, on ? HIGH : LOW);
}

// ============================================================================
// Button Manager Implementation
// ============================================================================

RealMeshButtonManager::RealMeshButtonManager() {
    usr.pin = USR_BUTTON_PIN;
    prg.pin = PRG_BUTTON_PIN;
}

void RealMeshButtonManager::begin() {
    pinMode(USR_BUTTON_PIN, INPUT_PULLUP);
    pinMode(PRG_BUTTON_PIN, INPUT_PULLUP);
    
    // Buttons are active low
    usr.lastReading = usr.pressed = digitalRead(USR_BUTTON_PIN) == LOW;
    prg.lastReading = prg.pressed = digitalRead(PRG_BUTTON_PIN) == LOW;
    
    Serial.println("Button manager initialized");
}

void RealMeshButtonManager::end() {
    // Nothing to clean up
}

void RealMeshButtonManager::loop() {
    processButton(usr);
    processButton(prg);
}

void RealMeshButtonManager::processButton(Button& b) {
    bool reading = digitalRead(b.pin) == LOW; // Active low
    uint32_t now = millis();
    
    if (reading != b.lastReading) {
        b.changedAt = now;
        b.lastReading = reading;
    }
    
    if (now - b.changedAt > DEBOUNCE_DELAY && reading != b.pressed) {
        b.pressed = reading;
        if (b.pressed) {
            b.pressTime = now;
            b.holdFired = false;
        } else if (!b.holdFired) {
            uint32_t pressDuration = now - b.pressTime;
            if (pressDuration >= LONG_PRESS_DELAY && b.longPress) {
                b.longPress();
            } else if (b.press) {
                b.press();
            }
        }
    }
    
    // Still held long enough for the hold action
    if (b.pressed && !b.holdFired && b.hold && b.holdMs > 0 && now - b.pressTime >= b.holdMs) {
        b.holdFired = true;
        b.hold();
    }
}

// ============================================================================
// Backward Compatibility Functions
// ============================================================================

bool initializeDisplay() {
    if (!displayManager) {
        displayManager = new RealMeshDisplayManager();
    }
    return displayManager->begin();
}

void updateDisplay(const String& title, const String& status, const String& info) {
    if (displayManager) {
        String message = status;
        if (info.length() > 0) {
            message += " - " + info;
        }
        displayManager->showTemporaryMessage(title, message, DISPLAY_MSG_INFO, 5000);
    }
}

void showError(const String& error) {
    if (displayManager) {
        displayManager->showTemporaryMessage("Error", error, DISPLAY_MSG_ERROR, 10000);
    }
}

void showTemporaryMessage(const String& title, const String& status, const String& info, uint32_t timeoutMs) {
    if (displayManager) {
        String message = status;
        if (info.length() > 0) {
            message += " - " + info;
        }
        displayManager->showTemporaryMessage(title, message, DISPLAY_MSG_INFO, timeoutMs);
    }
}