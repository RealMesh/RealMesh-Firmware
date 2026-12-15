#ifndef REALMESH_CONFIG_H
#define REALMESH_CONFIG_H

// ============================================================================
// RealMesh Configuration
// ============================================================================

// Radio Configuration
// 869.525 MHz sits in the EU 869.40-869.65 MHz sub-band (ETSI EN 300 220,
// ERC/REC 70-03 band 54): 10% duty cycle and up to 500 mW ERP, instead of
// 1% / 25 mW on 868.0 MHz. BW 125 kHz centred here stays inside the band.
#define RM_FREQ_MHZ                 869.525
#define RM_BANDWIDTH_KHZ           125.0
#define RM_SPREADING_FACTOR        12
#define RM_CODING_RATE             5
#define RM_TX_POWER_DBM            20
#define RM_PREAMBLE_LENGTH         8
#define RM_SYNC_WORD               0x12

// Pin Configuration - Board Specific
#ifdef HELTEC_WIRELESS_PAPER
    // Heltec Wireless Paper Pin Configuration (ESP32-S3 + SX1262)
    // ✅ MESHTASTIC PROVEN CONFIGURATION - used by thousands of devices
    #define RM_LORA_SCK                9
    #define RM_LORA_MISO               11  
    #define RM_LORA_MOSI               10
    #define RM_LORA_CS                 8
    #define RM_LORA_RST                12
    #define RM_LORA_DIO1               14
    #define RM_LORA_BUSY               13
    
    // Display (E-Ink) - pins come from build flags in platformio.ini
    // (kept below for reference)
    /*
    #define PIN_EINK_CS 4      // ✅ Arduino Forum confirmed
    #define PIN_EINK_BUSY 20   // ✅ DISCOVERED: Hardware variant (not GPIO 7)
    #define PIN_EINK_DC 5      // ✅ Arduino Forum confirmed  
    #define PIN_EINK_RES 19    // ✅ DISCOVERED: Hardware variant (not GPIO 6)
    #define PIN_EINK_SCLK 3    // ✅ Arduino Forum confirmed
    #define PIN_EINK_MOSI 2    // ✅ Arduino Forum confirmed
    */
    
    // Aliases for compatibility - commented out to avoid conflicts
    /*
    #define EPAPER_CS    PIN_EINK_CS
    #define EPAPER_BUSY  PIN_EINK_BUSY  
    #define EPAPER_DC    PIN_EINK_DC
    #define EPAPER_RST   PIN_EINK_RES
    #define EPAPER_SCLK  PIN_EINK_SCLK
    #define EPAPER_MOSI  PIN_EINK_MOSI
    */
    
    // Power control (critical ESP32-S3 pin!)
    #define VEXT_ENABLE                45  // Active low, powers the E-Ink display
    #define VEXT_ON_VALUE              LOW
    
    // Battery monitoring
    #define BATTERY_PIN                20  // ADC pin for battery voltage
    #define ADC_CTRL                   19
    #define ADC_MULTIPLIER             2   // Voltage divider roughly 1:1
    
    // LED and Button
    #define LED_PIN                    18
    #define BUTTON_PIN                 0
#else 
    // Heltec V3 Pin Configuration (Default)
    #define RM_LORA_SCK                9
    #define RM_LORA_MISO               11
    #define RM_LORA_MOSI               10
    #define RM_LORA_CS                 8
    #define RM_LORA_RST                12
    #define RM_LORA_DIO0               14
    #define RM_LORA_DIO1               13
    #define RM_LORA_BUSY               13
#endif

// Message Configuration
#define RM_MAX_PACKET_SIZE         255
#define RM_HEADER_SIZE             18       // fixed wire bytes (16 header + 2 CRC); see RealMeshPacket.cpp
#define RM_MAX_PAYLOAD_SIZE        (RM_MAX_PACKET_SIZE - RM_HEADER_SIZE) // addresses take more; see RealMeshPacket::maxPayloadFor
#define RM_MAX_HOP_COUNT           10
#define RM_PATH_HISTORY_SIZE       3

