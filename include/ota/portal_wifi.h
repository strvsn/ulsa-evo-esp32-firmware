#pragma once

#include <WiFi.h>
#include <esp_wifi.h>
#include <cstring>

// Arduino-ESP32 2.0.17 WiFiGeneric.cpp: initialize the Arduino netifs and
// driver without esp_wifi_start(). WiFi.mode(WIFI_AP) alone starts beacons.
extern bool wifiLowLevelInit(bool persistent);

namespace portal_wifi {

inline bool japanSelected() {
  wifi_country_t country{};
  return esp_wifi_get_country(&country) == ESP_OK &&
         country.cc[0] == 'J' && country.cc[1] == 'P' &&
         country.policy == WIFI_COUNTRY_POLICY_MANUAL &&
         country.schan == 1 && country.nchan > 0 && country.nchan <= 14;
}

// After a forced stop the Arduino flag may no longer match the driver.
// Refuse further start attempts until a clean initialization on next boot.
inline bool& shutdownFault() {
  static bool fault = false;
  return fault;
}

inline bool stop() {
  // Arduino can report OFF when its internal start flag is false even
  // though the driver is initialized. Check the driver as well.
  const bool off = WiFi.mode(WIFI_OFF);
  if (!off) shutdownFault() = true;
  wifi_mode_t mode{};
  if (esp_wifi_get_mode(&mode) == ESP_ERR_WIFI_NOT_INIT) return off;

  // Do not hand control back to BLE while the AP may still be emitting.
  // A driver initialized without starting can legitimately be NOT_STARTED.
  for (;;) {
    const esp_err_t result = esp_wifi_stop();
    if (result == ESP_OK || result == ESP_ERR_WIFI_NOT_INIT ||
        result == ESP_ERR_WIFI_NOT_STARTED) return off;
    shutdownFault() = true;
    if (esp_wifi_set_mode(WIFI_MODE_NULL) == ESP_OK) return false;
    delay(100);
  }
}

inline const char* start(const char* ssid, const char* password, bool recovery,
                         uint8_t clients, const IPAddress& ip) {
  if (shutdownFault() || WiFi.getMode() != WIFI_OFF)
    return "WiFi not ready for a clean start";
  wifi_config_t config{};
  const size_t len = strlen(ssid);
  const size_t keyLen = strlen(password);
  if (!len || len > sizeof(config.ap.ssid) ||
      (recovery ? keyLen != 0 : keyLen < 8 || keyLen >= sizeof(config.ap.password))) {
    return "Invalid portal credentials";
  }
  memcpy(config.ap.ssid, ssid, len);
  config.ap.ssid_len = len;
  config.ap.channel = 1;
  config.ap.max_connection = clients;
  config.ap.beacon_interval = 100;
  config.ap.authmode = recovery ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
  if (!recovery) {
    memcpy(config.ap.password, password, keyLen);
    config.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
  }

  // Set storage explicitly on every attempt, even after a failed preflight.
  // Do not start a station or reuse the previous OTA session's AP settings.
  if (!wifiLowLevelInit(true) || esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK)
    return "WiFi driver init failed";
  if (esp_wifi_set_country_code("JP", false) != ESP_OK)
    return "WiFi JP selection failed";
  if (esp_wifi_set_mode(WIFI_MODE_AP) != ESP_OK ||
      esp_wifi_set_config(WIFI_IF_AP, &config) != ESP_OK)
    return "WiFi AP setup failed";

  wifi_config_t actual{};
  if (esp_wifi_get_config(WIFI_IF_AP, &actual) != ESP_OK ||
      actual.ap.channel != 1 || actual.ap.authmode != config.ap.authmode ||
      actual.ap.max_connection != clients || actual.ap.ssid_len != len ||
      memcmp(actual.ap.ssid, config.ap.ssid, len) != 0 ||
      (!recovery && memcmp(actual.ap.password, config.ap.password, keyLen) != 0))
    return "WiFi AP readback failed";
  if (!japanSelected()) return "WiFi JP readback failed";

  // Only this transition may start the radio. Keep Arduino's start/stop
  // bookkeeping in sync so the existing portal and DNS APIs keep working.
  if (!WiFi.mode(WIFI_AP)) return "SoftAP start failed";
  if (!WiFi.softAPConfig(ip, ip, IPAddress(255, 255, 255, 0)))
    return "SoftAP config failed";
  uint8_t primary = 0;
  wifi_second_chan_t secondary{};
  if (!japanSelected() || esp_wifi_get_channel(&primary, &secondary) != ESP_OK ||
      primary != 1) return "WiFi JP/channel verification failed";
  return nullptr;
}

}  // namespace portal_wifi
