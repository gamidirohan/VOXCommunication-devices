/*
  ESP32 Helmet Intercom & Remote   (headless: no OLED display)
  Target: ESP32-WROOM-32 / ESP32 DevKit V1

  BOOT SEQUENCE (setup(), in this order):
    1. Serial banner + last-reset report
    2. BLE starts advertising IMMEDIATELY as "Helmet Remote"
       (iPhone: Settings > Bluetooth > Helmet Remote; bonded phones reconnect
       automatically). New phones can only pair while the PAIRING WINDOW is
       open (see below).
    3. Joystick centre calibration (stick must be left alone at power-on)
    4. nRF24 modules probed; status printed on the serial monitor:
         nrf1 active
         nrf2 active
         nrf3 not found
    5. Apple AMS/ANCS client (song info / incoming calls)
    WiFi / OTA is OFF by default (see "OTA" below).

  Peripherals:
    Analog joystick module (2 axes + push switch):
      +5V -> ESP32 3V3 (NOT 5V: GPIO34/35 tolerate at most ~3.6 V)
      GND -> GND,  VRx -> GPIO34,  VRy -> GPIO35,  SW -> GPIO25
    Three nRF24L01+ radios: shared VSPI (SCK=18, MISO=19, MOSI=13)
      Radio 1: CE=4,  CSN=5
      Radio 2: CE=33, CSN=32
      Radio 3: CE=26, CSN=27

  Joystick controls (phone connected):
    UP          = next song
    DOWN        = pause / resume the music (toggle)
    DOWN x 2    = play current song from the start
    LEFT        = answer incoming call   (iPhone ANCS positive action)
    RIGHT       = decline incoming call  (iPhone ANCS negative action)
    PUSH        = ignore incoming call (stops the "ringing" LED pattern; no
                  effect when there is no call)
    PUSH held 2.5 s (no call ringing) = open the PAIRING WINDOW for 60 s

  Pairing window:
    A phone that is NOT already bonded can only pair while the window is open.
    The window opens automatically at power-on when the device has no saved
    pairings, and on a long PUSH or the serial command 'p'. It closes after
    60 s or after a successful pairing. LED blinks fast while it is open.
    Bonded phones reconnect without it.

  OTA (wireless flashing):
    Needs secrets.h (see secrets.h.example) with OTA_PASSWORD and
    OTA_AP_PASSWORD. Without them the build has no OTA at all.
    OTA starts only when PUSH is held while powering on, or on the serial
    command 'o', and switches itself off again after 2 minutes unless an
    update is running. WiFi stays off the rest of the time.

  Serial monitor: 115200 baud
    r = radio diagnostics            s = nRF module status
    1 / 2 / 3 = test ping on radio   b = broadcast beacon
    n = list mesh neighbours         g / l = announce group join / leave
    k = send pair request            p = open pairing window
    o = start OTA (if built in)      x = clear BLE bonds
    j = print joystick reading       c = re-calibrate the joystick centre
    d = toggle continuous joystick debug output

  Radio roles:
    With two or more nRF24 modules fitted, the first is the RX radio (always
    listening) and the second the TX radio (only transmits), both on the
    group channel, so receiving is never interrupted by sending. A third
    module stays on its own channel as a monitor/relay. With only one module,
    it is shared (half duplex).

  Hardware note:
    nRF24L01+ modules need a stable 3.3V supply with local decoupling
    (10uF + 100nF right at each module). Add 470-1000uF across the ESP32
    3V3/5V input rail. Keep grounds common.
*/

// ======================================================================
// BUILD SWITCHES
// ======================================================================
// ENABLE_OTA 0: fits default 1.25MB partition.
// ENABLE_OTA 1: WiFi ArduinoOTA (Tools > Partition Scheme > "Minimal SPIFFS
// (1.9MB APP with OTA)"). Also needs secrets.h, see above.
#define ENABLE_OTA 1

// 1 = start the iPhone AMS/ANCS GATT client (needed for the song title).
// Set to 0 to isolate BLE problems (remote still works, no song display).
#define ENABLE_APPLE_MEDIA_INFO 1

// DIAGNOSTIC ONLY. 1 = turn the brownout detector off to test whether power
// is the cause of resets. Leave at 0 in normal use.
#define DEBUG_DISABLE_BROWNOUT 0

// Number of nRF24 modules actually fitted. The three wiring slots stay
// defined; ANY two of them may be populated (they are auto-detected).
#define RADIOS_EXPECTED 2

#include <Arduino.h>
#include <RF24.h>
#include <SPI.h>
#include <driver/gpio.h> // gpio_set_pull_mode()
#include <esp_system.h>  // esp_reset_reason()

// Private settings (passwords). Not committed: see secrets.h.example.
#if __has_include("secrets.h")
#include "secrets.h"
#endif

// Group password: sets the nRF24 pipe address and group ID, so devices with a
// different password do not hear each other. This is address filtering, NOT
// encryption: anyone with a sniffer can read the packets.
#ifndef GROUP_PASSWORD
#define GROUP_PASSWORD "vox-default-group"
#define GROUP_PASSWORD_DEFAULT_USED
#endif

#if DEBUG_DISABLE_BROWNOUT
#include <soc/rtc_cntl_reg.h>
#include <soc/soc.h>
#endif

// OTA is compiled in only when both passwords are provided.
#if ENABLE_OTA && defined(OTA_PASSWORD) && defined(OTA_AP_PASSWORD)
#define OTA_BUILD 1
#endif
#ifndef OTA_BUILD
#define OTA_BUILD 0
#endif
#if ENABLE_OTA && !OTA_BUILD
#warning "OTA disabled: define OTA_PASSWORD and OTA_AP_PASSWORD in secrets.h"
#endif

#if OTA_BUILD
#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <WiFi.h>
#endif

#ifndef INVALID_HANDLE
#define INVALID_HANDLE 0
#endif

#include <BLE2902.h>
#include <BLEDevice.h>
#include <BLEHIDDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <esp_bt_defs.h>
#include <esp_gap_ble_api.h>
#include <esp_gatt_common_api.h>
#include <esp_gatt_defs.h>
#include <esp_gattc_api.h>
#include <esp_idf_version.h>

#if OTA_BUILD
#ifndef WIFI_STA_SSID
#define WIFI_STA_SSID "" // empty = always use the access point
#endif
#ifndef WIFI_STA_PASS
#define WIFI_STA_PASS ""
#endif
static_assert(sizeof(OTA_AP_PASSWORD) >= 9,
              "OTA_AP_PASSWORD must be at least 8 characters");

const char *AP_SSID = "Helmet-OTA";
#define OTA_WINDOW_MS 120000UL // OTA switches itself off after this

bool otaActive = false;
String otaIP = "0.0.0.0";
volatile bool otaUpdating = false;
uint32_t otaStartMs = 0;
#endif

// ======================================================================
//  Boot breadcrumbs (survive crash / brownout / watchdog resets)
// ======================================================================
#define BOOT_MAGIC 0xB007CAFEu
RTC_NOINIT_ATTR uint32_t rtcMagic;
RTC_NOINIT_ATTR uint8_t rtcStage;

enum BootStage : uint8_t {
  ST_NONE = 0,
  ST_BOOT,
  ST_JOY,
  ST_RADIO,
  ST_BLE_BEGIN,
  ST_BLE_DEVINIT,
  ST_BLE_SEC,
  ST_BLE_HID,
  ST_BLE_ADV,
  ST_APPLE,
  ST_RUNNING,
  ST_COUNT
};

static const char *const STAGE_NAMES[ST_COUNT] = {
    "none",       "boot",      "joystick init",   "nRF24 init",
    "BLE begin",  "BLEDevice::init",
    "BLE security",  "BLE HID",    "BLE advert.", "Apple GATTC",
    "running (loop)"};

// Must stay a macro, not a function: the Arduino builder inserts auto-generated
// prototypes before the FIRST function in the file, and that spot must come
// AFTER the Dir / RfPacket type definitions below.
#define markStage(s) (rtcStage = (uint8_t)(s))

// ---------------- Timing Settings ----------------
const char *BLE_NAME = "Helmet Remote";
// Max gap between the two DOWN flicks of a double. A single DOWN is only acted
// on after this time has passed, so a lower value = snappier pause.
#define DOUBLE_MS 450
#define PAIRING_WINDOW_MS 60000UL
#define PAIRING_HOLD_MS 2500UL

// ---------------- Joystick pins ----------------
#define PIN_JOY_X 34  // VRx (ADC1, input-only)
#define PIN_JOY_Y 35  // VRy (ADC1, input-only)
#define PIN_JOY_SW 25 // SW, active LOW, internal pull-up

// ---------------- 3 x nRF24L01+ Pin Allocation ----------------
#define NRF_SCK 18
#define NRF_MISO 19
#define NRF_MOSI 13

#define NRF1_CE 4
#define NRF1_CSN 5
#define NRF2_CE 33 // was 25; GPIO25 is now the joystick SW
#define NRF2_CSN 32
#define NRF3_CE 26
#define NRF3_CSN 27

// nRF24 frequency = 2400 + channel MHz. The 2.4 GHz ISM band ends at
// 2483.5 MHz, so channels above 83 are outside the licence-free band (EU:
// ETSI EN 300 328). Keep every channel at or below RF_MAX_LEGAL_CH. The 2 Mbps
// signal is ~2 MHz wide, so channels are spaced 2 apart.
#define RF_MAX_LEGAL_CH 83
#define RF_CH_RADIO1 80 // Group channel (RX/TX radios use it when 2+ fitted)
#define RF_CH_RADIO2 78 // Own channel when this radio is the monitor/relay
#define RF_CH_RADIO3 82 // Own channel when this radio is the monitor/relay
#define RF_CH_GROUP RF_CH_RADIO1
#define RF_CH_TEST 74 // loopback self-test channel
static_assert(RF_CH_RADIO1 <= RF_MAX_LEGAL_CH &&
                  RF_CH_RADIO2 <= RF_MAX_LEGAL_CH &&
                  RF_CH_RADIO3 <= RF_MAX_LEGAL_CH &&
                  RF_CH_TEST <= RF_MAX_LEGAL_CH,
              "nRF24 channel outside the 2.4 GHz ISM band (max 83)");

#define NRF_SPI_HZ                                                             \
  4000000 // 4 MHz is safe over jumper wires (RF24 default is 10 MHz)

// ---------------- RF Packet Definition (32 bytes fixed) ----------------
#define RF_MAGIC 0xC7

enum RfPktType : uint8_t {
  PKT_BEACON = 0,
  PKT_PAIR_REQ = 1,
  PKT_PAIR_ACK = 2,
  PKT_GROUP_JOIN = 3,
  PKT_GROUP_LEAVE = 4,
  PKT_AUDIO = 5,
  PKT_PING = 6
};

#pragma pack(push, 1)
struct RfHeader {
  uint8_t magic;      // 0xC7
  uint8_t pktType;    // RfPktType
  uint8_t ttl;        // hops left; a node relays only while ttl > 1
  uint8_t slot;       // TDMA slot (0-5)
  uint16_t groupId;   // Group ID (derived from the group password)
  uint16_t srcNodeId; // Source Node ID
  uint16_t seq;       // Per-source sequence number (duplicate suppression)
};

struct RfPacket {
  RfHeader header;     // 10 bytes
  uint8_t payload[22]; // 22 bytes
};
#pragma pack(pop)

static_assert(sizeof(RfPacket) == 32, "RfPacket must be exactly 32 bytes");

// Mesh bookkeeping types (kept above the first function, see markStage note).
#define MAX_NEIGHBORS 8
#define NEIGHBOR_TIMEOUT_MS 30000UL
struct Neighbor {
  uint16_t nodeId; // 0 = free slot
  uint32_t lastSeenMs;
  uint32_t rx;
};

#define RELAY_QUEUE 4
struct RelayItem {
  bool used;
  uint32_t sendAtMs;
  RfPacket pkt;
};

#define CONTROL_REPEATS 3 // control packets are sent this many times

// ---------------- Radio Hardware Instances ----------------
SPIClass spiBus(VSPI);
RF24 radio1(NRF1_CE, NRF1_CSN, NRF_SPI_HZ);
RF24 radio2(NRF2_CE, NRF2_CSN, NRF_SPI_HZ);
RF24 radio3(NRF3_CE, NRF3_CSN, NRF_SPI_HZ);

RF24 *const radios[3] = {&radio1, &radio2, &radio3};
const uint8_t radioCE[3] = {NRF1_CE, NRF2_CE, NRF3_CE};
const uint8_t radioCSN[3] = {NRF1_CSN, NRF2_CSN, NRF3_CSN};
uint8_t radioCh[3] = {RF_CH_RADIO1, RF_CH_RADIO2, RF_CH_RADIO3};
bool radioOK[3] = {false, false, false};
bool radiosArmed =
    false; // radios are parked (power-down) until BLE has settled
uint32_t radioRxCount[3] = {0, 0, 0};
uint32_t radioTxCount[3] = {0, 0, 0};

// Radio roles (index 0-2, or -1). With two or more radios fitted, rxRadio
// only listens and txRadio only transmits. With one radio both stay -1 and
// that radio switches between RX and TX.
int8_t rxRadio = -1;
int8_t txRadio = -1;

