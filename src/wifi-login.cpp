
#include <SPI.h>
#include <WiFi.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include "defaults.h"
#include "common.cpp"
#include "common_touch.cpp"
#include "common_keyboard.h"
#include <SD.h>
#include <SPI.h>

// CYD Application Package Information
#define CYD_APP_NAME       "WiFi Login"
#define CYD_APP_VERSION    "1.0.0"
#define CYD_APP_ICON       "art/unknown.jpg"
#define CYD_APP_ID "wifi_login"

// Scan interval
const unsigned long SCAN_INTERVAL = 30000;
unsigned long lastScan = 0;

// Page state machine
enum Page { PAGE_SCAN, PAGE_SCANNING, PAGE_LOGIN };
Page currentPage = PAGE_SCAN;

// Selected network for login page
String selectedSSID;
int selectedSecurity = 0;

// Cache of scan results so taps work after WiFi.scanDelete()
struct NetEntry {
  String ssid;
  int rssi;
  wifi_auth_mode_t sec;
};
NetEntry netCache[16];
int netCacheCount = 0;

// Keyboard state
CydKbState kb;

// NVS storage for saved credentials
#include <Preferences.h>
Preferences prefs;

// Map of saved passwords: SSID -> password (kept in sync with NVS)
#include <map>
std::map<String, String> savedPasswords;


void loadSavedPasswords() {

  savedPasswords.clear();

  if (!prefs.begin("wifi_creds", true)) {
    Serial.println("NVS: Failed to open credentials namespace");
    return;
  }

  size_t keyLen = prefs.getBytesLength("keys");

  if (keyLen == 0) {
    Serial.println("NVS: No saved credentials found");
    prefs.end();
    return;
  }

  std::vector<uint8_t> buf(keyLen);

  size_t bytesRead = prefs.getBytes("keys", buf.data(), keyLen);

  prefs.end();

  if (bytesRead != keyLen) {
    Serial.println("NVS: Failed to read credentials");
    return;
  }

  size_t i = 0;

  while (i < keyLen) {

    uint8_t len = buf[i++];

    // Validate SSID length and remaining buffer.
    if (len == 0 || i + len >= keyLen) {
      Serial.println("NVS: Invalid SSID record");
      break;
    }

    String ssid(reinterpret_cast<const char*>(&buf[i]), len);
    i += len;

    // Verify SSID terminator.
    if (buf[i++] != 0) {
      Serial.println("NVS: Invalid SSID terminator");
      break;
    }

    // Find password terminator.
    size_t start = i;

    while (i < keyLen && buf[i] != 0)
      i++;

    if (i >= keyLen) {
      Serial.println("NVS: Invalid password record");
      break;
    }

    String pass(reinterpret_cast<const char*>(&buf[start]), i - start);

    i++; // Skip password terminator.

    savedPasswords[ssid] = pass;

    Serial.printf("NVS: Loaded credentials for '%s'\n", ssid.c_str());
  }

  Serial.printf("NVS: Total credentials loaded: %d\n",
                (int)savedPasswords.size());
}



void appendLoginToSdCard(const String& ssid, const String& pass);

const int SD_CARD_CS = 5;
const int SD_CARD_SCK = 18;
const int SD_CARD_MISO = 19;
const int SD_CARD_MOSI = 23;

bool sdCardMounted = false;

// The SD card and touchscreen share the ESP32's default SPI
// peripheral, so the bus must be re-pointed around every SD
// access and restored to the touch pins afterwards (same
// pattern as sdcard_test.cpp / menu.cpp).
bool selectSdBus() {
  SPI.end();
  return SPI.begin(SD_CARD_SCK, SD_CARD_MISO, SD_CARD_MOSI, SD_CARD_CS);
}

bool selectTouchBus() {
  SPI.end();
  return SPI.begin(TOUCH_CLK, TOUCH_MISO, TOUCH_MOSI, TOUCH_CS);
}

