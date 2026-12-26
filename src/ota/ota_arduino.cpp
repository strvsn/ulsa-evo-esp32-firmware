/**
 * @file ota_arduino.cpp
 * @brief SoftAP Web OTA portal lifecycle（legacy filename）
 * @date 2025-12-07
 * 
 * 一時SoftAP、DNS、HTTP serverの開始・停止を実装する。
 * LAN/STA ArduinoOTAは製品surfaceに含めない。
 */

#include "config/debug_config.h"
#include "ota_manager.h"
#include <M5Unified.h>
#include "portal_wifi.h"

// ============================================
// WiFi設定ポータル
// ============================================
bool OtaManager::startPortal() {
  if (!_initialized) {
    // M5.Log.println("Portal: Not initialized");
    return false;
  }

  if (_portalActive) {
    return true;
  }

  _portalStopDeadline.clear();
  _stm32WriteStartDeadline.clear();

  // Runtime code must never create an unprepared open AP. App sessions are
  // prepared after physical authorization; manual sessions are boot-held
  // Recovery sessions prepared with an explicit purpose.
  if (_portalToken[0] == '\0') {
    setLastError("Portal session not prepared");
    return false;
  }
  
  // M5.Log.println("Portal: Starting WiFi setup portal...");
  clearLastError();
  resetWebOtaProgress();
  snprintf(_portalIpString, sizeof(_portalIpString), "%d.%d.%d.%d", PORTAL_IP);
  
  IPAddress apIP(PORTAL_IP);
  const int maxConnections = _initialSetupPortal ? 1 : 4;
  const char* error = portal_wifi::start(_portalSsid, getPortalPassword(),
                                         _recoveryPortal, maxConnections, apIP);
  if (error) {
    const bool stopped = portal_wifi::stop();
    setLastError(stopped ? error : "WiFi shutdown required fallback");
    clearPortalSession();
    _state = OTA_STATE_ERROR;
    return false;
  }

  // M5.Log.printf("Portal: AP started, SSID: %s\n", _portalSsid);
  // M5.Log.printf("Portal: IP: %s\n", WiFi.softAPIP().toString().c_str());
  
  // DNSワイルドカードは常に起動する。
  // iOSはSoftAP接続時にcaptive portal検出用の名前解決を行うため、
  // app-driven OTAでもDNSを止めると接続完了判定が不安定になる。
  if (_pDnsServer == nullptr) {
    _pDnsServer = new DNSServer();
  }
  _pDnsServer->setTTL(0);
  _pDnsServer->setErrorReplyCode(DNSReplyCode::NoError);
  if (!_pDnsServer->start(DNS_PORT, "*", apIP)) {
    delete _pDnsServer;
    _pDnsServer = nullptr;
    const bool stopped = portal_wifi::stop();
    setLastError(stopped ? "Portal DNS failed" : "WiFi shutdown required fallback");
    clearPortalSession();
    _state = OTA_STATE_ERROR;
    return false;
  }
  
  // Webサーバー起動
  if (_pWebServer == nullptr) {
    _pWebServer = new WebServer(80);
  }
  const char* headerKeys[] = { "X-ULSA-STM32-Package-SHA256" };
  _pWebServer->collectHeaders(headerKeys, 1);
  setupPortalHandlers();
  _pWebServer->begin();
  
  _portalActive = true;
  _portalStartTime = millis();
  _state = OTA_STATE_PORTAL_ACTIVE;
  
  // M5.Log.printf("Portal: Ready (timeout: %ds)\n", PORTAL_TIMEOUT);
  // M5.Log.println("Portal: ========================================");
  // M5.Log.println("Portal: If captive portal doesn't open automatically,");
  // M5.Log.printf("Portal: Open browser and go to: http://%s/\n", WiFi.softAPIP().toString().c_str());
  // M5.Log.println("Portal: ========================================");
  return true;
}

void OtaManager::stopPortal() {
  if (!_portalActive) {
    _portalStopDeadline.clear();
    _stm32WriteStartDeadline.clear();
    return;
  }

  if (isUpdating()) {
    LOG_OTA("Portal: Stop ignored during update\n");
    return;
  }

  if (_portalPurpose == OtaPortalPurpose::Stm32Update) {
    const stm32_update::UpdatePhase phase = _stm32UpdateManager.getPhase();
    if (stm32_update::updatePhaseHasActiveWriter(phase)) {
      LOG_OTA("Portal: Stop ignored during STM32 write\n");
      return;
    }
    if (_stm32UpdateManager.shouldDiscardScratchOnPortalStop() &&
        !_stm32UpdateManager.discardScratchBeforeWrite()) {
      LOG_OTA("Portal: Stop blocked because stm32pkg erase failed\n");
      _portalStopDeadline.clear();
      _portalStartTime = millis();
      return;
    }
  }
  
  LOG_OTA("Portal: Stopping...\n");
  restoreWatchdogAfterWebOta();
  
  if (_pWebServer) {
    _pWebServer->stop();
    delete _pWebServer;
    _pWebServer = nullptr;
  }
  
  if (_pDnsServer) {
    _pDnsServer->stop();
    delete _pDnsServer;
    _pDnsServer = nullptr;
  }
  
  const bool stopped = portal_wifi::stop();
  if (!stopped) setLastError("WiFi shutdown required fallback");
  
  _portalActive = false;
  _portalStopDeadline.clear();
  _stm32WriteStartDeadline.clear();
  _state = stopped ? OTA_STATE_WIFI_DISCONNECTED : OTA_STATE_ERROR;
  resetWebOtaProgress();
  clearPortalSession();
  
  // M5.Log.println("Portal: Stopped");
}

bool OtaManager::isPortalActive() const {
  return _portalActive;
}

bool OtaManager::isPortalClientConnected() const {
  return _portalActive && WiFi.softAPgetStationNum() > 0;
}

bool OtaManager::isAppDrivenPortal() const {
  return _appDrivenPortal;
}