uint8_t rfAddr[5] = {'H', 'L', 'M', '0', '1'}; // replaced by deriveGroup()
uint16_t myNodeId = 0;
uint16_t currentGroupId = 0x1A2B; // replaced by deriveGroup()
static uint16_t txSeq = 0;

static Neighbor neighbors[MAX_NEIGHBORS];
static RelayItem relayQ[RELAY_QUEUE];
static uint32_t seenKeys[16]; // recent (node, seq) pairs for duplicate checks
static uint8_t seenIdx = 0;
static uint32_t audioRxCount = 0;

// ---------------- Joystick events ----------------
enum Dir : uint8_t {
  D_UP = 0,
  D_DOWN = 1,
  D_RIGHT = 2,
  D_LEFT = 3,
  D_PUSH = 4,
  D_NONE = 255
};

// ---------------- HID media keys ----------------
#define BIT_NEXT (1 << 0)
#define BIT_PREV (1 << 1)
#define BIT_PLAYPAUSE (1 << 2)
#define BIT_MUTE (1 << 3)
#define BIT_VOLUP (1 << 4)
#define BIT_VOLDOWN (1 << 5)
#define BIT_PLAY (1 << 6)
#define BIT_PAUSE (1 << 7)
#define MEDIA_REPORT_ID 2

static const uint8_t REPORT_MAP[] = {
    0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, MEDIA_REPORT_ID, 0x15, 0x00, 0x25,
    0x01, 0x75, 0x01, 0x95, 0x08, 0x09, 0xB5, // Next Track      (bit 0)
    0x09, 0xB6,                               // Previous Track  (bit 1)
    0x09, 0xCD,                               // Play/Pause      (bit 2)
    0x09, 0xE2,                               // Mute            (bit 3)
    0x09, 0xE9,                               // Volume Up       (bit 4)
    0x09, 0xEA,                               // Volume Down     (bit 5)
    0x09, 0xB0,                               // Play            (bit 6)
    0x09, 0xB1,                               // Pause           (bit 7)
    0x81, 0x02, 0x95, 0x08, 0x81, 0x03, 0xC0};

// ---------------- BLE State ----------------
BLEServer *bleServer = nullptr;
BLEHIDDevice *hid = nullptr;
BLECharacteristic *inputMedia = nullptr;

volatile bool phoneConnected = false;
volatile uint32_t connectedMs = 0;
volatile bool linkSecured = false;
volatile uint32_t securedMs = 0;
volatile uint16_t connCount = 0;
volatile uint16_t dropCount = 0;
uint32_t bleUpMs = 0; // time BLE advertising was started

// Pairing window: new (unbonded) phones may pair only while this is true.
volatile bool pairingWindow = false;
volatile uint32_t pairingStartMs = 0;

// ---------------- Apple iPhone AMS + ANCS GATT client ----------------
// The iPhone is the BLE central and the ESP32 is its HID peripheral. Bluedroid
// also opens a virtual GATT-client role over that SAME physical link so the
// ESP32 can read Apple's AMS track metadata and ANCS notifications.
static const uint16_t APPLE_GATTC_APP_ID = 0x55;
static const uint8_t UUID_AMS_SERVICE[16] = {0xDC, 0xF8, 0x55, 0xAD, 0x02, 0xC5,
                                             0xF4, 0x8E, 0x3A, 0x43, 0x36, 0x0F,
                                             0x2B, 0x50, 0xD3, 0x89};
static const uint8_t UUID_AMS_ENTITY_UPDATE[16] = {
    0x02, 0xC1, 0x96, 0xBA, 0x92, 0xBB, 0x0C, 0x9A,
    0x1F, 0x41, 0x8D, 0x80, 0xCE, 0xAB, 0x7C, 0x2F};
static const uint8_t UUID_ANCS_SERVICE[16] = {
    0xD0, 0x00, 0x2D, 0x12, 0x1E, 0x4B, 0x0F, 0xA4,
    0x99, 0x4E, 0xCE, 0xB5, 0x31, 0xF4, 0x05, 0x79};
static const uint8_t UUID_ANCS_SOURCE[16] = {0xBD, 0x1D, 0xA2, 0x99, 0xE6, 0x25,
                                             0x58, 0x8C, 0xD9, 0x42, 0x01, 0x63,
                                             0x0D, 0x12, 0xBF, 0x9F};
static const uint8_t UUID_ANCS_CONTROL[16] = {
    0xD9, 0xD9, 0xAA, 0xFD, 0xBD, 0x9B, 0x21, 0x98,
    0xA8, 0x49, 0xE1, 0x45, 0xF3, 0xD8, 0xD1, 0x69};
static const uint8_t UUID_ANCS_DATA[16] = {0xFB, 0x7B, 0x7C, 0xCE, 0x6A, 0xB3,
                                           0x44, 0xBE, 0xB5, 0x4B, 0xD6, 0x24,
                                           0xE9, 0xC6, 0xEA, 0x22};

static esp_gatt_if_t appleGattcIf = ESP_GATT_IF_NONE;
static uint16_t appleGattcConnId = 0xFFFF;
static uint8_t appleRemoteBda[ESP_BD_ADDR_LEN] = {0};
static volatile bool appleHaveBda = false;
static volatile bool appleOpenRequested = false;
static uint32_t appleLastOpenTryMs = 0;
static uint8_t appleSearchTarget = 0; // 1=AMS, 2=ANCS
static uint16_t amsServiceStart = 0, amsServiceEnd = 0;
static uint16_t ancsServiceStart = 0, ancsServiceEnd = 0;
static uint16_t amsEntityUpdateHandle = 0, amsEntityUpdateCccd = 0;
static uint16_t ancsSourceHandle = 0, ancsSourceCccd = 0;
static uint16_t ancsControlPointHandle = 0;
static uint16_t ancsDataHandle = 0, ancsDataCccd = 0;
static uint16_t appleMtu = 23;
static volatile bool appleGattcOpen = false;
static volatile bool appleMtuReady = false;
static volatile bool appleDiscoveryPending = false;
static bool appleDiscoveryStarted = false;
static volatile bool appleAMSReady = false;
static volatile bool appleANCSReady = false;
static bool appleANCSSourceEnabled = false;
static bool appleANCSDataEnabled = false;
static bool appleSearchFinished = false;
static uint32_t appleLastSearchMs = 0;
static volatile bool ancsRequestPending = false;
static volatile uint32_t ancsPendingUID = 0;
static volatile uint32_t lastNotificationMs = 0;
static bool appleGattcStarted = false;
static portMUX_TYPE appleMux = portMUX_INITIALIZER_UNLOCKED;

char songTitle[96] = "";
char songArtist[64] = "";
char songAlbum[64] = "";
// Playback info from AMS (all guarded by appleMux)
static uint8_t playState =
    0; // 0 paused, 1 playing, 2 rewinding, 3 fast-forwarding
static float playRate = 1.0f;
static float elapsedBase = 0;     // seconds, as of elapsedStamp
static uint32_t elapsedStamp = 0; // millis() when elapsedBase was received
static float songDuration = 0;    // seconds
char playerName[32] = "";
char notificationApp[40] = "";
char notificationTitle[72] = "";
char notificationMessage[112] = "";

// Incoming call tracked from ANCS (CategoryID 1 = IncomingCall). Guarded by
// appleMux. callIgnored = the user pushed the stick to silence the ringing LED
// pattern.
#define ANCS_CATEGORY_INCOMING_CALL 1
#define ANCS_ACTION_POSITIVE 0 // answer
#define ANCS_ACTION_NEGATIVE 1 // decline
static volatile bool callActive = false;
static volatile bool callIgnored = false;
static volatile uint32_t callUID = 0;
static volatile uint32_t callSinceMs = 0;

static void initAppleGattc();
static void servicePendingANCSRequest();
static void appleOpenVirtualLink(esp_gatt_if_t gattc_if);
static void appleGattcEventHandler(esp_gattc_cb_event_t event,
                                   esp_gatt_if_t gattc_if,
                                   esp_ble_gattc_cb_param_t *param);

// Clears every Apple-link flag and the song/notification text. Called when
// the phone disconnects so stale data is never shown on the next connection.
static void appleResetState() {
  appleGattcOpen = false;
  appleMtuReady = false;
  appleDiscoveryPending = false;
  appleDiscoveryStarted = false;
  appleAMSReady = false;
  appleANCSReady = false;
  appleANCSSourceEnabled = false;
  appleANCSDataEnabled = false;
  appleSearchFinished = false;
  appleOpenRequested = false;
  appleGattcConnId = 0xFFFF;
  amsServiceStart = amsServiceEnd = 0;
  ancsServiceStart = ancsServiceEnd = 0;
  amsEntityUpdateHandle = amsEntityUpdateCccd = 0;
  ancsSourceHandle = ancsSourceCccd = 0;
  ancsControlPointHandle = ancsDataHandle = ancsDataCccd = 0;
  ancsRequestPending = false;
  portENTER_CRITICAL(&appleMux);
  songTitle[0] = songArtist[0] = songAlbum[0] = playerName[0] = 0;
  playState = 0;
  playRate = 1.0f;
  elapsedBase = 0;
  elapsedStamp = 0;
  songDuration = 0;
  notificationApp[0] = notificationTitle[0] = notificationMessage[0] = 0;
  lastNotificationMs = 0;
  callActive = false;
  callIgnored = false;
  callUID = 0;
  portEXIT_CRITICAL(&appleMux);
}

inline bool isBleConnected() {
  if (phoneConnected)
    return true;
  if (bleServer != nullptr && bleServer->getConnectedCount() > 0)
    return true;
  return false;
}

// Joystick DOWN / DOWN-DOWN state. Written from the BLE task (disconnect) and
// the main loop, so both are volatile.
volatile bool downPending = false;
volatile uint32_t downPendingMs = 0;

bool joyOK = false;

// ======================================================================
//  Pairing window
// ======================================================================
static void openPairingWindow() {
  pairingWindow = true;
  pairingStartMs = millis();
  Serial.printf("[BLE] Pairing window OPEN for %lu s.\n",
                (unsigned long)(PAIRING_WINDOW_MS / 1000));
}

static void closePairingWindow(const char *why) {
  if (!pairingWindow)
    return;
  pairingWindow = false;
  Serial.printf("[BLE] Pairing window closed (%s).\n", why);
}

// ======================================================================
//  Analog joystick (VRx / VRy + push switch)
// ======================================================================
// Readings are 12-bit (0..4095). The resting centre is measured at boot. A
// direction fires when the stick moves more than JOY_TRIGGER counts away from
// the centre and is re-armed only after the stick has come back within
// JOY_RELEASE counts (hysteresis), so one flick of the stick = one action.
#define JOY_TRIGGER 1200
#define JOY_RELEASE 600
#define JOY_SW_DEBOUNCE_MS 30
#define JOY_POLL_MS 10

// If the stick is mounted rotated / mirrored, fix the directions here.
#define JOY_SWAP_XY 0  // 1 = VRx is the up/down axis
#define JOY_INVERT_X 0 // 1 = LEFT / RIGHT come out swapped
#define JOY_INVERT_Y 0 // 1 = UP / DOWN come out swapped

static const char *const DIR_NAMES[] = {"UP", "DOWN", "RIGHT", "LEFT", "PUSH"};

static uint16_t joyCenterX = 2048, joyCenterY = 2048;
static bool joyDebug = false; // print raw X/Y on Serial (toggle with 'd')
static bool joyArmed = true;  // stick has returned to centre since last action
static int swStable = HIGH, swLastRaw = HIGH;
static uint32_t swChangeMs = 0;
// PUSH was already down at power-on (OTA request): ignore it for the
// long-press pairing check until it has been released once.
static bool pushIgnoreUntilRelease = false;

static int joyReadAxis(uint8_t pin) {
  // Two quick samples averaged: removes most of the ESP32 ADC noise.
  return (analogRead(pin) + analogRead(pin)) / 2;
}

// Converts a reading into a direction, or D_NONE if within `thresh` of centre.
static Dir joyDirection(int x, int y, int thresh) {
  int dx = x - (int)joyCenterX;
  int dy = y - (int)joyCenterY;
#if JOY_SWAP_XY
  int t = dx;
  dx = dy;
  dy = t;
#endif
#if JOY_INVERT_X
  dx = -dx;
#endif
#if JOY_INVERT_Y
  dy = -dy;
#endif
  if (abs(dx) < thresh && abs(dy) < thresh)
    return D_NONE;
  if (abs(dy) >= abs(dx))
    return dy < 0 ? D_UP : D_DOWN;
  return dx < 0 ? D_LEFT : D_RIGHT;
}

