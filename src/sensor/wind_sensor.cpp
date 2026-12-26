/**
 * @file wind_sensor.cpp
 * @brief 風速計データ処理モジュール実装
 * @date 2025-12-03
 */

#include "config/debug_config.h"
#include "wind_sensor.h"
#include "system/firmware_version.h"
#include <esp_system.h>
#include "uart_bridge.h"
#include "pin_config.h"
#include <M5Unified.h>
#include <math.h>

#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
#include <atomic>
namespace {
std::atomic<bool> usbBusReset{false};
}
#endif

WindSensor::WindSensor()
  : _debugOutput(false)
  , _lastStatsTime(0)
  , _source(WIND_SENSOR_SIMULATION_ENABLED ? WIND_SOURCE_SIMULATION : WIND_SOURCE_UART)
  , _simulationMode(WIND_SENSOR_SIMULATION_ENABLED)
  , _lastSimUpdateTime(0)
  , _simWindDirPhase(0.0f)
  , _simWindSpeedPhase(0.0f) {
}

void WindSensor::begin(HardwareSerial* serial) {
  _parser.begin(serial);
  _lastStatsTime = millis();
  
  if (_source == WIND_SOURCE_SIMULATION) {
    initializeSimulationData();
    LOG_WIND("========================================\n");
    LOG_WIND("[DEBUG] Wind sensor SIMULATION mode\n");
    LOG_WIND("[DEBUG] Generating mock data at 10Hz\n");
    LOG_WIND("========================================\n");
  } else {
    LOG_WIND("========================================\n");
    LOG_WIND("[INFO] Wind sensor initialized\n");
    LOG_WIND("[INFO] Reading REAL data from UART\n");
    LOG_WIND("========================================\n");
  }
}

void WindSensor::begin(UartBridge* bridge) {
  _parser.begin(bridge);
  _lastStatsTime = millis();
  
  if (_source == WIND_SOURCE_SIMULATION) {
    initializeSimulationData();
    LOG_WIND("========================================\n");
    LOG_WIND("[DEBUG] Wind sensor with UartBridge\n");
    LOG_WIND("[DEBUG] UART data monitoring enabled\n");
    LOG_WIND("========================================\n");
  } else {
    LOG_WIND("========================================\n");
    LOG_WIND("[INFO] Wind sensor initialized with UartBridge\n");
    LOG_WIND("[INFO] Reading REAL data from UART\n");
    LOG_WIND("========================================\n");
  }
}

void WindSensor::beginI2c(TwoWire* wire, uint8_t address) {
  _i2cClient.begin(wire, address);
#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
  // The event task only signals the boundary. The foreground owns the writer.
  Serial.onEvent(ARDUINO_HW_CDC_BUS_RESET_EVENT,
                 [](void*, esp_event_base_t, int32_t, void*) { usbBusReset.store(true); });
#endif
}

bool WindSensor::update() {
  bool hasNew = false;
  
  if (_source == WIND_SOURCE_SIMULATION) {
    // シミュレーションモード: 模擬データを生成
    hasNew = updateSimulation();
  } else if (_source == WIND_SOURCE_I2C) {
    // I2Cモード: ULSA EVOレジスタマップからsnapshotを取得
    hasNew = _i2cClient.update();
  } else {
    // 通常モード: UARTからデータを受信
    hasNew = _parser.update();
  }
  
  if (hasNew && _debugOutput) {
    printWindData(getData());
  }
  
  // 統計情報の定期表示（シミュレーションモードでは無効）
  if (_source == WIND_SOURCE_UART && _debugOutput && (millis() - _lastStatsTime > STATS_INTERVAL_MS)) {
    printStats();
    _lastStatsTime = millis();
  }
  
  return hasNew;
}

const WindData& WindSensor::getData() const {
  if (_source == WIND_SOURCE_SIMULATION) {
    return _simulatedData;
  }
  if (_source == WIND_SOURCE_I2C) {
    return _i2cClient.getData();
  }
  return _parser.getLatestData();
}

void WindSensor::sendUsbSample(const evo_usb::Sample& sample, int utcValidity, bool restart) {
  const auto identity = sample.source == 'U' ? evo_usb::Identity{} : _i2cClient.usbIdentity();
#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
  if (usbBusReset.exchange(false)) _usb.reset();
#endif
  _usb.send(Serial, sample, identity, ULSA_FIRMWARE_PROFILE_NAME,
            ULSA_EVO_ESP32_FIRMWARE_VERSION_NAME, ULSA_EVO_ESP32_FIRMWARE_REVISION,
            utcValidity, millis(), esp_random, restart);
}

void WindSensor::printDataOneLine(int utcValidity) {
  const WindData& data = getData();
  if (_source == WIND_SOURCE_UART) {
    const evo_usb::Sample uart = {
      data.nodeId, uint16_t(_parser.getStats().parseSuccess), data.timestamp, 0,
      data.isValid, data.activeCause, float(data.windDirection), data.windSpeed,
      data.headingSpeed, data.temperature, data.soundSpeed, data.status,
      data.serviceStatus, data.ntcReadingStatus, 'U', 255
    };
    sendUsbSample(uart, utcValidity, false);
    return;
  }
  if (_source != WIND_SOURCE_I2C || !data.sourceSequenceValid) return;
  const auto& stats = _i2cClient.getStats();
  const bool reconstructed = data.sourceTimestampValid && stats.i2cOutputIntervalMs != 0;
  const evo_usb::Sample sample = {
    data.nodeId, data.sourceSequence, reconstructed ? data.sourceTimestamp : data.timestamp,
    stats.i2cOutputRateHz, data.isValid, data.activeCause, float(data.windDirection),
    data.windSpeed, data.headingSpeed, data.temperature, data.soundSpeed,
    data.status, data.serviceStatus, data.ntcReadingStatus, reconstructed ? 'S' : 'I', 255
  };
  sendUsbSample(sample, utcValidity, _lastUsbReset != stats.sequenceResetCount);
  _lastUsbReset = stats.sequenceResetCount;
}

