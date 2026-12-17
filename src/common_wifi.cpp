#include "common_wifi.h"

#include <Preferences.h>
#include <Adafruit_ILI9341.h>
#include "common.h"

// The display object is defined by common.cpp, which each app
// includes as a single translation unit.
extern Adafruit_ILI9341 tft;

// NVS namespace shared with wifi-login.cpp.
static const char WIFI_CREDS_NAMESPACE[] = "wifi_creds";
static const char WIFI_CREDS_KEY[] = "keys";

// Timeout waiting for a connection attempt, in milliseconds.
static const uint32_t AUTO_LOGIN_TIMEOUT_MS = 20000;

size_t loadSavedPasswords(std::map<String, String>& saved) {
  saved.clear();

  Preferences prefs;
  if (!prefs.begin(WIFI_CREDS_NAMESPACE, true)) {
    Serial.println("NVS: Failed to open credentials namespace");
    return 0;
  }

  size_t keyLen = prefs.getBytesLength(WIFI_CREDS_KEY);
  if (keyLen == 0) {
    Serial.println("NVS: No saved credentials found");
    prefs.end();
    return 0;
  }

  std::vector<uint8_t> buf(keyLen);
  size_t bytesRead = prefs.getBytes(WIFI_CREDS_KEY, buf.data(), keyLen);
  prefs.end();

  if (bytesRead != keyLen) {
    Serial.println("NVS: Failed to read credentials");
    return 0;
  }

  // Format: [len:1][ssid bytes]['\0'][pass bytes]['\0']...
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

    size_t start = i;
    while (i < keyLen && buf[i] != 0)
      i++;

    if (i >= keyLen) {
      Serial.println("NVS: Invalid password record");
      break;
    }

    String pass(reinterpret_cast<const char*>(&buf[start]), i - start);
    i++; // Skip password terminator.

    saved[ssid] = pass;
    Serial.printf("NVS: Loaded credentials for '%s'\n", ssid.c_str());
  }

  Serial.printf("NVS: Total credentials loaded: %d\n",
                (int)saved.size());
  return saved.size();
}

namespace {

void displayWifiError(const char* title, const char* detail) {
  Serial.println(title);
  if (detail != nullptr) {
    Serial.println(detail);
  }

  tft.fillScreen(ILI9341_BLACK);
  tft.setTextWrap(true);
  tft.setTextColor(ILI9341_RED);
  tft.setTextSize(2);
  tft.setCursor(8, 12);
  tft.println(title);
  if (detail != nullptr) {
    tft.setTextColor(ILI9341_WHITE);
    tft.println();
    tft.println(detail);
  }
}

} // namespace

bool autoLoginToWifi() {
  std::map<String, String> saved;
  size_t savedCount = loadSavedPasswords(saved);

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(500);

  if (savedCount == 0) {
    displayWifiError("No saved Wi-Fi credentials",
                     "Add a network from the Wi-Fi Login app first.");
    while (true) {
      delay(1000);
    }
  }

  Serial.printf("Scanning for %d saved network(s)...\n", (int)savedCount);
  int count = WiFi.scanNetworks(false, true);

  if (count <= 0) {
    WiFi.scanDelete();
    displayWifiError("Wi-Fi scan failed", "No networks could be scanned.");
    while (true) {
      delay(1000);
    }
  }

  // Pick the strongest signal network we hold credentials for.
  String targetSSID;
  String targetPass;
  int targetRssi = INT32_MIN;

  for (int i = 0; i < count; i++) {
    String ssid = WiFi.SSID(i);
    auto it = saved.find(ssid);
    if (it == saved.end()) {
      continue;
    }

    int rssi = WiFi.RSSI(i);
    Serial.printf("Match: '%s' RSSI %d dBm (%s)\n", ssid.c_str(), rssi,
                  securityName(WiFi.encryptionType(i)));

    if (rssi > targetRssi) {
      targetRssi = rssi;
      targetSSID = ssid;
      targetPass = it->second;
    }
  }

  WiFi.scanDelete();

  if (targetSSID.isEmpty()) {
    displayWifiError("No saved networks found",
                     "None of the stored credentials match a network here.");
    while (true) {
      delay(1000);
    }
  }

  Serial.printf("Connecting to '%s' (%d dBm)...\n", targetSSID.c_str(),
                targetRssi);
  tft.fillScreen(ILI9341_BLACK);
  tft.setTextWrap(true);
  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(8, 12);
  tft.println("Connecting...");

  WiFi.begin(targetSSID.c_str(), targetPass.c_str());

  uint32_t started = millis();
  while (WiFi.status() != WL_CONNECTED &&
         millis() - started < AUTO_LOGIN_TIMEOUT_MS) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() != WL_CONNECTED) {
    displayWifiError("Wi-Fi login failed",
                     "Could not connect to the saved network.");
    while (true) {
      delay(1000);
    }
  }

  Serial.printf("Connected to '%s'. IP: %s RSSI: %d\n", targetSSID.c_str(),
                WiFi.localIP().toString().c_str(), WiFi.RSSI());
  return true;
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