// Configures the pins and measures the resting centre. Returns true when the
// readings look like a real joystick (centre near mid-scale and steady).
// GPIO34/35 are input-only and have NO internal pull resistors, so an
// unconnected axis floats and fails this check.
bool initJoystick() {
  pinMode(PIN_JOY_SW, INPUT_PULLUP);
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_JOY_X, ADC_11db); // full 0..3.3 V range
  analogSetPinAttenuation(PIN_JOY_Y, ADC_11db);
  delay(5);

  uint32_t sumX = 0, sumY = 0;
  int minX = 4095, maxX = 0, minY = 4095, maxY = 0;
  const int N = 32;
  for (int i = 0; i < N; i++) {
    int x = analogRead(PIN_JOY_X), y = analogRead(PIN_JOY_Y);
    sumX += x;
    sumY += y;
    if (x < minX)
      minX = x;
    if (x > maxX)
      maxX = x;
    if (y < minY)
      minY = y;
    if (y > maxY)
      maxY = y;
    delay(2);
  }
  int cx = sumX / N, cy = sumY / N;
  int noise = max(maxX - minX, maxY - minY);
  bool centreOK = cx > 1000 && cx < 3100 && cy > 1000 && cy < 3100;
  bool steady = noise < 400;
  bool swReleased = digitalRead(PIN_JOY_SW) == HIGH;

  Serial.printf("[JOY] Centre X=%d Y=%d, noise=%d, SW=%s\n", cx, cy, noise,
                swReleased ? "released" : "PRESSED/stuck low");
  if (!centreOK || !steady) {
    Serial.printf("[JOY] Joystick NOT DETECTED (%s). Check VCC->3V3, GND, "
                  "VRx=GPIO%d, VRy=GPIO%d, SW=GPIO%d.\n",
                  !centreOK ? "centre not near mid-scale" : "readings unsteady",
                  PIN_JOY_X, PIN_JOY_Y, PIN_JOY_SW);
    return false;
  }
  if (!swReleased)
    Serial.println("[JOY] SW reads LOW at boot (held down for OTA, or wired "
                   "wrong). Push will fire once it is released and pressed.");

  joyCenterX = cx;
  joyCenterY = cy;
  joyArmed = true;
  swStable = swLastRaw = digitalRead(PIN_JOY_SW);
  swChangeMs = millis();
  Serial.println("[JOY] Joystick initialized.");
  return true;
}

// Non-blocking. Returns a NEW event (D_UP/D_DOWN/D_LEFT/D_RIGHT/D_PUSH) or
// D_NONE. Holding the stick does not repeat the action.
Dir joyPoll() {
  int x = joyReadAxis(PIN_JOY_X);
  int y = joyReadAxis(PIN_JOY_Y);
  Dir ev = D_NONE;

  Dir held = joyDirection(x, y, JOY_TRIGGER);
  if (joyArmed && held != D_NONE) {
    joyArmed = false;
    ev = held;
  } else if (!joyArmed && joyDirection(x, y, JOY_RELEASE) == D_NONE) {
    joyArmed = true;
  }

  // Push switch (active LOW), debounced. Fires on press.
  int raw = digitalRead(PIN_JOY_SW);
  if (raw != swLastRaw) {
    swLastRaw = raw;
    swChangeMs = millis();
  } else if (raw != swStable &&
             (uint32_t)(millis() - swChangeMs) >= JOY_SW_DEBOUNCE_MS) {
    swStable = raw;
    if (swStable == LOW && ev == D_NONE)
      ev = D_PUSH;
  }

  if (joyDebug) {
    static uint32_t lastDbg = 0;
    if ((uint32_t)(millis() - lastDbg) >= 200) {
      lastDbg = millis();
      Serial.printf("[JOY] X=%4d (c %4u)  Y=%4d (c %4u)  SW=%s\n", x,
                    joyCenterX, y, joyCenterY, swStable == LOW ? "DOWN" : "up");
    }
  }
  return ev;
}

// Logs the result of a joystick / test action on the serial monitor.
void setAction(const char *a) {
  Serial.printf("[ACTION] %s\n", a);
}

// ======================================================================
//  SPI & 3-Radio Subsystem Management
// ======================================================================
inline void deselectAllCSN() {
  digitalWrite(NRF1_CSN, HIGH);
  digitalWrite(NRF2_CSN, HIGH);
  digitalWrite(NRF3_CSN, HIGH);
}

uint16_t getNodeId() {
  uint64_t mac = ESP.getEfuseMac();
  uint16_t id = (uint16_t)(mac ^ (mac >> 16) ^ (mac >> 32) ^ (mac >> 48));
  if (id == 0 || id == 0xFFFF)
    id = 0x1234;
  return id;
}

// Derives the 5-byte nRF24 pipe address and the 16-bit group ID from
// GROUP_PASSWORD. The nRF24 hardware then drops packets from other groups
// before the ESP32 sees them. This is filtering only, not encryption.
static uint64_t fnv1a64(const char *s, uint64_t h) {
  while (*s) {
    h ^= (uint8_t)*s++;
    h *= 1099511628211ULL;
  }
  return h;
}

static void deriveGroup() {
  uint64_t a = fnv1a64(GROUP_PASSWORD, 14695981039346656037ULL);
  uint64_t b = fnv1a64("vox-rf-v1", a);
  for (int i = 0; i < 5; i++)
    rfAddr[i] = (uint8_t)(b >> (8 * i));
  // nRF24 address rules: first byte must not be 0x00/0xFF/0x55/0xAA, and the
  // bytes must not all be equal.
  if (rfAddr[0] == 0x00 || rfAddr[0] == 0xFF || rfAddr[0] == 0x55 ||
      rfAddr[0] == 0xAA)
    rfAddr[0] ^= 0x3C;
  if (rfAddr[0] == rfAddr[1] && rfAddr[1] == rfAddr[2] &&
      rfAddr[2] == rfAddr[3] && rfAddr[3] == rfAddr[4])
    rfAddr[4] ^= 0x5A;
  currentGroupId = (uint16_t)(b >> 40);
  if (currentGroupId == 0 || currentGroupId == 0xFFFF)
    currentGroupId = 0x1A2B;
  Serial.printf("[nRF] Group 0x%04X, pipe address %02X%02X%02X%02X%02X\n",
                currentGroupId, rfAddr[0], rfAddr[1], rfAddr[2], rfAddr[3],
                rfAddr[4]);
#ifdef GROUP_PASSWORD_DEFAULT_USED
  Serial.println("[nRF] WARNING: default group password in use. Set "
                 "GROUP_PASSWORD in secrets.h.");
#endif
}

// Register access helpers for the probe (before RF24::begin()).
static uint8_t nrfReadReg(uint8_t csn, SPIClass &spi, uint8_t reg) {
  spi.beginTransaction(SPISettings(NRF_SPI_HZ, MSBFIRST, SPI_MODE0));
  digitalWrite(csn, LOW);
  delayMicroseconds(5);
  spi.transfer(reg & 0x1F); // R_REGISTER
  uint8_t v = spi.transfer(0xFF);
  digitalWrite(csn, HIGH);
  spi.endTransaction();
  delayMicroseconds(5);
  return v;
}

static void nrfWriteReg(uint8_t csn, SPIClass &spi, uint8_t reg, uint8_t val) {
  spi.beginTransaction(SPISettings(NRF_SPI_HZ, MSBFIRST, SPI_MODE0));
  digitalWrite(csn, LOW);
  delayMicroseconds(5);
  spi.transfer(0x20 | (reg & 0x1F)); // W_REGISTER
  spi.transfer(val);
  digitalWrite(csn, HIGH);
  spi.endTransaction();
  delayMicroseconds(5);
}

// Presence probe: write two different values to the RF_CH register and read
// them back. A real chip echoes both; an empty slot (floating or pulled-up
// MISO) cannot. This replaces the old STATUS check, which an empty slot could
// fool when the MISO line floated. It is NOT a timeout around RF24::begin().
static bool probeNRF24(uint8_t csn, SPIClass &spi) {
  const uint8_t RF_CH_REG = 0x05;
  nrfWriteReg(csn, spi, RF_CH_REG, 0x55);
  uint8_t a = nrfReadReg(csn, spi, RF_CH_REG);
  nrfWriteReg(csn, spi, RF_CH_REG, 0x2A);
  uint8_t b = nrfReadReg(csn, spi, RF_CH_REG);
  bool present = (a == 0x55 && b == 0x2A);
  Serial.printf("    SPI probe CSN %d: wrote 55/2A, read %02X/%02X -> %s\n",
                csn, a, b, present ? "chip present" : "no chip in this slot");
  return present;
}

bool safeRadioBegin(RF24 *radio, SPIClass *spi, uint8_t csn) {
  if (!probeNRF24(csn, *spi)) {
    Serial.println("  [PROBE FAIL] No chip - skipping radio.begin()");
    return false;
  }
  return radio->begin(spi);
}

// ---- Packet helpers ----
// True if (node, seq) was seen in the last 16 packets; otherwise remembers it.
// Used for duplicate suppression (relays, repeated control packets, and our
// own packets coming back).
static bool seenBefore(uint16_t node, uint16_t seq) {
  uint32_t key = ((uint32_t)node << 16) | seq;
  for (int i = 0; i < 16; i++)
    if (seenKeys[i] == key)
      return true;
  seenKeys[seenIdx] = key;
  seenIdx = (seenIdx + 1) & 15;
  return false;
}

// Zeroes the packet and fills in the header with the next sequence number.
static void stampHeader(RfPacket &p, uint8_t type, uint8_t ttl) {
  memset(&p, 0, sizeof(p));
  p.header.magic = RF_MAGIC;
  p.header.pktType = type;
  p.header.ttl = ttl;
  p.header.slot = 0;
  p.header.groupId = currentGroupId;
  p.header.srcNodeId = myNodeId;
  p.header.seq = ++txSeq;
  seenBefore(myNodeId, p.header.seq); // never process or relay our own packet
}

// ---- Radio-to-radio self test ----
// With two modules fitted, one can transmit to the other over the air. A PASS
// proves TX on the first module AND RX on the second. Uses a spare channel at
// minimum power; informational only (never marks a radio offline).
static int8_t loopbackResult = -1; // -1 not run, 0 fail, 1 pass
static int8_t loopA = -1, loopB = -1;

static void radioLoopbackTest() {
  loopbackResult = -1;
  loopA = loopB = -1;
  for (int i = 0; i < 3; i++) {
    if (!radioOK[i])
      continue;
    if (loopA < 0)
      loopA = i;
    else if (loopB < 0)
      loopB = i;
  }
  if (loopA < 0 || loopB < 0) {
    Serial.println("[nRF] Loopback test skipped (needs two active radios).");
    return;
  }

  RF24 *tx = radios[loopA];
  RF24 *rx = radios[loopB];
  deselectAllCSN();

  tx->powerUp();
  rx->powerUp();
  delay(5);
  tx->setChannel(RF_CH_TEST);
  rx->setChannel(RF_CH_TEST);
  tx->setPALevel(RF24_PA_MIN);
  rx->flush_rx();
  rx->startListening();

  RfPacket pkt;
  stampHeader(pkt, PKT_PING, 1);
  snprintf((char *)pkt.payload, sizeof(pkt.payload), "LOOPBACK");

  bool got = false;
  for (int attempt = 0; attempt < 5 && !got; attempt++) {
    tx->stopListening();
    tx->writeFast(&pkt, sizeof(pkt), true);
    if (!tx->txStandBy(30))
      tx->flush_tx();
    uint32_t t0 = millis();
    while ((uint32_t)(millis() - t0) < 15) {
      if (rx->available()) {
        RfPacket r;
        rx->read(&r, sizeof(r));
        if (r.header.magic == RF_MAGIC && r.payload[0] == 'L')
          got = true;
        break;
      }
    }
  }

  // Restore normal settings and park both radios again.
  rx->stopListening();
  tx->setChannel(radioCh[loopA]);
  rx->setChannel(radioCh[loopB]);
  tx->setPALevel(RF24_PA_LOW);
  tx->flush_tx();
  rx->flush_rx();
  tx->powerDown();
  rx->powerDown();
  deselectAllCSN();

  loopbackResult = got ? 1 : 0;
  Serial.printf(
      "[nRF] Loopback radio %d -> radio %d: %s\n", loopA + 1, loopB + 1,
      got ? "PASS (TX and RX both work)" : "FAIL (no packet received)");
}

// Chooses the RX and TX radios and puts them on the group channel.
//   2+ radios: first = RX only, second = TX only, third (if any) = monitor.
//   1 radio:   it is shared between RX and TX.
static void assignRadioRoles() {
  rxRadio = txRadio = -1;
  int found[3];
  int n = 0;
  for (int i = 0; i < 3; i++)
    if (radioOK[i])
      found[n++] = i;

  if (n >= 2) {
    rxRadio = found[0];
    txRadio = found[1];
    radioCh[rxRadio] = radioCh[txRadio] = RF_CH_GROUP;
    radios[rxRadio]->setChannel(RF_CH_GROUP);
    radios[txRadio]->setChannel(RF_CH_GROUP);
    Serial.printf("[nRF] Roles: radio %d = RX only, radio %d = TX only, "
                  "group channel %d\n",
                  rxRadio + 1, txRadio + 1, RF_CH_GROUP);
    if (n == 3)
      Serial.printf("[nRF] Radio %d = monitor/relay on channel %d\n",
                    found[2] + 1, radioCh[found[2]]);
  } else if (n == 1) {
    radioCh[found[0]] = RF_CH_GROUP;
    radios[found[0]]->setChannel(RF_CH_GROUP);
    Serial.printf("[nRF] One radio fitted: radio %d shared RX/TX (half "
                  "duplex) on channel %d\n",
                  found[0] + 1, RF_CH_GROUP);
  }
}