bool mountSdCard() {
  if (!selectSdBus()) {
    Serial.println("SD: SPI bus init failed");
    return false;
  }
  if (!SD.begin(SD_CARD_CS, SPI)) {
    Serial.println("SD: card mount failed");
    selectTouchBus();
    return false;
  }
  selectTouchBus();
  return true;
}

bool persistSavedPasswords() {
  // Rebuild the complete credentials blob.
  std::vector<uint8_t> buf;

  for (auto& entry : savedPasswords) {
    buf.push_back((uint8_t)entry.first.length());

    for (char c : entry.first)
      buf.push_back((uint8_t)c);

    buf.push_back(0);

    for (char c : entry.second)
      buf.push_back((uint8_t)c);

    buf.push_back(0);
  }

  if (!prefs.begin("wifi_creds", false)) {
    Serial.println("NVS: Failed to open credentials namespace");
    return false;
  }

  size_t written = prefs.putBytes("keys", buf.data(), buf.size());
  prefs.end();

  if (written != buf.size()) {
    Serial.printf("NVS: Write failed! Expected %u, wrote %u bytes\n",
                  (unsigned)buf.size(), (unsigned)written);
    return false;
  }

  Serial.printf("NVS: Saved %d credentials (%u bytes)\n",
                (int)savedPasswords.size(), (unsigned)written);
  return true;
}


void savePassword(const String& ssid, const String& pass) {

  // Update the map FIRST.
  savedPasswords[ssid] = pass;

  if (!persistSavedPasswords()) {
    return;
  }

  appendLoginToSdCard(ssid, pass);
}

// ==========================================
// SD card logging: append "<ssid>\t<password>\n"
// to /wifi-logins.txt in the card root.
// ==========================================

void initSdCard() {
  sdCardMounted = mountSdCard();
  if (sdCardMounted) {
    Serial.println("SD card ready");
  } else {
    Serial.println("SD card unavailable - logins will not be logged");
  }
}

void appendLoginToSdCard(const String& ssid, const String& pass) {
  if (!sdCardMounted) {
    Serial.println("SD not available - login not logged");
    return;
  }

  // Re-point the shared SPI bus at the card for this write.
  if (!selectSdBus()) {
    Serial.println("SD: SPI bus re-init failed");
    sdCardMounted = false;
    return;
  }
  if (!SD.begin(SD_CARD_CS, SPI)) {
    Serial.println("SD: card re-mount failed");
    selectTouchBus();
    sdCardMounted = false;
    return;
  }

  File file = SD.open("/wifi-logins.txt", FILE_APPEND);
  if (!file) {
    Serial.println("SD: could not open /wifi-logins.txt");
    return;
  }

  // Create the file with a header if this is the first login.
  if (file.size() == 0) {
    file.println("ssid\tpassword");
  }

  file.print(ssid);
  file.print('\t');
  file.println(pass);
  file.close();
  selectTouchBus();

  Serial.println("SD: login appended to /wifi-logins.txt");
}

void importLoginsFromSdCard() {
  if (!sdCardMounted) {
    Serial.println("SD: Cannot import logins; card unavailable");
    selectTouchBus();
    return;
  }

  if (!selectSdBus()) {
    Serial.println("SD: SPI bus re-init failed during login import");
    selectTouchBus();
    return;
  }
  if (!SD.begin(SD_CARD_CS, SPI)) {
    Serial.println("SD: card re-mount failed during login import");
    selectTouchBus();
    return;
  }

  File file = SD.open("/wifi-logins.txt", FILE_READ);
  if (!file) {
    Serial.println("SD: /wifi-logins.txt not found; no logins imported");
    selectTouchBus();
    return;
  }

  size_t importedCount = 0;
  while (file.available()) {
    String line = file.readStringUntil('\n');
    if (line.endsWith("\r")) {
      line.remove(line.length() - 1);
    }
    if (line.length() == 0 || line.equalsIgnoreCase("ssid\tpassword")) {
      continue;
    }

    int separator = line.indexOf('\t');
    if (separator <= 0) {
      Serial.println("SD: Ignoring malformed login record");
      continue;
    }

    String ssid = line.substring(0, separator);
    String pass = line.substring(separator + 1);
    if (ssid.length() > 32) {
      Serial.println("SD: Ignoring login record with invalid SSID length");
      continue;
    }

    savedPasswords[ssid] = pass;
    importedCount++;
  }
  file.close();

  selectTouchBus();

  if (importedCount == 0) {
    Serial.println("SD: No login records to import");
    return;
  }

  Serial.printf("SD: Imported %u login record(s)\n",
                (unsigned)importedCount);
  persistSavedPasswords();
}