const ParseStats& WindSensor::getParseStats() const {
  return _parser.getStats();
}

const char* WindSensor::getLastParseError() const {
  return _parser.getLastError();
}

const WindParser& WindSensor::getParser() const {
  return _parser;
}

UlsaEvoI2cClient& WindSensor::getI2cClient() {
  return _i2cClient;
}

const UlsaEvoI2cClient& WindSensor::getI2cClient() const {
  return _i2cClient;
}

void WindSensor::setDebugOutput(bool enable) {
  _debugOutput = enable;
}

void WindSensor::setSource(WindSensorSource source) {
  if (_source != source) _usb.reset();
  // The STM32 may have been replaced or updated through the UART bridge.
  if (_source == WIND_SOURCE_UART && source == WIND_SOURCE_I2C) {
    _i2cClient.invalidateDeviceIdentity();
  }
  _source = source;
  _simulationMode = (source == WIND_SOURCE_SIMULATION);
  if (_source == WIND_SOURCE_SIMULATION) {
    initializeSimulationData();
  }
}

WindSensorSource WindSensor::getSource() const {
  return _source;
}

const char* WindSensor::getSourceName() const {
  switch (_source) {
    case WIND_SOURCE_UART:
      return "UART";
    case WIND_SOURCE_I2C:
      return "I2C";
    case WIND_SOURCE_SIMULATION:
      return "SIMULATION";
    default:
      return "UNKNOWN";
  }
}

void WindSensor::printWindData(const WindData& data) {
  M5.Log.printf("Node:%d Valid:%d Status:0x%02X Service:0x%02X Cause:%u NTC:%u Dir:%ddeg Speed:%.2fm/s Head:%.2fm/s Sound:%.2fm/s Temp:%.2fdegC\n",
                data.nodeId,
                data.isValid,
                data.status,
                data.serviceStatus,
                data.activeCause,
                data.ntcReadingStatus,
                data.windDirection,
                data.windSpeed,
                data.headingSpeed,
                data.soundSpeed,
                data.temperature);
}

void WindSensor::printStats() {
  // 統計情報表示を無効化
}

bool WindSensor::isSimulationMode() const {
  return _source == WIND_SOURCE_SIMULATION;
}

void WindSensor::initializeSimulationData() {
  _simulatedData.nodeId = WIND_SIM_NODE_ID;
  _simulatedData.isValid = true;
  _simulatedData.statusProtocolVersion = WIND_STATUS_PROTOCOL_VERSION;
  _simulatedData.status = WIND_STATUS_DATA_READY | WIND_STATUS_DATA_VALID;
  _simulatedData.serviceStatus = 0;
  _simulatedData.activeCause = WIND_CAUSE_NONE;
  _simulatedData.ntcReadingStatus = WIND_NTC_READING_NOT_SAMPLED;
  _simulatedData.windDirection = 0;
  _simulatedData.windSpeed = 0.0f;
  _simulatedData.headingSpeed = 0.0f;
  _simulatedData.soundSpeed = 340.0f;  // 標準音速 (15°C相当)
  _simulatedData.temperature = 20.0f;  // 標準温度
  _simulatedData.timestamp = millis();
  _lastSimUpdateTime = millis();
}

bool WindSensor::updateSimulation() {
  uint32_t now = millis();
  
  // 更新間隔チェック
  if (now - _lastSimUpdateTime < WIND_SIM_UPDATE_INTERVAL) {
    return false;
  }
  _lastSimUpdateTime = now;
  
  // 時間経過を計算 (秒単位)
  float elapsed = now / 1000.0f;
  
  // ============================================
  // 風向シミュレーション
  // 0°〜359°をゆっくり回転（約60秒で1周）
  // ============================================
  _simWindDirPhase = fmodf(elapsed * 6.0f, 360.0f);  // 6°/秒
  _simulatedData.windDirection = (uint16_t)_simWindDirPhase;
  
  // ============================================
  // 風速シミュレーション
  // 0〜15 m/s の範囲で正弦波状に変化（周期約20秒）
  // ============================================
  _simWindSpeedPhase = elapsed * 0.314f;  // 2π/20秒 ≈ 0.314
  _simulatedData.windSpeed = 7.5f + 7.5f * sinf(_simWindSpeedPhase);
  
  // ============================================
  // 機首風速シミュレーション
  // 風向と風速から計算（筐体0°方向成分）
  // ============================================
  float windDirRad = _simulatedData.windDirection * M_PI / 180.0f;
  _simulatedData.headingSpeed = _simulatedData.windSpeed * cosf(windDirRad);
  
  // ============================================
  // 温度シミュレーション
  // 15〜25°Cの範囲でゆっくり変化（周期約120秒）
  // ============================================
  float tempPhase = elapsed * 0.0524f;  // 2π/120秒 ≈ 0.0524
  _simulatedData.temperature = 20.0f + 5.0f * sinf(tempPhase);
  
  // ============================================
  // 音速シミュレーション
  // 温度から計算 c = 331.5 + 0.6 * T [m/s]
  // ============================================
  _simulatedData.soundSpeed = 331.5f + 0.6f * _simulatedData.temperature;
  
  // タイムスタンプ更新
  _simulatedData.timestamp = now;
  
  return true;
}