// Configures every present radio, then PARKS it in power-down. Radios are only
// switched to RX later by armRadios(), after BLE start-up is finished, so the
// 3.3V rail never carries 3 x RX current while the BLE controller starts.
void initRadios() {
  Serial.println(
      "\n[nRF] Initializing 3 x nRF24L01+ modules on shared VSPI...");
  Serial.printf("[nRF] Shared SPI Pins: SCK=%d, MISO=%d, MOSI=%d\n", NRF_SCK,
                NRF_MISO, NRF_MOSI);

  // 1. Configure control pins before starting SPI bus
  for (int i = 0; i < 3; i++) {
    pinMode(radioCSN[i], OUTPUT);
    digitalWrite(radioCSN[i], HIGH); // CSN de-asserted (active LOW)
    pinMode(radioCE[i], OUTPUT);
    digitalWrite(radioCE[i], LOW); // CE low (standby)
  }
  delay(10);

  // 2. Initialize shared VSPI bus (SCK=18, MISO=19, MOSI=13, SS=-1)
  spiBus.begin(NRF_SCK, NRF_MISO, NRF_MOSI, -1);
  // Pull MISO up so an EMPTY module slot reads 0xFF instead of random noise.
  gpio_set_pull_mode((gpio_num_t)NRF_MISO, GPIO_PULLUP_ONLY);
  delay(20);

  myNodeId = getNodeId();
  deriveGroup();
  Serial.printf("[nRF] Node ID: 0x%04X | Group: 0x%04X\n", myNodeId,
                currentGroupId);

  // 3. Initialize each radio sequentially, staggered to keep the rail calm
  for (int i = 0; i < 3; i++) {
    deselectAllCSN();
    delay(20);

    Serial.printf("[nRF] Module %d (CE=%d, CSN=%d, Ch=%d)... \n", i + 1,
                  radioCE[i], radioCSN[i], radioCh[i]);

    bool beginOK = safeRadioBegin(radios[i], &spiBus, radioCSN[i]);

    if (beginOK && radios[i]->isChipConnected()) {
      radioOK[i] = true;
      radios[i]->setChannel(radioCh[i]);
      radios[i]->setDataRate(RF24_2MBPS);
      radios[i]->setPALevel(RF24_PA_LOW);
      // Broadcast to many receivers: hardware auto-ack would make every
      // receiver answer at once and collide. Control packets are repeated
      // instead (see sendControl()).
      radios[i]->setAutoAck(false);
      radios[i]->setCRCLength(RF24_CRC_16);
      radios[i]->setPayloadSize(sizeof(RfPacket));
      radios[i]->openWritingPipe(rfAddr);
      radios[i]->openReadingPipe(1, rfAddr);
      radios[i]->powerDown(); // parked until armRadios()
      Serial.println("OK (Active, parked in power-down until BLE is up)");
    } else {
      radioOK[i] = false;
      digitalWrite(radioCSN[i], HIGH);
      Serial.println("FAILED / NOT DETECTED (check 3.3V supply & wiring)");
    }
  }

  deselectAllCSN();
  radioLoopbackTest();
  assignRadioRoles();
}

static bool broadcastPacket(const RfPacket &pkt);
static void sendControl(uint8_t type, uint16_t destNode);

// Puts every active radio into RX (the TX-only radio just stands by). Called
// from loop() ~3 s after BLE starts.
void armRadios() {
  for (int i = 0; i < 3; i++) {
    if (!radioOK[i])
      continue;
    deselectAllCSN();
    radios[i]->powerUp();
    delay(5);
    if (i == txRadio)
      radios[i]->stopListening(); // TX only: never listens
    else
      radios[i]->startListening();
    deselectAllCSN();
    delay(40); // stagger so the three radios never ramp up together
  }
  radiosArmed = true;
  Serial.println("[nRF] Radios armed.");
  sendControl(PKT_GROUP_JOIN, 0); // tell neighbours we are here
}

// Prints which nRF modules are active, e.g. "nrf1 active".
void printRadioStatus() {
  int active = 0;
  Serial.println("\n----- nRF MODULE STATUS -----");
  for (int i = 0; i < 3; i++) {
    if (radioOK[i])
      active++;
    Serial.printf("nrf%d %s%s\n", i + 1, radioOK[i] ? "active" : "not found",
                  !radioOK[i]       ? ""
                  : i == rxRadio    ? " (RX only)"
                  : i == txRadio    ? " (TX only)"
                                    : "");
  }
  if (loopbackResult >= 0)
    Serial.printf("link test nrf%d -> nrf%d: %s\n", loopA + 1, loopB + 1,
                  loopbackResult ? "PASS" : "FAIL");
  if (active == 0)
    Serial.println("NO nRF MODULES FOUND");
  else if (active >= RADIOS_EXPECTED)
    Serial.printf("ALL OK: %d active\n", active);
  else
    Serial.printf("ONLY %d of %d active\n", active, RADIOS_EXPECTED);
  Serial.println("-----------------------------\n");
}

bool sendPacket(uint8_t radioIndex, const RfPacket &pkt) {
  if (radioIndex >= 3 || !radioOK[radioIndex])
    return false;

  // Double-check the chip is still alive before the write; a marginal supply
  // can take a radio offline after boot.
  deselectAllCSN();
  if (!radios[radioIndex]->isChipConnected()) {
    radioOK[radioIndex] = false; // mark offline so we stop trying
    Serial.printf("[nRF] Radio %d went offline (SPI check failed)\n",
                  radioIndex + 1);
    return false;
  }

  radios[radioIndex]->stopListening();
  // writeFast + txStandBy(30ms) cannot block forever like write() can.
  radios[radioIndex]->writeFast(&pkt, sizeof(pkt), true);
  bool ok = radios[radioIndex]->txStandBy(30);
  if (!ok) {
    radios[radioIndex]->flush_tx();
  }
  if ((int8_t)radioIndex != txRadio) // the TX-only radio never listens
    radios[radioIndex]->startListening();
  deselectAllCSN();

  if (ok)
    radioTxCount[radioIndex]++;
  return ok;
}

// Sends on every radio that may transmit (not the RX-only radio). Returns true
// if at least one radio sent it.
static bool broadcastPacket(const RfPacket &pkt) {
  bool any = false;
  for (int i = 0; i < 3; i++) {
    if (!radioOK[i])
      continue;
    if (txRadio >= 0 && i == rxRadio)
      continue; // RX-only radio
    if (sendPacket(i, pkt))
      any = true;
  }
  return any;
}

// Control packets (join/leave/pair) are sent CONTROL_REPEATS times with a
// short random gap. Receivers drop the repeats through the sequence check.
static void sendControl(uint8_t type, uint16_t destNode) {
  RfPacket p;
  stampHeader(p, type, 1);
  p.payload[0] = (uint8_t)(destNode & 0xFF);
  p.payload[1] = (uint8_t)(destNode >> 8);
  for (int r = 0; r < CONTROL_REPEATS; r++) {
    broadcastPacket(p);
    if (r < CONTROL_REPEATS - 1)
      delay(3 + random(0, 4));
  }
}

void sendBeacon() {
  RfPacket beacon;
  stampHeader(beacon, PKT_BEACON, 1); // not relayed
  snprintf((char *)beacon.payload, sizeof(beacon.payload), "HELMET-%04X",
           myNodeId);
  broadcastPacket(beacon);
}

void sendTestPing(uint8_t radioIndex) {
  if (radioIndex >= 3)
    return;
  if (!radioOK[radioIndex]) {
    Serial.printf("[nRF] Radio %d is offline!\n", radioIndex + 1);
    return;
  }
  if (txRadio >= 0 && (int8_t)radioIndex == rxRadio) {
    Serial.printf("[nRF] Radio %d is the RX-only radio; sending via radio %d\n",
                  radioIndex + 1, txRadio + 1);
    radioIndex = (uint8_t)txRadio;
  }
  RfPacket ping;
  stampHeader(ping, PKT_PING, 2); // ttl 2: tests the relay path too
  snprintf((char *)ping.payload, sizeof(ping.payload), "PING R%d %lu",
           radioIndex + 1, (unsigned long)millis());

  bool ok = sendPacket(radioIndex, ping);
  Serial.printf("[nRF] Radio %d sent PING: %s (TX total: %lu)\n",
                radioIndex + 1, ok ? "SUCCESS" : "NO ACK/TIMEOUT",
                (unsigned long)radioTxCount[radioIndex]);
  char act[16];
  snprintf(act, sizeof(act), "PING R%d %s", radioIndex + 1, ok ? "OK" : "ERR");
  setAction(act);
}

// ---- Neighbour table ----
static void neighborSeen(uint16_t id) {
  uint32_t now = millis();
  int freeIdx = -1, oldest = 0;
  for (int i = 0; i < MAX_NEIGHBORS; i++) {
    Neighbor &n = neighbors[i];
    bool live = n.nodeId != 0 &&
                (uint32_t)(now - n.lastSeenMs) < NEIGHBOR_TIMEOUT_MS;
    if (live && n.nodeId == id) {
      n.lastSeenMs = now;
      n.rx++;
      return;
    }
    if (!live && freeIdx < 0)
      freeIdx = i;
    if ((uint32_t)(now - n.lastSeenMs) >
        (uint32_t)(now - neighbors[oldest].lastSeenMs))
      oldest = i;
  }
  int slot = freeIdx >= 0 ? freeIdx : oldest;
  neighbors[slot].nodeId = id;
  neighbors[slot].lastSeenMs = now;
  neighbors[slot].rx = 1;
  Serial.printf("[MESH] Node 0x%04X is in range.\n", id);
}

static void neighborRemove(uint16_t id) {
  for (int i = 0; i < MAX_NEIGHBORS; i++)
    if (neighbors[i].nodeId == id)
      neighbors[i].nodeId = 0;
}

static void printNeighbors() {
  uint32_t now = millis();
  int live = 0;
  Serial.println("\n----- MESH NEIGHBOURS -----");
  for (int i = 0; i < MAX_NEIGHBORS; i++) {
    const Neighbor &n = neighbors[i];
    if (n.nodeId == 0 || (uint32_t)(now - n.lastSeenMs) >= NEIGHBOR_TIMEOUT_MS)
      continue;
    live++;
    Serial.printf("node 0x%04X  last heard %lu s ago  packets %lu\n", n.nodeId,
                  (unsigned long)((now - n.lastSeenMs) / 1000),
                  (unsigned long)n.rx);
  }
  if (!live)
    Serial.println("none");
  Serial.println("---------------------------\n");
}

// ---- Relay queue ----
// A received packet with ttl > 1 is re-sent after a short random delay (so
// several relaying nodes do not all transmit at the same instant).
static void queueRelay(const RfPacket &in) {
  for (int i = 0; i < RELAY_QUEUE; i++) {
    if (!relayQ[i].used) {
      relayQ[i].used = true;
      relayQ[i].pkt = in;
      relayQ[i].pkt.header.ttl--;
      relayQ[i].sendAtMs = millis() + random(2, 8);
      return;
    }
  }
  // queue full: drop
}

static void relayService() {
  for (int i = 0; i < RELAY_QUEUE; i++) {
    if (relayQ[i].used && (int32_t)(millis() - relayQ[i].sendAtMs) >= 0) {
      broadcastPacket(relayQ[i].pkt);
      relayQ[i].used = false;
    }
  }
}

// Called for every audio packet that passes the group and duplicate checks.
// No codec / I2S in this sketch yet: hand the 22-byte payload to the jitter
// buffer and decoder here.
static void onAudioFrame(const RfPacket &p) {
  (void)p;
  audioRxCount++;
}

static void handleRx(uint8_t ri, RfPacket &pkt) {
  if (pkt.header.magic != RF_MAGIC)
    return;
  if (pkt.header.groupId != currentGroupId)
    return;

  if (pkt.header.srcNodeId == myNodeId) {
    // Our own packet heard by our own RX radio (TX and RX radio sit on the
    // same channel). Useful as a local loopback check; never processed.
    if (pkt.header.pktType == PKT_PING)
      Serial.printf("[nRF RX Radio %d] Heard our own ping (RX radio works)\n",
                    ri + 1);
    return;
  }

  radioRxCount[ri]++;
  if (seenBefore(pkt.header.srcNodeId, pkt.header.seq))
    return; // repeat or relayed copy of something already handled

  const uint16_t src = pkt.header.srcNodeId;
  neighborSeen(src);

  switch (pkt.header.pktType) {
  case PKT_BEACON:
    break;
  case PKT_PING:
    pkt.payload[sizeof(pkt.payload) - 1] = 0;
    Serial.printf("[nRF RX Radio %d] Ping from Node 0x%04X: %s\n", ri + 1, src,
                  (char *)pkt.payload);
    break;
  case PKT_PAIR_REQ:
    if (pairingWindow) {
      Serial.printf("[MESH] Pair request from node 0x%04X: acknowledging.\n",
                    src);
      sendControl(PKT_PAIR_ACK, src);
    } else {
      Serial.printf("[MESH] Pair request from node 0x%04X ignored (pairing "
                    "window closed).\n",
                    src);
    }
    break;
  case PKT_PAIR_ACK: {
    uint16_t dest = (uint16_t)pkt.payload[0] | ((uint16_t)pkt.payload[1] << 8);
    if (dest == myNodeId)
      Serial.printf("[MESH] Pair ACK from node 0x%04X.\n", src);
    break;
  }
  case PKT_GROUP_JOIN:
    Serial.printf("[MESH] Node 0x%04X joined the group.\n", src);
    break;
  case PKT_GROUP_LEAVE:
    Serial.printf("[MESH] Node 0x%04X left the group.\n", src);
    neighborRemove(src);
    break;
  case PKT_AUDIO:
    onAudioFrame(pkt);
    break;
  default:
    break;
  }

  // Relay (pair packets stay local).
  if (pkt.header.ttl > 1 && pkt.header.pktType != PKT_PAIR_REQ &&
      pkt.header.pktType != PKT_PAIR_ACK)
    queueRelay(pkt);
}