// ==========================================
// Convert RSSI to percentage
// ==========================================

int signalPercent(int rssi) {
  if (rssi <= -100) {
    return 0;
  }
  if (rssi >= -50) {
    return 100;
  }
  return 2 * (rssi + 100);
}

const char* securityName(wifi_auth_mode_t security) {
  switch (security) {
    case WIFI_AUTH_OPEN:
      return "Open";
    case WIFI_AUTH_WEP:
      return "WEP";
    case WIFI_AUTH_WPA_PSK:
      return "WPA";
    case WIFI_AUTH_WPA2_PSK:
      return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:
      return "WPA/WPA2";
    case WIFI_AUTH_ENTERPRISE:
      return "Enterprise";
    case WIFI_AUTH_WPA3_PSK:
      return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:
      return "WPA2/3";
    case WIFI_AUTH_WAPI_PSK:
      return "WAPI";
    case WIFI_AUTH_OWE:
      return "OWE";
    case WIFI_AUTH_WPA3_ENT_192:
      return "WPA3-192";
    case WIFI_AUTH_WPA3_EXT_PSK:
      return "WPA3-EXT";
    case WIFI_AUTH_WPA3_EXT_PSK_MIXED_MODE:
      return "WPA3-EXT2";
    default:
      return "Unknown";
  }
}

// ==========================================
// Draw screen header
// ==========================================

void drawHeader() {

  tft.fillScreen(ILI9341_BLACK);

  tft.fillRect(0, 0, 320, 30, ILI9341_BLUE);

  tft.setTextSize(2);
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(8, 7);

  tft.print("System Info");

  tft.setTextSize(1);
  tft.setTextColor(ILI9341_YELLOW);

  tft.setCursor(8, 36);
  tft.print("SSID");

  tft.setCursor(184, 36);
  tft.print("SIGNAL");

  tft.setCursor(263, 36);
  tft.print("SECURITY");

  tft.drawFastHLine(0, 48, 320, ILI9341_DARKGREY);
}

// ==========================================
// Display scan results
// ==========================================

void displayNetworks(int count) {

  drawHeader();

  tft.setTextSize(1);
  tft.setTextColor(ILI9341_CYAN);

  tft.setCursor(8, 224);
  tft.printf("Networks found: %d", count);

  if (count == 0) {

    tft.setTextSize(2);
    tft.setTextColor(ILI9341_RED);
    tft.setCursor(25, 105);
    tft.print("No networks found");

    return;
  }

  // Maximum rows fitting on screen
  int rows = min(count, 7);

  for (int i = 0; i < rows; i++) {

    int y = 53 + (i * 24);

    String ssid = WiFi.SSID(i);

    if (ssid.length() == 0) {
      ssid = "<Hidden>";
    }

    // Keep SSID within its column
    if (ssid.length() > 18) {
      ssid = ssid.substring(0, 17) + "~";
    }

    int rssi = WiFi.RSSI(i);
    int percent = signalPercent(rssi);

    const char* security =
      securityName(WiFi.encryptionType(i));

    // Network name
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(8, y);

    tft.print(ssid);

    // Signal strength
    tft.setTextSize(1);
    tft.setTextColor(
      rssi > -65 ? ILI9341_GREEN :
      rssi > -80 ? ILI9341_YELLOW :
                   ILI9341_RED
    );

    tft.setCursor(184, y + 5);
    tft.printf("%d%%", percent);

    // Security
    tft.setTextColor(ILI9341_CYAN);
    tft.setCursor(263, y + 5);
    tft.print(security);

    // "P" badge: black on green, left of the security column,
    // shown when a password is saved for this SSID.
    auto it = savedPasswords.find(ssid);
    bool hasSavedPass = (it != savedPasswords.end() && it->second.length() > 0);
    if (hasSavedPass) {
      tft.fillRect(243, y + 3, 14, 14, ILI9341_GREEN);
      tft.setTextColor(ILI9341_BLACK);
      tft.setCursor(247, y + 6);
      tft.print("P");
    }

    // Row separator
    tft.drawFastHLine(
      5, y + 21, 310, ILI9341_DARKGREY
    );
  }

  if (count > 7) {
    tft.setTextColor(ILI9341_YELLOW);
    tft.setCursor(200, 224);
    tft.printf("+ %d more", count - 7);
  }
}

