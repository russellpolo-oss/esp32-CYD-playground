#ifndef COMMON_WIFI_H
#define COMMON_WIFI_H

#include <Arduino.h>
#include <WiFi.h>
#include <map>
#include <vector>

// Convert an RSSI in dBm to a rough 0-100% signal strength.
int signalPercent(int rssi);

// Human-readable name for a WiFi auth mode (e.g. "WPA2").
const char* securityName(wifi_auth_mode_t security);

// Load SSID -> password pairs from the NVS namespace shared with
// wifi-login ("wifi_creds" / "keys"). Returns the record count.
size_t loadSavedPasswords(std::map<String, String>& saved);

// Scan for networks, pick the strongest signal one we have stored
// credentials for, and connect. Returns true when connected. On
// failure it reports the reason to Serial and the display, then
// blocks forever waiting for a reset. With waitOnError = false it
// returns false instead, so the app can ask for another network.
bool autoLoginToWifi(bool waitOnError = true);

#endif // COMMON_WIFI_H