void radioPoll() {
  static uint32_t nextBeaconMs = 15000;

  if (!radiosArmed)
    return;

  // 1. Drain received packets from every radio that listens
  for (int i = 0; i < 3; i++) {
    if (!radioOK[i] || i == txRadio)
      continue;

    deselectAllCSN();
    uint8_t pktCount = 0;
    while (radios[i]->available() &&
           pktCount < 8) { // cap drain to 8 pkts to prevent loop stall
      RfPacket pkt;
      radios[i]->read(&pkt, sizeof(pkt));
      pktCount++;
      handleRx(i, pkt);
    }
    deselectAllCSN();
  }

  // 2. Send queued relays
  relayService();

  // 3. Periodic discovery beacon (about every 8 s, with random offset so
  //    devices that powered on together do not collide every time)
  if ((int32_t)(millis() - nextBeaconMs) >= 0) {
    nextBeaconMs = millis() + 8000 + random(0, 1000);
    sendBeacon();
  }
}

void printRadioDiagnostics() {
  Serial.println("\n===== 3-RADIO NRF24L01+ STATUS =====");
  Serial.printf("Node ID: 0x%04X | Group ID: 0x%04X | Armed: %s\n", myNodeId,
                currentGroupId, radiosArmed ? "YES" : "NO (parked)");
  Serial.printf("Shared VSPI: SCK=%d, MISO=%d, MOSI=%d\n", NRF_SCK, NRF_MISO,
                NRF_MOSI);
  for (int i = 0; i < 3; i++) {
    Serial.printf("Radio %d (CE=%2d, CSN=%2d): ", i + 1, radioCE[i],
                  radioCSN[i]);
    if (radioOK[i]) {
      deselectAllCSN();
      bool connected = radios[i]->isChipConnected();
      bool carrier = (radiosArmed && i != txRadio) ? radios[i]->testCarrier()
                                                   : false;
      Serial.printf(
          "ONLINE | %s | Ch: %3d | SPI Connected: %s | Carrier: %s | TX: %lu | "
          "RX: %lu\n",
          i == rxRadio ? "RX only" : i == txRadio ? "TX only" : "shared",
          radioCh[i], connected ? "YES" : "NO", carrier ? "DETECTED" : "CLEAR",
          (unsigned long)radioTxCount[i], (unsigned long)radioRxCount[i]);
    } else {
      Serial.println("OFFLINE / NOT DETECTED (check 3.3V supply & wiring)");
    }
  }
  Serial.printf("Audio frames received: %lu\n", (unsigned long)audioRxCount);
  Serial.println("====================================\n");
}

// ======================================================================
//  HID keys
// ======================================================================
void sendMedia(uint16_t bits) {
  if (!isBleConnected() || inputMedia == nullptr)
    return;
  uint8_t r[2] = {(uint8_t)(bits & 0xFF), (uint8_t)(bits >> 8)};
  inputMedia->setValue(r, 2);
  inputMedia->notify();
}

void tapKey(uint16_t bit) {
  sendMedia(bit);
  delay(40); // key-down, brief hold, key-up
  sendMedia(0);
}

class ServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *pServer) override {
    phoneConnected = true;
    connectedMs = millis();
    connCount++;
    appleOpenRequested = false;
    Serial.println("BLE Client Connected (onConnect)");
  }

  // Newer Arduino-ESP32 BLE libraries also call this overload; it hands us the
  // phone's address so the Apple client link can still be opened if Bluedroid
  // does not raise a GATTC connect event for incoming (server-role) links.
  void onConnect(BLEServer *pServer, esp_ble_gatts_cb_param_t *param) {
    memcpy(appleRemoteBda, param->connect.remote_bda, ESP_BD_ADDR_LEN);
    appleHaveBda = true;
  }

  void onDisconnect(BLEServer *pServer) override {
    phoneConnected = false;
    linkSecured = false;
    downPending = false;
    dropCount++;
    appleResetState();
    Serial.println("BLE Client Disconnected (onDisconnect)");
    BLEDevice::startAdvertising();
  }
};

class SecurityCallbacks : public BLESecurityCallbacks {
  // Called when a phone asks to PAIR. Accept only while the pairing window is
  // open. A phone that is already bonded just encrypts with its stored key and
  // does not come through here.
  bool onSecurityRequest() override {
    if (!pairingWindow)
      Serial.println("[BLE] Pairing request REJECTED: window closed. Hold PUSH "
                     "for 2.5 s (or send 'p') to open it.");
    return pairingWindow;
  }

  void onAuthenticationComplete(esp_ble_auth_cmpl_t auth_cmpl) override {
    if (auth_cmpl.success) {
      linkSecured = true;
      securedMs = millis();
      if (appleGattcOpen)
        appleDiscoveryPending = true;
      Serial.println("BLE Pairing OK (link encrypted)!");
      closePairingWindow("phone paired");
    } else {
      Serial.printf("BLE Pairing failed, reason: 0x%x\n",
                    (unsigned)auth_cmpl.fail_reason);
    }
  }

  uint32_t onPassKeyRequest() override { return 0; }
  void onPassKeyNotify(uint32_t pass_key) override {}
  bool onConfirmPIN(uint32_t pass_key) override { return true; }
};

void clearAllBonds() {
  int n = esp_ble_get_bond_device_num();
  if (n <= 0) {
    Serial.println("No saved pairings");
    return;
  }
  esp_ble_bond_dev_t *list =
      (esp_ble_bond_dev_t *)malloc(sizeof(esp_ble_bond_dev_t) * n);
  if (!list)
    return;
  if (esp_ble_get_bond_device_list(&n, list) == ESP_OK) {
    for (int i = 0; i < n; i++)
      esp_ble_remove_bond_device(list[i].bd_addr);
  }
  free(list);
  Serial.println("Cleared all saved pairings");
}

void bleInit() {
  // NOTE: esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT) is deliberately
  // NOT called. With CONFIG_BTDM_CTRL_MODE_BTDM=y it invalidates the heap
  // region btStart() needs and BLE silently never starts.
  markStage(ST_BLE_BEGIN);
  Serial.println("[BLE] init...");
  Serial.println("[BLE] Calling BLEDevice::init()...");
  markStage(ST_BLE_DEVINIT); // <- the RF calibration current spike happens here
  BLEDevice::init(BLE_NAME);
  Serial.println("[BLE] BLEDevice::init() returned.");

  // +3 dBm gives >10m range with much lower current peaks than +9 dBm.
  Serial.println("[BLE] power...");
  BLEDevice::setPower(ESP_PWR_LVL_P3);

  markStage(ST_BLE_SEC);
  Serial.println("[BLE] security...");
  BLESecurity *pSecurity = new BLESecurity();
  pSecurity->setCapability(ESP_IO_CAP_NONE);
  pSecurity->setAuthenticationMode(ESP_LE_AUTH_BOND); // bonding, no MITM, no SC
  // Exchange LTK + IRK so bonding persists across reconnections (needed for
  // Android and strict iOS versions).
  pSecurity->setInitEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
  pSecurity->setRespEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
  BLEDevice::setSecurityCallbacks(new SecurityCallbacks());

  markStage(ST_BLE_HID);
  Serial.println("[BLE] createServer...");
  bleServer = BLEDevice::createServer();
  bleServer->setCallbacks(new ServerCallbacks());

  Serial.println("[BLE] HID device...");
  hid = new BLEHIDDevice(bleServer);
  inputMedia = hid->inputReport(MEDIA_REPORT_ID);

  hid->manufacturer()->setValue("Espressif");
  hid->pnp(0x02, 0x05ac, 0x820a, 0x0110);
  hid->hidInfo(0x00, 0x01);
  hid->reportMap((uint8_t *)REPORT_MAP, sizeof(REPORT_MAP));
  hid->setBatteryLevel(100);

  Serial.println("[BLE] startServices...");
  hid->startServices();
  Serial.println("[BLE] HID GATT services started.");

  markStage(ST_BLE_ADV);
  Serial.println("[BLE] advertising setup...");
  BLEAdvertising *advertising = BLEDevice::getAdvertising();
  advertising->setAppearance(0x03C1); // Generic HID
  advertising->addServiceUUID(hid->hidService()->getUUID());
  advertising->setScanResponse(true); // device name goes in scan response
  advertising->setMinPreferred(0x06);
  advertising->setMaxPreferred(0x12);

  Serial.println(
      "[BLE] Starting advertising with HID service UUID and device name...");
  BLEDevice::startAdvertising();
  delay(100);
  bleUpMs = millis();
  Serial.println("[BLE] Advertising start requested for 'Helmet Remote'.");
}

// ======================================================================
// Apple AMS + ANCS over the existing iPhone-HID physical connection
// ======================================================================
static void appleCopyText(char *dst, size_t dstSize, const uint8_t *src,
                          size_t len) {
  if (!dst || dstSize == 0)
    return;
  size_t o = 0;
  for (size_t i = 0; i < len && o < dstSize - 1; ++i) {
    uint8_t c = src[i];
    if (c >= 128)
      continue; // UTF-8 multi-byte: keep the text plain ASCII
    dst[o++] = (c >= 32 && c != 127) ? (char)c : ' ';
  }
  dst[o] = '\0';
}

static esp_bt_uuid_t appleUuid128(const uint8_t bytes[16]) {
  esp_bt_uuid_t uuid = {};
  uuid.len = ESP_UUID_LEN_128;
  memcpy(uuid.uuid.uuid128, bytes, 16);
  return uuid;
}

static void appleStartServiceSearch(uint8_t which) {
  if (appleGattcIf == ESP_GATT_IF_NONE || appleGattcConnId == 0xFFFF)
    return;
  appleSearchTarget = which;
  static esp_bt_uuid_t uuid;
  uuid = appleUuid128(which == 1 ? UUID_AMS_SERVICE : UUID_ANCS_SERVICE);
  esp_err_t err =
      esp_ble_gattc_search_service(appleGattcIf, appleGattcConnId, &uuid);
  Serial.printf("[APPLE] Searching %s: %s\n", which == 1 ? "AMS" : "ANCS",
                err == ESP_OK ? "started" : "FAILED");
}

static void appleRegisterNotify(uint16_t handle) {
  if (!handle || appleGattcIf == ESP_GATT_IF_NONE)
    return;
  esp_err_t err =
      esp_ble_gattc_register_for_notify(appleGattcIf, appleRemoteBda, handle);
  if (err != ESP_OK)
    Serial.printf("[APPLE] register_for_notify handle 0x%04X failed: 0x%x\n",
                  handle, err);
}

static void appleDiscoverCharacteristics(esp_gatt_if_t gattc_if,
                                         uint16_t connId, uint16_t startHandle,
                                         uint16_t endHandle, uint8_t which) {
  uint16_t count = 0;
  esp_gatt_status_t st = esp_ble_gattc_get_attr_count(
      gattc_if, connId, ESP_GATT_DB_CHARACTERISTIC, startHandle, endHandle,
      INVALID_HANDLE, &count);
  if (st != ESP_GATT_OK || count == 0) {
    Serial.printf(
        "[APPLE] No characteristics in %s service (status=%d count=%u).\n",
        which == 1 ? "AMS" : "ANCS", st, count);
    return;
  }

  esp_gattc_char_elem_t *chars =
      (esp_gattc_char_elem_t *)malloc(sizeof(esp_gattc_char_elem_t) * count);
  if (!chars) {
    Serial.println("[APPLE] Characteristic discovery: out of memory.");
    return;
  }
  memset(chars, 0, sizeof(esp_gattc_char_elem_t) * count);
  uint16_t offset = 0;
  st = esp_ble_gattc_get_all_char(gattc_if, connId, startHandle, endHandle,
                                  chars, &count, offset);
  if (st != ESP_GATT_OK) {
    Serial.printf("[APPLE] get_all_char failed: %d\n", st);
    free(chars);
    return;
  }

  for (uint16_t i = 0; i < count; ++i) {
    if (chars[i].uuid.len != ESP_UUID_LEN_128)
      continue;
    if (which == 1 &&
        memcmp(chars[i].uuid.uuid.uuid128, UUID_AMS_ENTITY_UPDATE, 16) == 0) {
      amsEntityUpdateHandle = chars[i].char_handle;
      if (chars[i].properties & ESP_GATT_CHAR_PROP_BIT_NOTIFY)
        appleRegisterNotify(amsEntityUpdateHandle);
      Serial.printf("[APPLE] AMS Entity Update handle=0x%04X\n",
                    amsEntityUpdateHandle);
    } else if (which == 2 &&
               memcmp(chars[i].uuid.uuid.uuid128, UUID_ANCS_SOURCE, 16) == 0) {
      ancsSourceHandle = chars[i].char_handle;
      if (chars[i].properties & ESP_GATT_CHAR_PROP_BIT_NOTIFY)
        appleRegisterNotify(ancsSourceHandle);
      Serial.printf("[APPLE] ANCS Notification Source handle=0x%04X\n",
                    ancsSourceHandle);
    } else if (which == 2 &&
               memcmp(chars[i].uuid.uuid.uuid128, UUID_ANCS_CONTROL, 16) == 0) {
      ancsControlPointHandle = chars[i].char_handle;
      Serial.printf("[APPLE] ANCS Control Point handle=0x%04X\n",
                    ancsControlPointHandle);
    } else if (which == 2 &&
               memcmp(chars[i].uuid.uuid.uuid128, UUID_ANCS_DATA, 16) == 0) {
      ancsDataHandle = chars[i].char_handle;
      if (chars[i].properties & ESP_GATT_CHAR_PROP_BIT_NOTIFY)
        appleRegisterNotify(ancsDataHandle);
      Serial.printf("[APPLE] ANCS Data Source handle=0x%04X\n", ancsDataHandle);
    }
  }
  free(chars);
}