// Timing Configuration (milliseconds)
#define RM_ACK_TIMEOUT_DIRECT      10000    // 10 seconds
#define RM_ACK_TIMEOUT_FLOOD       30000    // 30 seconds
#define RM_RETRY_INTERVAL_BASE     5000     // 5 seconds
#define RM_RETRY_INTERVAL_MAX      45000    // 45 seconds
// No periodic heartbeats (DESIGN.md): a node listens first, announces once,
// then only rarely. Nodes learn each other from ordinary traffic.
#define RM_ANNOUNCE_INTERVAL       21600000 // 6 hours
#define RM_ANNOUNCE_MAX_HOPS       2
#define RM_ANNOUNCE_MIN_GAP_MS     300000   // an announce asked for by the owner: at most every 5 min
#define RM_TELEMETRY_MAX_NODES     32       // nodes whose battery/position we keep (from announces)
#define RM_MESSAGE_MAX_AGE         600000   // 10 minutes
#define RM_NAME_CONFLICT_TIMEOUT   259200000 // 72 hours: a silent node keeps its name this long
#define RM_NAME_REGISTRY_SIZE      64       // backbone: names (and their owners' UUIDs) remembered
#define RM_NAME_SAVE_GAP_MS        60000UL     // backbone: save the name registry a minute after a change
#define RM_NAME_REFRESH_SAVE_MS    3600000UL   // ...or an hour after holders were only heard again
#define RM_NAME_NOTICE_GAP_MS      600000   // one "name taken" notice per node per 10 minutes
// "Who hears me?" (MSG_PROBE): neighbours answer in random slots
#define RM_PROBE_MIN_SLOTS         6        // answer slots in one round...
#define RM_PROBE_MAX_SLOTS         16       // ...about two per neighbour expected
#define RM_PROBE_ROUNDS            3        // later rounds list who was heard; the rest answer again
#define RM_PROBE_MIN_GAP_MS        60000    // between two probes of ours
#define RM_PROBE_ANSWER_GAP_MS     30000    // we answer the same asker at most this often
#define RM_NETWORK_JOIN_TIMEOUT    30000    // 30 seconds

// Airtime budget: share of any rolling hour this node may transmit.
// 10% is the legal limit on 869.4-869.65 MHz; keep some margin.
#define RM_DUTY_CYCLE_PERCENT      9
#define RM_DUTY_CYCLE_WINDOW_MS    3600000

// Relaying a flood: everyone who heard a packet heard it end at the same
// moment, so relays wait in slots one packet airtime long (plus a guard).
// Two relays in different slots never overlap, even when they can't hear
// each other. Nodes that heard the sender weakly (likely farther away) get
// earlier slots; if we hear two neighbours relay the same packet while we
// wait (or one backbone node), we skip ours.
#define RM_RELAY_DELAY_MIN_MS      200
#define RM_RELAY_SNR_SLOTS         2        // weak..strong signal moves us this many slots later
#define RM_RELAY_RANDOM_SLOTS      6        // then a random slot out of this many
#define RM_RELAY_SLOT_GUARD_MS     300      // added to the airtime of each slot
#define RM_RELAY_SLOT_JITTER_MS    200      // random start inside a slot (< guard)
#define RM_RELAY_CANCEL_COPIES     2        // skip our flood relay once this many neighbours relayed it (a backbone counts for all)
#define RM_RELAY_JITTER_MS         500      // direct relays and ACKs: just a little jitter
// Hop by hop: after sending a packet along a route, listen for the next node
// passing it on (or, at the last hop, for its ACK); send it again if that
// doesn't come. Fixes a lost hop at once instead of after an end-to-end retry.
#define RM_HOP_RESENDS             2        // at most this many resends per hop
#define RM_HOP_LISTEN_MARGIN_MS    2000     // on top of two airtimes and the relay jitter
#define RM_HOP_WATCH_MAX           16
// When the last resend to the next hop is lost too, the route through it is
// dropped and the sender is told (MSG_ROUTE_ANNOUNCE), so it tries another
// way at once instead of waiting for its ACK timeout. One notice per
// destination per gap.
#define RM_ROUTE_LOST_GAP_MS       30000UL
#define RM_ROUTE_LOST_SILENCE_MS   60000UL  // ...and only for a neighbour not heard at all for this long
// The node that reported a broken way remembers whom it told. When the way
// to X works again (the silent neighbour is heard again and answers a route
// request, or X's own traffic passes by), it tells that sender once, so
// it can send to X again without a flood. Nothing is sent if the two talk
// again meanwhile (an ACK between them passed by), or after the window.
#define RM_ROUTE_BACK_WINDOW_MS    1800000UL
#define RM_ROUTE_BACK_MAX          8
#define RM_TX_BUSY_BACKOFF_MS      700      // channel busy: retry after this (x attempt)
#define RM_TX_MAX_SEND_ATTEMPTS    5