// ==========================================
// Perform Wi-Fi scan
// ==========================================

void scanNetworks() {

  Serial.println();
  Serial.println("Scanning for Wi-Fi networks...");

  // Pause scan-list touch handling while the screen shows
  // "Scanning Wi-Fi..." so a stray tap can't be misread.
  currentPage = PAGE_SCANNING;

  tft.fillScreen(ILI9341_BLACK);

  tft.setTextSize(2);
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(25, 95);
  tft.print("Scanning Wi-Fi...");

  int count = WiFi.scanNetworks(false, true);

  Serial.printf("Found %d networks\n", count);

  if (count >= 0) {

    for (int i = 0; i < count; i++) {

      Serial.printf(
        "%2d. %-32s RSSI: %4d dBm  %s\n",
        i + 1,
        WiFi.SSID(i).c_str(),
        (int)WiFi.RSSI(i),
        securityName(WiFi.encryptionType(i))
      );
    }

    // Cache results for tap handling (scan cache is deleted below)
    netCacheCount = min(count, 16);
    for (int i = 0; i < netCacheCount; i++) {
      netCache[i].ssid = WiFi.SSID(i);
      netCache[i].rssi = WiFi.RSSI(i);
      netCache[i].sec = WiFi.encryptionType(i);
    }

    displayNetworks(count);

  } else {

    tft.fillScreen(ILI9341_BLACK);
    tft.setTextColor(ILI9341_RED);
    tft.setTextSize(2);
    tft.setCursor(20, 100);
    tft.print("Scan failed");

    Serial.printf("Wi-Fi scan error: %d\n", count);
  }

  WiFi.scanDelete();

  // Only allow list taps once results are actually on screen.
  currentPage = PAGE_SCAN;

  lastScan = millis();
}

// ==========================================
// Login page: password entry with on-screen keyboard
// ==========================================

void drawLoginPage() {
  tft.fillScreen(ILI9341_BLACK);

  // Header
  tft.fillRect(0, 0, 320, 30, ILI9341_BLUE);
  tft.setTextSize(2);
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(8, 7);
  tft.print("Login to ");
  tft.print(selectedSSID);

  // Password input box
  tft.drawRect(8, 38, 304, 24, ILI9341_WHITE);
  tft.setTextSize(1);
  tft.setTextColor(ILI9341_YELLOW);
  tft.setCursor(12, 44);
  tft.print("Password:");

  // Keyboard area: y=66 to 240 (height 174)
  cydKeyboardBegin(tft, ts, kb, 0, 66, 320, 174);
}

void drawPasswordMask() {
  tft.fillRect(80, 38, 232, 24, ILI9341_BLACK);
  tft.setTextSize(1);
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(84, 44);

  tft.print(cydKeyboardBuffer);
}