// ---- ANCS Data Source parser ----
// A Get-Notification-Attributes response is:
//   [cmd=0][UID x4]   <- 5-byte header, ONCE at the start
//   then, per attribute: [attrId][len lo][len hi][value...]
// The response may be split over several notifications.
static uint8_t ancsRxBuffer[256];
static size_t ancsRxLength = 0;
static uint8_t ancsAttributeIndex = 0;
static bool ancsHeaderDone = false;

static void ancsResetParser() {
  ancsRxLength = 0;
  ancsAttributeIndex = 0;
  ancsHeaderDone = false;
}

static void appleParseANCSData(const uint8_t *data, size_t length) {
  if (!data || !length)
    return;
  if (length > sizeof(ancsRxBuffer) - ancsRxLength) {
    ancsResetParser();
    return;
  }
  memcpy(ancsRxBuffer + ancsRxLength, data, length);
  ancsRxLength += length;

  if (!ancsHeaderDone) {
    if (ancsRxLength < 5)
      return;
    if (ancsRxBuffer[0] != 0) {
      ancsResetParser();
      return;
    }
    memmove(ancsRxBuffer, ancsRxBuffer + 5, ancsRxLength - 5);
    ancsRxLength -= 5;
    ancsHeaderDone = true;
  }

  // Requested order: app identifier (0), title (1), message (3).
  while (ancsAttributeIndex < 3 && ancsRxLength >= 3) {
    uint8_t attr = ancsRxBuffer[0];
    uint16_t valueLen =
        (uint16_t)ancsRxBuffer[1] | ((uint16_t)ancsRxBuffer[2] << 8);
    if (valueLen > 200) {
      ancsResetParser();
      return;
    }
    size_t recordLen = 3 + valueLen;
    if (ancsRxLength < recordLen)
      break; // wait for the next fragment

    portENTER_CRITICAL(&appleMux);
    if (attr == 0)
      appleCopyText(notificationApp, sizeof(notificationApp), ancsRxBuffer + 3,
                    valueLen);
    else if (attr == 1)
      appleCopyText(notificationTitle, sizeof(notificationTitle),
                    ancsRxBuffer + 3, valueLen);
    else if (attr == 3)
      appleCopyText(notificationMessage, sizeof(notificationMessage),
                    ancsRxBuffer + 3, valueLen);
    lastNotificationMs = millis();
    portEXIT_CRITICAL(&appleMux);

    memmove(ancsRxBuffer, ancsRxBuffer + recordLen, ancsRxLength - recordLen);
    ancsRxLength -= recordLen;
    ++ancsAttributeIndex;
  }
  if (ancsAttributeIndex >= 3)
    ancsResetParser();
}

static void appleHandleNotify(uint16_t handle, uint8_t *value,
                              uint16_t valueLen) {
  if (!value || valueLen == 0)
    return;
  if (handle == amsEntityUpdateHandle && valueLen >= 3) {
    uint8_t entity = value[0], attribute = value[1];
    const uint8_t *v = value + 3;
    size_t n = valueLen - 3;

    // Numeric attributes are parsed BEFORE the critical section (keeps it
    // short).
    bool havePlayback = false, haveDuration = false;
    int st = 0;
    float rate = 1.0f, el = 0, dur = 0;
    if ((entity == 0 && attribute == 1) || (entity == 2 && attribute == 3)) {
      char num[48];
      size_t nn = n < sizeof(num) - 1 ? n : sizeof(num) - 1;
      memcpy(num, v, nn);
      num[nn] = 0;
      if (entity == 0) { // PlaybackInfo: "state,rate,elapsed"
        char *c1 = strchr(num, ',');
        char *c2 = c1 ? strchr(c1 + 1, ',') : nullptr;
        if (c1 && c2) {
          st = atoi(num);
          rate = (float)atof(c1 + 1);
          el = (float)atof(c2 + 1);
          havePlayback = true;
        }
      } else { // Duration in seconds
        dur = (float)atof(num);
        haveDuration = true;
      }
    }

    portENTER_CRITICAL(&appleMux);
    if (entity == 2) {
      if (attribute == 0)
        appleCopyText(songArtist, sizeof(songArtist), v, n);
      else if (attribute == 1)
        appleCopyText(songAlbum, sizeof(songAlbum), v, n);
      else if (attribute == 2)
        appleCopyText(songTitle, sizeof(songTitle), v, n);
    } else if (entity == 0 && attribute == 0) {
      appleCopyText(playerName, sizeof(playerName), v, n);
    }
    if (havePlayback) {
      playState = (uint8_t)st;
      playRate = rate;
      elapsedBase = el;
      elapsedStamp = millis();
    }
    if (haveDuration)
      songDuration = dur;
    portEXIT_CRITICAL(&appleMux);
    return;
  }

  if (handle == ancsSourceHandle && valueLen >= 8) {
    uint8_t eventId = value[0];    // added=0, modified=1, removed=2
    uint8_t flags = value[1];      // bit 2 = pre-existing notification
    uint8_t categoryId = value[2]; // 1 = incoming call
    uint32_t uid = (uint32_t)value[4] | ((uint32_t)value[5] << 8) |
                   ((uint32_t)value[6] << 16) | ((uint32_t)value[7] << 24);
    bool isCall = categoryId == ANCS_CATEGORY_INCOMING_CALL;

    if (isCall) {
      portENTER_CRITICAL(&appleMux);
      if (eventId == 2) { // call answered / declined / missed
        if (callActive && callUID == uid)
          callActive = false;
      } else {
        if (!callActive || callUID != uid) {
          callIgnored = false;
          callSinceMs = millis();
        }
        callUID = uid;
        callActive = true;
      }
      portEXIT_CRITICAL(&appleMux);
    }

    // Fetch the text (caller name for calls). Calls are fetched even if they
    // were already ringing when the link came up.
    if ((eventId == 0 || eventId == 1) && (!(flags & 0x04) || isCall)) {
      portENTER_CRITICAL(&appleMux);
      ancsPendingUID = uid;
      ancsRequestPending = true;
      portEXIT_CRITICAL(&appleMux);
    }
    return;
  }
  if (handle == ancsDataHandle)
    appleParseANCSData(value, valueLen);
}

static void appleEnableNotificationsForHandle(esp_gatt_if_t gattc_if,
                                              uint16_t connId,
                                              uint16_t charHandle) {
  uint16_t serviceStart = 0, serviceEnd = 0;
  if (charHandle == amsEntityUpdateHandle) {
    serviceStart = amsServiceStart;
    serviceEnd = amsServiceEnd;
  } else {
    serviceStart = ancsServiceStart;
    serviceEnd = ancsServiceEnd;
  }
  uint16_t count = 0, offset = 0;
  esp_gatt_status_t st = esp_ble_gattc_get_attr_count(
      gattc_if, connId, ESP_GATT_DB_DESCRIPTOR, serviceStart, serviceEnd,
      charHandle, &count);
  if (st != ESP_GATT_OK || count == 0) {
    Serial.printf(
        "[APPLE] CCCD not found for characteristic 0x%04X (status=%d).\n",
        charHandle, st);
    return;
  }
  esp_gattc_descr_elem_t *descs =
      (esp_gattc_descr_elem_t *)malloc(sizeof(esp_gattc_descr_elem_t) * count);
  if (!descs)
    return;
  st = esp_ble_gattc_get_all_descr(gattc_if, connId, charHandle, descs, &count,
                                   offset);
  if (st == ESP_GATT_OK) {
    for (uint16_t i = 0; i < count; ++i) {
      if (descs[i].uuid.len == ESP_UUID_LEN_16 &&
          descs[i].uuid.uuid.uuid16 == ESP_GATT_UUID_CHAR_CLIENT_CONFIG) {
        uint8_t enableNotify[2] = {0x01, 0x00};
        if (charHandle == amsEntityUpdateHandle)
          amsEntityUpdateCccd = descs[i].handle;
        else if (charHandle == ancsSourceHandle)
          ancsSourceCccd = descs[i].handle;
        else if (charHandle == ancsDataHandle)
          ancsDataCccd = descs[i].handle;
        esp_ble_gattc_write_char_descr(
            gattc_if, connId, descs[i].handle, sizeof(enableNotify),
            enableNotify, ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);
        break;
      }
    }
  }
  free(descs);
}

static void appleSendAMSSubscriptions() {
  if (!amsEntityUpdateHandle || appleGattcIf == ESP_GATT_IF_NONE ||
      appleGattcConnId == 0xFFFF)
    return;
  // Player: app name, playback info (state,rate,elapsed). Track: artist, album,
  // title, duration.
  static uint8_t playerRequest[] = {0, 0, 1};
  static uint8_t trackRequest[] = {2, 0, 1, 2, 3};
  esp_ble_gattc_write_char(appleGattcIf, appleGattcConnId,
                           amsEntityUpdateHandle, sizeof(playerRequest),
                           playerRequest, ESP_GATT_WRITE_TYPE_RSP,
                           ESP_GATT_AUTH_REQ_NONE);
  esp_ble_gattc_write_char(appleGattcIf, appleGattcConnId,
                           amsEntityUpdateHandle, sizeof(trackRequest),
                           trackRequest, ESP_GATT_WRITE_TYPE_RSP,
                           ESP_GATT_AUTH_REQ_NONE);
  appleAMSReady = true;
  Serial.println("[APPLE] AMS notifications enabled; subscribed to player + "
                 "track metadata.");
}

// Opens the virtual GATT-client connection on the iPhone's existing link.
static void appleOpenVirtualLink(esp_gatt_if_t gattc_if) {
  if (!appleHaveBda)
    return;
  appleOpenRequested = true;
  appleLastOpenTryMs = millis();
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  esp_ble_gatt_creat_conn_params_t cp = {};
  memcpy(cp.remote_bda, appleRemoteBda, ESP_BD_ADDR_LEN);
  cp.remote_addr_type = BLE_ADDR_TYPE_RANDOM;
  cp.own_addr_type = BLE_ADDR_TYPE_PUBLIC;
  cp.is_direct = true;
  cp.is_aux = false;
  cp.phy_mask = 0;
  esp_err_t err = esp_ble_gattc_enh_open(gattc_if, &cp);
#else
  esp_err_t err =
      esp_ble_gattc_open(gattc_if, appleRemoteBda, BLE_ADDR_TYPE_RANDOM, true);
#endif
  Serial.printf("[APPLE] Open virtual GATT-client link: %s (0x%x)\n",
                err == ESP_OK ? "requested" : "FAILED", err);
}