// Reliable delivery: after the ACK timeout, retry after 5 s, 15 s, 45 s
#define RM_MAX_PENDING_DELIVERIES  12       // one per message part

// Long messages: split into parts (see RealMeshSegments.h). 400 bytes is
// what fits in one command from the phone.
#define RM_MAX_MESSAGE_PARTS       4
#define RM_MAX_MESSAGE_LENGTH      400
#define RM_KEY_WAIT_MS             45000    // wait this long for a key reply, then ask once more
#define RM_KEY_REQUESTS            2
// Routes on demand (DESIGN.md): with no route, a node first asks for one
// with a small packet; the data then goes along one path. Backbone nodes
// that know the way answer for the destination. No answer: the message
// floods as before.
#define RM_ROUTE_WAIT_MS           20000    // at least; longer at slow settings (floodRoundTripMs)
#define RM_FLOOD_ROUND_TRIP_HOPS   3        // route and key questions: allow this many hops each way
#define RM_FLOOD_ROUND_TRIP_BYTES  48       // typical size of such a question
#define RM_ROUTE_PROXY_FRESH_MS    900000   // a backbone answers for a node it heard within 15 min
// A client node that heard a backbone node within this time leaves first
// attempts of personal floods to the backbone; retries it relays as usual
#define RM_BACKBONE_NEAR_MS        7200000  // 2 hours
#define RM_CLIENT_PUBLIC_DELAY_SLOTS 2      // public messages: clients wait this many slots longer than backbones
#define RM_SEGMENT_TIMEOUT_MS      180000   // receiver forgets an unfinished message after this

// Public history (backbone nodes keep the last public and channel messages;
// a client node that comes back into range of one asks what it missed)
#define RM_HISTORY_SIZE            20
#define RM_HISTORY_MAX_AGE_MS      (6UL * 3600UL * 1000UL)
#define RM_HISTORY_REPLAY_MAX      6        // per request
#define RM_HISTORY_KNOWN_IDS       4        // newest public message IDs the asker already has
#define RM_HISTORY_ASK_GAP_MS      (30UL * 60UL * 1000UL)  // no backbone heard this long: ask when one is
#define RM_HISTORY_ASK_DELAY_MS    3000     // ...a few seconds after hearing it
#define RM_HISTORY_ANSWER_GAP_MS   120000   // a backbone answers each node at most this often
#define RM_HISTORY_MANUAL_GAP_MS   30000    // asking by hand: at most this often
#define RM_HISTORY_BOOT_ASK_MS     45000    // after start, no backbone heard yet: ask any that is near
#define RM_HISTORY_BOOT_JITTER_MS  60000    // ...plus up to this (nodes that start together don't all ask at once)
#define RM_HISTORY_ANSWER_SLOTS    3        // a question to any backbone: answer in a random slot;
                                            // the others hear that answer and stay quiet