void handleLoginPage() {
  int event = cydKeyboardUpdate(tft, ts, kb);

  if (event == 1) {
    // OK pressed: attempt connection
    currentPage = PAGE_SCAN; // placeholder; will be replaced
    Serial.printf("Attempting WiFi connection to %s\n", selectedSSID.c_str());

    tft.fillScreen(ILI9341_BLACK);
    tft.setTextSize(2);
    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(25, 100);
    tft.print("Connecting...");

    WiFi.begin(selectedSSID.c_str(), cydKeyboardBuffer);

    // Wait up to 15 seconds
    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 15000) {
      delay(500);
      Serial.print(".");
    }

    if (WiFi.status() == WL_CONNECTED) {
      Serial.println("\nConnected!");
      Serial.print("IP: ");
      Serial.println(WiFi.localIP());
      Serial.print("RSSI: ");
      Serial.println(WiFi.RSSI());

      // Save credentials for this SSID
      savePassword(selectedSSID, String(cydKeyboardBuffer));

      tft.fillScreen(ILI9341_BLACK);
      tft.setTextColor(ILI9341_GREEN);
      tft.setCursor(25, 100);
      tft.print("Connected!");
      tft.setCursor(25, 130);
      tft.printf("IP: %s", WiFi.localIP().toString().c_str());
    } else {
      Serial.println("\nConnection failed");
      tft.fillScreen(ILI9341_BLACK);
      tft.setTextColor(ILI9341_RED);
      tft.setCursor(25, 100);
      tft.print("Login failed");
    }

    delay(3000);
    drawHeader();
    return;
  }

  // Redraw masked password when buffer changes
  static int lastLen = 0;
  int curLen = strlen(cydKeyboardBuffer);
  if (curLen != lastLen) {
    drawPasswordMask();
    lastLen = curLen;
  }
}

// ==========================================
// Setup
// ==========================================

void setup() {
    setup_display();
    setup_touch();
        if (!cydStartup(CYD_APP_NAME, CYD_APP_VERSION)) {
        cydReturnToMenu();
        return;
    }
  Serial.begin(115200);

  // Backlight
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  // Initialize display
  displaySPI.begin(
    TFT_SCLK,
    TFT_MISO,
    TFT_MOSI,
    TFT_CS
  );

  tft.begin();
  tft.setRotation(1);

  // Initialize NVS for saved credentials
  loadSavedPasswords();
  Serial.printf("Loaded %d saved password(s)\n", (int)savedPasswords.size());

  // Initialize SD card for login logging
  initSdCard();
  importLoginsFromSdCard();

  // Initialize Wi-Fi in station mode
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();

  delay(500);

  Serial.println("ESP32 CYD Wi-Fi Scanner");

  // Initial scan
  scanNetworks();
}

// ==========================================
// Main loop
// ==========================================

void loop() {

  if (currentPage == PAGE_SCAN) {
    // Auto-rescan
    if (millis() - lastScan >= SCAN_INTERVAL) {
      scanNetworks();
    }

    // Handle touch on scan list
    if (ts.touched()) {
      TS_Point point = ts.getPoint();
      Serial.printf("RAW touch: x=%d y=%d\n", point.x, point.y);
      int px = constrain(map(point.x, 200, 3800, 0, SCREEN_WIDTH - 1), 0, SCREEN_WIDTH - 1);
      int py = constrain(map(point.y, 200, 3800, 0, SCREEN_HEIGHT - 1), 0, SCREEN_HEIGHT - 1);
      Serial.printf("MAPPED touch: px=%d py=%d\n", px, py);

      // Check if touch is in the network list area (y 53 to 224)
      if (py >= 53 && py < 224) {
        int row = (py - 53) / 24;
        Serial.printf("Touch row candidate: %d\n", row);
        if (row >= 0 && row < 7) {
          Serial.printf("Cached networks: %d\n", netCacheCount);
          if (netCacheCount > row) {
            selectedSSID = netCache[row].ssid;
            selectedSecurity = netCache[row].sec;
            Serial.printf("Selected network: %s (security %d)\n", selectedSSID.c_str(), selectedSecurity);

            // Skip login for open networks
            if (selectedSecurity == WIFI_AUTH_OPEN) {
              Serial.println("Open network - skipping login page");
              // TODO: auto-connect
            } else {
              currentPage = PAGE_LOGIN;
              drawLoginPage();
            }
          }
        }
      }
    }
  } else if (currentPage == PAGE_LOGIN) {
    handleLoginPage();
  }

  delay(100);
}