static void appleGattcEventHandler(esp_gattc_cb_event_t event,
                                   esp_gatt_if_t gattc_if,
                                   esp_ble_gattc_cb_param_t *param) {
  switch (event) {
  case ESP_GATTC_REG_EVT:
    if (param->reg.status == ESP_GATT_OK) {
      appleGattcIf = gattc_if;
      Serial.printf("[APPLE] GATTC app registered, interface=%d\n", gattc_if);
    } else {
      Serial.printf("[APPLE] GATTC registration failed: %d\n",
                    param->reg.status);
    }
    break;

  case ESP_GATTC_CONNECT_EVT:
    memcpy(appleRemoteBda, param->connect.remote_bda, ESP_BD_ADDR_LEN);
    appleHaveBda = true;
    appleOpenVirtualLink(gattc_if);
    break;

  case ESP_GATTC_OPEN_EVT:
    if (param->open.status != ESP_GATT_OK) {
      Serial.printf("[APPLE] GATTC open failed: %d\n", param->open.status);
      appleOpenRequested = false; // loop() fallback may retry (rate limited)
      break;
    }
    appleGattcConnId = param->open.conn_id;
    appleGattcOpen = true;
    appleMtuReady = false;
    memcpy(appleRemoteBda, param->open.remote_bda, ESP_BD_ADDR_LEN);
    appleDiscoveryPending = true;
    appleDiscoveryStarted = false;
    esp_ble_set_encryption(appleRemoteBda, ESP_BLE_SEC_ENCRYPT_NO_MITM);
    esp_ble_gattc_send_mtu_req(gattc_if, appleGattcConnId);
    Serial.printf(
        "[APPLE] GATT-client link open, conn_id=%u; waiting for encryption.\n",
        appleGattcConnId);
    break;

  case ESP_GATTC_CFG_MTU_EVT:
    if (param->cfg_mtu.status == ESP_GATT_OK)
      appleMtu = param->cfg_mtu.mtu;
    else
      appleMtu = 23;
    appleMtuReady = true;
    Serial.printf("[APPLE] MTU=%u; service discovery queued.\n", appleMtu);
    appleDiscoveryPending = true;
    break;

  case ESP_GATTC_SEARCH_RES_EVT:
    if (param->search_res.srvc_id.uuid.len == ESP_UUID_LEN_128) {
      const uint8_t *u = param->search_res.srvc_id.uuid.uuid.uuid128;
      if (appleSearchTarget == 1 && memcmp(u, UUID_AMS_SERVICE, 16) == 0) {
        amsServiceStart = param->search_res.start_handle;
        amsServiceEnd = param->search_res.end_handle;
      } else if (appleSearchTarget == 2 &&
                 memcmp(u, UUID_ANCS_SERVICE, 16) == 0) {
        ancsServiceStart = param->search_res.start_handle;
        ancsServiceEnd = param->search_res.end_handle;
      }
    }
    break;

  case ESP_GATTC_SEARCH_CMPL_EVT:
    if (param->search_cmpl.status != ESP_GATT_OK) {
      Serial.printf("[APPLE] Service search failed: %d\n",
                    param->search_cmpl.status);
      if (appleSearchTarget == 2) {
        appleSearchFinished = true;
        appleLastSearchMs = millis();
      }
    } else if (appleSearchTarget == 1) {
      if (amsServiceStart && !appleAMSReady) {
        Serial.println(
            "[APPLE] AMS service found; discovering characteristics.");
        appleDiscoverCharacteristics(gattc_if, param->search_cmpl.conn_id,
                                     amsServiceStart, amsServiceEnd, 1);
      } else if (!amsServiceStart) {
        Serial.println("[APPLE] AMS service not published by iOS yet.");
      }
      appleStartServiceSearch(2);
    } else if (appleSearchTarget == 2) {
      if (ancsServiceStart && !appleANCSReady) {
        Serial.println(
            "[APPLE] ANCS service found; discovering characteristics.");
        appleDiscoverCharacteristics(gattc_if, param->search_cmpl.conn_id,
                                     ancsServiceStart, ancsServiceEnd, 2);
      } else if (!ancsServiceStart) {
        Serial.println("[APPLE] ANCS service not published; check iPhone "
                       "pairing/notification access.");
      }
      appleSearchFinished = true;
      appleLastSearchMs = millis();
    }
    break;

  case ESP_GATTC_REG_FOR_NOTIFY_EVT:
    if (param->reg_for_notify.status == ESP_GATT_OK) {
      appleEnableNotificationsForHandle(gattc_if, appleGattcConnId,
                                        param->reg_for_notify.handle);
    } else {
      Serial.printf("[APPLE] Notification registration failed for 0x%04X: %d\n",
                    param->reg_for_notify.handle, param->reg_for_notify.status);
    }
    break;

  case ESP_GATTC_WRITE_DESCR_EVT:
    if (param->write.status != ESP_GATT_OK) {
      Serial.printf("[APPLE] CCCD write failed: status=%d\n",
                    param->write.status);
      break;
    }
    if (param->write.handle == amsEntityUpdateCccd)
      appleSendAMSSubscriptions();
    if (param->write.handle == ancsSourceCccd)
      appleANCSSourceEnabled = true;
    if (param->write.handle == ancsDataCccd)
      appleANCSDataEnabled = true;
    appleANCSReady = appleANCSSourceEnabled && appleANCSDataEnabled;
    if (appleANCSReady)
      Serial.println("[APPLE] ANCS notifications enabled. iOS may now display "
                     "the notification-sharing prompt.");
    break;

  case ESP_GATTC_NOTIFY_EVT:
    appleHandleNotify(param->notify.handle, param->notify.value,
                      param->notify.value_len);
    break;

  case ESP_GATTC_DISCONNECT_EVT:
    appleResetState();
    Serial.printf("[APPLE] GATTC disconnected, reason=0x%02X\n",
                  param->disconnect.reason);
    break;

  default:
    break;
  }
}

static void initAppleGattc() {
  if (appleGattcStarted)
    return;
  // BLEDevice::init() already registered its internal Bluedroid GATTC
  // dispatcher. Attach our handler through its supported extension hook; do not
  // replace the stack callback that the Arduino BLE server relies on.
  BLEDevice::setCustomGattcHandler(appleGattcEventHandler);
  esp_err_t err = esp_ble_gattc_app_register(APPLE_GATTC_APP_ID);
  if (err != ESP_OK) {
    Serial.printf("[APPLE] GATTC app registration failed: 0x%x\n", err);
    return;
  }
  esp_ble_gatt_set_local_mtu(185);
  appleGattcStarted = true;
  Serial.println("[APPLE] Native AMS/ANCS GATTC client initialized.");
}

// Fallback: if Bluedroid never raised ESP_GATTC_CONNECT_EVT for the incoming
// iPhone link, open the virtual client link ourselves 1.5 s after connect.
static void serviceAppleLinkFallback() {
  if (!appleGattcStarted || appleGattcIf == ESP_GATT_IF_NONE)
    return;
  if (!phoneConnected || appleGattcOpen || appleOpenRequested || !appleHaveBda)
    return;
  if ((uint32_t)(millis() - connectedMs) < 1500)
    return;
  if ((uint32_t)(millis() - appleLastOpenTryMs) < 5000)
    return;
  appleOpenVirtualLink(appleGattcIf);
}

static void serviceAppleDiscovery() {
  if (!appleGattcOpen || !appleMtuReady)
    return;
  // Wait for link encryption (iOS refuses AMS/ANCS on an unencrypted link),
  // but do not wait forever on an already-bonded reconnect.
  if (!linkSecured && (uint32_t)(millis() - connectedMs) < 5000)
    return;

  // iOS may publish AMS/ANCS after bonding. Retry service discovery every
  // 15 seconds until both services have been made available.
  if (appleSearchFinished && (!appleAMSReady || !appleANCSReady) &&
      (uint32_t)(millis() - appleLastSearchMs) > 15000) {
    appleSearchFinished = false;
    appleDiscoveryStarted = false;
    appleDiscoveryPending = true;
    amsServiceStart = amsServiceEnd = 0;
    ancsServiceStart = ancsServiceEnd = 0;
  }
  if (!appleDiscoveryPending || appleDiscoveryStarted)
    return;
  appleDiscoveryPending = false;
  appleDiscoveryStarted = true;
  Serial.println("[APPLE] Link encrypted; discovering AMS and ANCS services.");
  appleStartServiceSearch(1);
}

static void servicePendingANCSRequest() {
  if (!appleANCSReady || !ancsControlPointHandle || !appleGattcOpen ||
      appleGattcIf == ESP_GATT_IF_NONE || appleGattcConnId == 0xFFFF)
    return;
  bool pending = false;
  uint32_t uid = 0;
  portENTER_CRITICAL(&appleMux);
  if (ancsRequestPending) {
    pending = true;
    uid = ancsPendingUID;
    ancsRequestPending = false;
  }
  portEXIT_CRITICAL(&appleMux);
  if (!pending)
    return;

  // ANCS Get Notification Attributes: app identifier (0), title (1, max 64),
  // message (3, max 96). The response may arrive in multiple notifications.
  static uint8_t request[12];
  request[0] = 0;
  request[1] = (uint8_t)(uid & 0xFF);
  request[2] = (uint8_t)((uid >> 8) & 0xFF);
  request[3] = (uint8_t)((uid >> 16) & 0xFF);
  request[4] = (uint8_t)((uid >> 24) & 0xFF);
  request[5] = 0;
  request[6] = 1;
  request[7] = 64;
  request[8] = 0;
  request[9] = 3;
  request[10] = 96;
  request[11] = 0;
  ancsResetParser();
  esp_err_t err = esp_ble_gattc_write_char(
      appleGattcIf, appleGattcConnId, ancsControlPointHandle, sizeof(request),
      request, ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);
  if (err != ESP_OK)
    Serial.printf("[APPLE] ANCS attribute request failed: 0x%x\n", err);
}

static bool callRinging() {
  portENTER_CRITICAL(&appleMux);
  bool r = callActive;
  portEXIT_CRITICAL(&appleMux);
  return r;
}

// True while a call is ringing and the user has not pushed the stick to
// silence the indicator.
static bool callAlerting() {
  portENTER_CRITICAL(&appleMux);
  bool r = callActive && !callIgnored;
  portEXIT_CRITICAL(&appleMux);
  return r;
}

// ANCS "Perform Notification Action" on the ringing call:
//   ANCS_ACTION_POSITIVE = answer, ANCS_ACTION_NEGATIVE = decline.
static bool ancsCallAction(uint8_t actionId) {
  if (!appleANCSReady || !ancsControlPointHandle || !appleGattcOpen ||
      appleGattcIf == ESP_GATT_IF_NONE || appleGattcConnId == 0xFFFF) {
    Serial.println("[CALL] ANCS not ready - cannot answer/decline.");
    return false;
  }
  portENTER_CRITICAL(&appleMux);
  bool active = callActive;
  uint32_t uid = callUID;
  portEXIT_CRITICAL(&appleMux);
  if (!active)
    return false;

  static uint8_t cmd[6];
  cmd[0] = 2; // CommandIDPerformNotificationAction
  cmd[1] = (uint8_t)(uid & 0xFF);
  cmd[2] = (uint8_t)((uid >> 8) & 0xFF);
  cmd[3] = (uint8_t)((uid >> 16) & 0xFF);
  cmd[4] = (uint8_t)((uid >> 24) & 0xFF);
  cmd[5] = actionId;
  esp_err_t err = esp_ble_gattc_write_char(
      appleGattcIf, appleGattcConnId, ancsControlPointHandle, sizeof(cmd), cmd,
      ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);
  Serial.printf("[CALL] %s call UID %lu: %s\n",
                actionId == ANCS_ACTION_POSITIVE ? "Answer" : "Decline",
                (unsigned long)uid, err == ESP_OK ? "sent" : "FAILED");
  return err == ESP_OK;
}

#if OTA_BUILD
// ======================================================================
//  WiFi & ArduinoOTA Wireless Flashing (on demand, password protected)
// ======================================================================
// WiFi competes with BLE and the radios for current and airtime, so it runs
// only while an update is wanted: started by holding PUSH at power-on or by
// the serial command 'o', and stopped after OTA_WINDOW_MS unless an update is
// in progress.
void startOta() {
  if (otaActive)
    return;
  Serial.println("\n[WiFi/OTA] Starting wireless flashing...");

  WiFi.persistent(false);
  WiFi.disconnect(true);
  delay(50);

  bool connected = false;
  if (strlen(WIFI_STA_SSID) > 0) {
    Serial.printf("[WiFi] Connecting to network: %s\n", WIFI_STA_SSID);
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_STA_SSID, WIFI_STA_PASS);

    uint32_t startMs = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - startMs < 5000) {
      delay(200);
      Serial.print(".");
    }
    Serial.println();

    if (WiFi.status() == WL_CONNECTED) {
      connected = true;
      otaIP = WiFi.localIP().toString();
      Serial.printf("[WiFi] Connected! IP: %s\n", otaIP.c_str());
    } else {
      Serial.println("[WiFi] Could not connect. Starting Access Point mode...");
    }
  }

  if (!connected) {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, OTA_AP_PASSWORD);
    otaIP = WiFi.softAPIP().toString();
    Serial.printf("[WiFi] Access Point '%s' started, IP: %s\n", AP_SSID,
                  otaIP.c_str());
  }

  // Moderate WiFi output power to protect the 3.3V rail
  WiFi.setTxPower(WIFI_POWER_11dBm);

  ArduinoOTA.setHostname("Helmet-Remote");
  ArduinoOTA.setPort(3232);
  ArduinoOTA.setPassword(OTA_PASSWORD);

  ArduinoOTA
      .onStart([]() {
        otaUpdating = true;
        for (int i = 0; i < 3; i++) {
          if (radioOK[i]) {
            deselectAllCSN();
            radios[i]->powerDown();
          }
        }
        Serial.println("\n[OTA] Update started! Writing to flash...");
      })
      .onEnd([]() {
        Serial.println("\n[OTA] Update completed! Rebooting...");
      })
      .onProgress([](unsigned int progress, unsigned int total) {
        static unsigned int lastPct = 0;
        unsigned int pct = (progress / (total / 100));
        if (pct != lastPct && pct % 10 == 0) {
          lastPct = pct;
          Serial.printf("[OTA] Progress: %u%%\n", pct);
        }
      })
      .onError([](ota_error_t error) {
        otaUpdating = false;
        Serial.printf("[OTA] Error[%u]\n", error);
      });

  ArduinoOTA.begin();
  otaActive = true;
  otaStartMs = millis();
  Serial.printf("[WiFi/OTA] Ready: 'Helmet-Remote' at %s, port 3232. Switches "
                "off in %lu s.\n\n",
                otaIP.c_str(), (unsigned long)(OTA_WINDOW_MS / 1000));
}