// Queue Configuration
#define RM_QUEUE_EMERGENCY_SIZE    20
#define RM_QUEUE_DIRECT_SIZE       10
#define RM_QUEUE_PUBLIC_SIZE       5
#define RM_QUEUE_CONTROL_SIZE      15
#define RM_QUEUE_RELAY_SIZE        10
// Priorities (RealMeshTypes.h): a backbone node carrying a message out of
// its sender's subdomain lowers anything above this to it ("пеглање"), so
// local high priorities don't crowd the shared network. SOS is never lowered.
// The default; each backbone node can set its own (RealMeshPriorities).
// Public messages and announces from another subdomain are lowered to at
// most PRIORITY_PUBLIC: what is busy telemetry locally is rare elsewhere.
#define RM_PRIORITY_GLOBAL_CAP     128

// Duplicate detection (flooded packets seen from several neighbours)
#define RM_SEEN_CACHE_SIZE         64
#define RM_SEEN_CACHE_MAX_AGE      RM_MESSAGE_MAX_AGE

// Routing Table Configuration
#define RM_MAX_KNOWN_NODES         100      // routing table size (RAM: ~150 B per node)
#define RM_MAX_SUBDOMAIN_NODES     200
#define RM_MAX_INTERMEDIARY_MEMORY 500

// Network Configuration
#define RM_NETWORK_JOIN_RETRIES    3
#define RM_MAX_RETRY_ATTEMPTS      3        // retries after the first send
#define RM_SOS_REPEATS             2        // SOS is sent again this many times
#define RM_SOS_REPEAT_INTERVAL_MS  30000    // ... this far apart
// Store and forward (backbone nodes): direct messages that a client node
// missed are kept and sent again when that node is heard
#define RM_HOLD_MAX_MESSAGES       16       // ~300 B each
#define RM_HOLD_MAX_AGE_MS         (24UL * 3600UL * 1000UL)
#define RM_HOLD_ARM_MS             240000   // after the sender's own retries end
#define RM_HOLD_RETRY_MS           60000    // between our tries once the node is back
#define RM_HOLD_ATTEMPTS           3
#define RM_HELD_SAVE_GAP_MS        30000    // held messages go to flash at most this often
#define RM_ARCHIVE_CLOCK_SAVE_MS   (10UL * 60UL * 1000UL)   // archive clock to NVS this often
#define RM_BOARD_SAVE_GAP_MS       10000    // the bulletin board likewise
#define RM_TIME_SAVE_MS            (10UL * 60UL * 1000UL)   // 0.13.0: time of the last save to NVS this often
#define RM_TIME_ANSWER_GAP_MS      (10UL * 60UL * 1000UL)   // answer "wants time" with an announce at most this often
#define RM_TIME_ANSWER_MAX_STRATUM 4        // ...and only with a time this close to a phone
#define RM_TIME_ANSWER_DELAY_MS    3000     // wait at least this long, plus up to RM_TIME_ANSWER_SPREAD_MS
#define RM_TIME_ANSWER_SPREAD_MS   20000
#define RM_LATE_ACK_MEMORY         8        // failed messages that may still be delivered later
#define RM_MAX_PENDING_TRACES      4        // traceroutes waiting for an answer
#define RM_SOS_HOLD_MS             3000     // hold the USR button this long for SOS
#define RM_CONGESTION_THRESHOLD    80       // Percentage
#define RM_UUID_LENGTH             8        // bytes
#define RM_NAME_TIMEOUT_MS         30000    // Name conflict timeout (30 seconds)

// Debug Configuration
#define RM_DEBUG_ENABLED           1
#define RM_DEBUG_ROUTING           1
#define RM_DEBUG_RADIO             1
#define RM_DEBUG_MESSAGES          1

// Version Information
#define RM_PROTOCOL_VERSION        4        // 4: priority byte is a number 0-255 (3: 18-byte header, CRC over whole packet, long messages in parts)
#define RM_FIRMWARE_VERSION        "0.14.0"

#endif // REALMESH_CONFIG_H