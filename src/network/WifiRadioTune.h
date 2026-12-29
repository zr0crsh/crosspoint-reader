#pragma once

#include <WiFi.h>

#include <cstring>

// Shared station radio tuning for X4 Classic:
// - 11 dBm TX power avoids RF self-interference and transient brownouts on the compact antenna.
// - Modem sleep disabled prevents beacon timeouts during handshakes and transfers.
// - Pinning to the strongest BSSID + channel stops mesh/dual-band APs from latching onto weak nodes.
namespace wifitune {

inline constexpr wifi_power_t STA_TX_POWER = WIFI_POWER_11dBm;

inline void applyRadioProfile() {
  WiFi.persistent(false);
  WiFi.setSleep(false);
  WiFi.setTxPower(STA_TX_POWER);
}

inline void connectStrongestAp(const char* ssid, const char* password) {
  if (!ssid || ssid[0] == '\0') return;
  WiFi.mode(WIFI_STA);
  applyRadioProfile();
  WiFi.disconnect(false, true);
  delay(300);

  int bestRssi = -127;
  int bestChannel = 0;
  uint8_t bestBssid[6] = {};
  bool found = false;

  const int count = WiFi.scanNetworks();
  for (int i = 0; i < count; ++i) {
    if (WiFi.SSID(i) == ssid && WiFi.RSSI(i) > bestRssi) {
      bestRssi = WiFi.RSSI(i);
      bestChannel = WiFi.channel(i);
      memcpy(bestBssid, WiFi.BSSID(i), 6);
      found = true;
    }
  }
  WiFi.scanDelete();

  const char* pw = (password && password[0] != '\0') ? password : nullptr;
  if (found) {
    WiFi.begin(ssid, pw, bestChannel, bestBssid);
  } else {
    WiFi.begin(ssid, pw);
  }
  WiFi.setTxPower(STA_TX_POWER);
}