void stopOta(const char *why) {
  if (!otaActive)
    return;
  ArduinoOTA.end();
  WiFi.softAPdisconnect(true);
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  otaActive = false;
  otaUpdating = false;
  Serial.printf("[WiFi/OTA] Switched off (%s).\n", why);
}
#endif

// ======================================================================
//  Joystick actions
// ======================================================================
// Current song position from AMS. Returns false if it is not known.
static bool songElapsed(float &el) {
  portENTER_CRITICAL(&appleMux);
  bool have = appleAMSReady && elapsedStamp != 0;
  float base = elapsedBase, rate = playRate;
  uint8_t st = playState;
  uint32_t stamp = elapsedStamp;
  portEXIT_CRITICAL(&appleMux);
  if (!have)
    return false;
  el = base;
  if (st == 1)
    el += ((uint32_t)(millis() - stamp) / 1000.0f) * rate;
  return true;
}

// iOS "Previous Track": more than ~3 s into a song it restarts the song;
// within the first ~3 s it jumps to the previous song instead.
#define RESTART_WINDOW_S 3.0f

// DOWN x 2: play the current song from the start.
void playFromStart() {
  float el;
  if (songElapsed(el) && el < RESTART_WINDOW_S) {
    setAction("START"); // already at the start; PREV would skip back a song
    return;
  }
  tapKey(BIT_PREV);
  setAction("RESTART");
}

// DOWN: play/pause toggle. Pauses when playing, resumes when paused.
void pauseMusic() {
  portENTER_CRITICAL(&appleMux);
  bool known = appleAMSReady && elapsedStamp != 0;
  uint8_t st = playState;
  portEXIT_CRITICAL(&appleMux);
  tapKey(BIT_PLAYPAUSE);
  if (!known)
    setAction("PLAY/PAUSE");
  else
    setAction(st == 1 ? "PAUSE" : "RESUME");
}

void handleJoystick(Dir d) {
  Serial.printf("[JOY] %s\n", DIR_NAMES[d]);
  if (!isBleConnected()) {
    setAction("NO PHONE");
    return;
  }

  switch (d) {
  case D_UP: // next song
    downPending = false;
    tapKey(BIT_NEXT);
    setAction("NEXT");
    break;

  case D_DOWN: // single = pause, double = play song from the start
    if (downPending && (uint32_t)(millis() - downPendingMs) <= DOUBLE_MS) {
      downPending = false;
      playFromStart();
    } else {
      downPendingMs = millis();
      downPending = true; // decided in loop() once DOUBLE_MS has passed
    }
    break;

  case D_LEFT: // answer call
    if (!callRinging())
      setAction("NO CALL");
    else
      setAction(ancsCallAction(ANCS_ACTION_POSITIVE) ? "ANSWER" : "CALL ERR");
    break;

  case D_RIGHT: // decline call
    if (!callRinging())
      setAction("NO CALL");
    else
      setAction(ancsCallAction(ANCS_ACTION_NEGATIVE) ? "DECLINE" : "CALL ERR");
    break;

  case D_PUSH: // ignore call: stop the ringing LED pattern, phone keeps ringing
    if (callRinging()) {
      portENTER_CRITICAL(&appleMux);
      callIgnored = true;
      portEXIT_CRITICAL(&appleMux);
      setAction("IGNORED");
    }
    break;

  default:
    break;
  }
}

// ======================================================================
//  Reset diagnostics
// ======================================================================
static const char *resetReasonText(esp_reset_reason_t reason) {
  switch (reason) {
  case ESP_RST_POWERON:
    return "POWERON";
  case ESP_RST_EXT:
    return "EXTERNAL_RESET";
  case ESP_RST_SW:
    return "SOFTWARE_RESET";
  case ESP_RST_PANIC:
    return "PANIC";
  case ESP_RST_INT_WDT:
    return "INTERRUPT_WDT";
  case ESP_RST_TASK_WDT:
    return "TASK_WDT";
  case ESP_RST_WDT:
    return "OTHER_WDT";
  case ESP_RST_DEEPSLEEP:
    return "DEEPSLEEP";
  case ESP_RST_BROWNOUT:
    return "BROWNOUT";
  case ESP_RST_SDIO:
    return "SDIO";
  default:
    return "OTHER/UNKNOWN";
  }
}

static bool isAbnormalReset(esp_reset_reason_t r) {
  return r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT ||
         r == ESP_RST_WDT || r == ESP_RST_BROWNOUT;
}

// ======================================================================
//  Setup & Loop
// ======================================================================
void setup() {
#if DEBUG_DISABLE_BROWNOUT
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0); // diagnostic only
#endif

  setCpuFrequencyMhz(160); // set before Serial so the baud rate stays correct
  Serial.begin(115200);
  delay(100);
  Serial.println();
  Serial.println("\n========== ESP32 BOOT ==========");

  // ---- Reset report + breadcrumb from the previous run ----
  const esp_reset_reason_t resetReason = esp_reset_reason();
  uint8_t prevStage = ST_NONE;
  if (rtcMagic == BOOT_MAGIC && resetReason != ESP_RST_POWERON)
    prevStage = rtcStage;
  rtcMagic = BOOT_MAGIC;
  markStage(ST_BOOT);

  Serial.printf("Reset reason: %s (%d)\n", resetReasonText(resetReason),
                (int)resetReason);
  const bool prevFailed = isAbnormalReset(resetReason);
  if (prevFailed)
    Serial.printf("*** Previous run died during stage: %s ***\n",
                  prevStage < ST_COUNT ? STAGE_NAMES[prevStage] : "?");
  Serial.printf("Free heap: %u bytes\n", (unsigned)ESP.getFreeHeap());

  pinMode(2, OUTPUT);
  digitalWrite(2, HIGH);

  // nRF24 CSN lines HIGH and CE lines LOW right away, so no radio is ever
  // selected or transmitting while BLE starts. (A freshly powered nRF24 sits
  // in power-down, so it draws almost nothing during BLE start-up.)
  for (int i = 0; i < 3; i++) {
    pinMode(radioCSN[i], OUTPUT);
    digitalWrite(radioCSN[i], HIGH);
    pinMode(radioCE[i], OUTPUT);
    digitalWrite(radioCE[i], LOW);
  }

  // After a brownout give the supply caps a moment to recover.
  if (resetReason == ESP_RST_BROWNOUT)
    delay(1000);

  // ---- 1. BLE: start advertising immediately ----
  Serial.println("[BOOT] Starting BLE stack and HID services...");
  bleInit();
  Serial.println("[BOOT] BLE advertising as 'Helmet Remote'.");
  Serial.println("[BOOT] iPhone: Settings > Bluetooth > Helmet Remote "
                 "(a bonded iPhone reconnects automatically).");

  // First-time setup: with no saved pairings, nothing could connect, so open
  // the pairing window.
  if (esp_ble_get_bond_device_num() == 0) {
    Serial.println("[BOOT] No saved pairings.");
    openPairingWindow();
  }

#if ENABLE_APPLE_MEDIA_INFO
  // Apple AMS/ANCS client (song info + incoming calls).
  markStage(ST_APPLE);
  initAppleGattc();
#endif

  // ---- 2. Joystick: calibrate the resting centre ----
  markStage(ST_JOY);
  Serial.println("[BOOT] Initializing joystick...");
  joyOK = initJoystick();

  // PUSH held at power-on requests OTA (and must not count as a long press).
  const bool pushAtBoot = digitalRead(PIN_JOY_SW) == LOW;
  pushIgnoreUntilRelease = pushAtBoot;

  // ---- 3. nRF24: probe/configure, print which modules are active ----
  markStage(ST_RADIO);
  Serial.println("[BOOT] Initializing nRF24 radios...");
  initRadios();
  printRadioStatus();

#if OTA_BUILD
  if (pushAtBoot) {
    Serial.println("[BOOT] PUSH held at power-on: starting OTA.");
    startOta();
  } else {
    Serial.println("[BOOT] OTA is off (hold PUSH at power-on, or send 'o').");
  }
#endif

  markStage(ST_RUNNING);
  Serial.println("========== SETUP COMPLETE ==========");
}

void loop() {
#if OTA_BUILD
  if (otaActive) {
    ArduinoOTA.handle();
    if (otaUpdating) {
      delay(2);
      return; // Dedicate 100% CPU to flash programming while update is in
              // progress
    }
    if ((uint32_t)(millis() - otaStartMs) > OTA_WINDOW_MS)
      stopOta("no update started in time");
  }
#endif

  // Pairing window times out.
  if (pairingWindow && (uint32_t)(millis() - pairingStartMs) > PAIRING_WINDOW_MS)
    closePairingWindow("timed out");

  // Arm the radios once BLE start-up current spikes are over.
  if (!radiosArmed && (uint32_t)(millis() - bleUpMs) > 3000)
    armRadios();

  // Drain and process RF packets, send queued relays and beacons
  radioPoll();

  // Serial Monitor Command Processor
  while (Serial.available()) {
    char c = Serial.read();
    if (c == 'x')
      clearAllBonds();
    else if (c == 'r')
      printRadioDiagnostics();
    else if (c == 's')
      printRadioStatus();
    else if (c == '1')
      sendTestPing(0);
    else if (c == '2')
      sendTestPing(1);
    else if (c == '3')
      sendTestPing(2);
    else if (c == 'b' || c == 't')
      sendBeacon();
    else if (c == 'n')
      printNeighbors();
    else if (c == 'g')
      sendControl(PKT_GROUP_JOIN, 0);
    else if (c == 'l')
      sendControl(PKT_GROUP_LEAVE, 0);
    else if (c == 'k')
      sendControl(PKT_PAIR_REQ, 0);
    else if (c == 'p')
      openPairingWindow();
    else if (c == 'o') {
#if OTA_BUILD
      startOta();
#else
      Serial.println("OTA not built in (needs secrets.h and ENABLE_OTA 1).");
#endif
    } else if (c == 'j') {
      Serial.printf("[JOY] X=%d Y=%d (centre %u / %u) SW=%s  %s\n",
                    analogRead(PIN_JOY_X), analogRead(PIN_JOY_Y), joyCenterX,
                    joyCenterY,
                    digitalRead(PIN_JOY_SW) == LOW ? "PRESSED" : "released",
                    joyOK ? "" : "(joystick NOT detected)");
    } else if (c == 'c') {
      joyOK = initJoystick(); // re-measure centre (leave the stick alone)
    } else if (c == 'd') {
      joyDebug = !joyDebug;
      Serial.printf("[JOY] debug output %s\n", joyDebug ? "ON" : "OFF");
    }
  }

  // Apple link: fallback open, then discovery after encryption, then queued
  // ANCS detail requests (all from loop context, not BT callbacks).
#if ENABLE_APPLE_MEDIA_INFO
  serviceAppleLinkFallback();
  serviceAppleDiscovery();
  servicePendingANCSRequest();
#endif

  // Re-attempt joystick detection every 3 s if it was not found at boot.
  static uint32_t lastInitTry = 0;
  if (!joyOK && millis() - lastInitTry > 3000) {
    lastInitTry = millis();
    joyOK = initJoystick();
  }

  // Joystick polling every 10 ms.
  static uint32_t lastJoyPollMs = 0;
  if (joyOK && (uint32_t)(millis() - lastJoyPollMs) >= JOY_POLL_MS) {
    lastJoyPollMs = millis();
    Dir d = joyPoll();
    if (d != D_NONE)
      handleJoystick(d);
  }

  // PUSH held for PAIRING_HOLD_MS (while no call is ringing) opens the
  // pairing window.
  static bool pushHeld = false, pushLongDone = false;
  static uint32_t pushSinceMs = 0;
  if (joyOK && swStable == LOW) {
    if (!pushHeld) {
      pushHeld = true;
      pushSinceMs = millis();
      pushLongDone = pushIgnoreUntilRelease;
    } else if (!pushLongDone &&
               (uint32_t)(millis() - pushSinceMs) >= PAIRING_HOLD_MS &&
               !callRinging()) {
      pushLongDone = true;
      openPairingWindow();
    }
  } else if (joyOK) {
    pushHeld = false;
    pushIgnoreUntilRelease = false;
  }

  // A single DOWN becomes "pause" once no second DOWN followed.
  if (downPending && (uint32_t)(millis() - downPendingMs) > DOUBLE_MS) {
    downPending = false;
    pauseMusic();
  }

  // Onboard LED (GPIO 2), highest priority first:
  //   pairing window open  = fast blink (125 ms)
  //   call ringing         = medium blink (300 ms)
  //   OTA running          = short flash once a second
  //   phone connected      = slow blink (1 s)
  //   advertising          = solid on
  uint32_t now = millis();
  bool led;
  if (pairingWindow)
    led = (now % 250) < 125;
  else if (callAlerting())
    led = (now % 600) < 300;
#if OTA_BUILD
  else if (otaActive)
    led = (now % 1000) < 100;
#endif
  else if (isBleConnected())
    led = (now % 1000) < 500;
  else
    led = true;
  digitalWrite(2, led ? HIGH : LOW);

  delay(2);
}
