import os
import pathlib
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


class SensorStatusChangeOnlyContractTest(unittest.TestCase):
    def test_sample_metadata_preserves_source_zero_and_local_fallback(self):
        source = (ROOT / "src/ble/ble_advertising.cpp").read_text()
        fixture = r"""
#include <cassert>
#include <cstdint>
#include <cstring>
#include "ble/ble_config.h"
static uint32_t millis() { return 1234; }
constexpr int ULSA_I2C_ERR_NONE=0, SAMPLE_METADATA_STALE_MS=3000;
struct WindData {
  bool isValid=true, sourceSequenceValid=true;
  uint16_t sourceSequence=65535;
  uint32_t timestamp=1234;
};
struct UlsaEvoI2cStats {
  uint16_t lastSeq=65535;
  uint8_t lastStatus=192, lastRemoteError=0, lastError=0;
  const UlsaEvoI2cStats& getStats() const { return *this; }
};
struct Characteristic {
  uint8_t bytes[12]={};
  int count=0;
  void setValue(const uint8_t* data,size_t len) {
    assert(len==sizeof(bytes)); memcpy(bytes,data,len);
  }
  void notify() { ++count; }
};
struct BleManager {
  uint16_t _localSampleSeq=100;
  uint8_t _connectionCount=1, _sampleMetadataLastStatus[12]={};
  uint8_t _deviceModeLastStatus[4]={1,BLE_DEVICE_MODE_I2C_MEASURE,0,0};
  UlsaEvoI2cStats stats, *_pI2cConfigClient=&stats;
  Characteristic metadata, *_pSampleMetadataChar=&metadata;
  void updateDeviceHealthStatus(bool){}
  void updateSampleMetadata(const WindData& data,bool notify);
};
"""
        for signature in ("static void putU16LE(", "static void putU32LE(",
                          "void BleManager::updateSampleMetadata("):
            start = source.index(signature)
            fixture += source[start:source.index("\n}", start) + 2] + "\n"
        fixture += r"""
int main() {
  BleManager b;
  WindData d;
  auto sequence=[&](){ return b.metadata.bytes[2]+256*b.metadata.bytes[3]; };
  for (unsigned i=0;i<3;++i) {
    b.stats.lastSeq=d.sourceSequence=uint16_t(65535+i);
    b.updateSampleMetadata(d,true);
    assert(sequence()==d.sourceSequence);
    assert(b.metadata.bytes[0]==1 && b.metadata.bytes[1]==3);
    assert(b.metadata.bytes[8]==1 && b.metadata.bytes[9]==192);
  }
  b.updateSampleMetadata(d,true);
  assert(b.metadata.count==3);  // unchanged payload
  d.sourceSequenceValid=false;
  b.updateSampleMetadata(d,true);
  assert(sequence()==105 && b.metadata.count==4);  // ignore stale stats
  b._deviceModeLastStatus[1]=BLE_DEVICE_MODE_UART_MEASURE;
  d.sourceSequenceValid=true;
  b.updateSampleMetadata(d,false);
  assert(sequence()==106 && b.metadata.bytes[8]==2 && b.metadata.count==4);
}
"""
        with tempfile.TemporaryDirectory() as folder:
            binary = pathlib.Path(folder) / "metadata"
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Iinclude",
                            "-x", "c++", "-", "-o", str(binary)], input=fixture,
                           text=True, cwd=ROOT, check=True)
            subprocess.run([str(binary)], cwd=folder, check=True)

    def test_one_speed_sample_sees_current_measurements(self):
        # Execute the production sender with a synchronous mock subscriber.
        # This checks enqueue order, not radio delivery or phone scheduling.
        advertising = (ROOT / "src/ble/ble_advertising.cpp").read_text()
        manager = (ROOT / "src/ble/ble_manager.cpp").read_text()

        def body(source, signature):
            start = source.index(signature)
            return source[start:source.index("\n}", start) + 2]

        fixture = r"""
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include "ble/ble_config.h"
struct WindData {
  float windDirection, windSpeed, temperature;
  float soundSpeed=340, headingSpeed=0;
  bool isValid=true;
  uint8_t statusProtocolVersion=3, status=0xc0, serviceStatus=0, activeCause=0, ntcReadingStatus=0;
};
std::string attempts, delivered;
int direction=-1, temperature=-1, sound=-1, heading=-1;
int savedDirection=-1, savedTemperature=-1, savedSound=-1, savedHeading=-1, savedSpeed=-1;
struct Characteristic {
  char tag;
  int value=0;
  bool subscribed=true;
  void setValue(int v) { value=v; }
  void setValue(uint8_t*, size_t) {}
  void notify() {
    attempts+=tag;
    if (!subscribed) return;
    delivered+=tag;
    if (tag=='D') direction=value;
    if (tag=='T') temperature=value;
    if (tag=='A') sound=value;
    if (tag=='H') heading=value;
    if (tag=='S') {
      savedDirection=direction; savedTemperature=temperature; savedSpeed=value;
      savedSound=sound; savedHeading=heading;
    }
  }
};
struct BleManager {
  bool _running=true, _sensorStatusNotifyPending=true;
  uint8_t _nodeId=1, _connectionCount=1, _sensorStatusLastNotified[BLE_SENSOR_STATUS_SIZE]={};
  Characteristic status{'V'}, dir{'D'}, temp{'T'}, speed{'S'}, sound{'A'}, heading{'H'};
  Characteristic *_pStatusChar=&status, *_pWindDirChar=&dir, *_pTempChar=&temp, *_pWindSpeedChar=&speed;
  Characteristic *_pSoundSpeedChar=&sound, *_pHeadingSpeedChar=&heading;
  void updateAdvertisingData(const WindData&) {}
  void updateSampleMetadata(const WindData&, bool notify) { if (notify) attempts+='M'; }
  void updateCharacteristics(const WindData&);
  void updateWindData(const WindData&);
};
"""
        fixture += "\n".join((
            body(advertising, "static void putU16LE("),
            body(advertising, "static void putI16LE("),
            body(advertising, "void BleManager::updateCharacteristics("),
            body(manager, "void BleManager::updateWindData("),
        ))
        fixture += r"""
int main() {
  BleManager b;
  for (int i=0;i<100;++i) {
    attempts.clear();
    WindData current{float(i),float(i%10),float(i-20)};
    current.soundSpeed=330+i%20;
    current.headingSpeed=i%21-10;
    b.updateWindData(current);
    if (savedDirection!=i*100 || savedTemperature!=(i-20)*100 || savedSpeed!=i%10*100 ||
        savedSound!=(330+i%20)*100 || savedHeading!=(i%21-10)*100) {
      std::fprintf(stderr,"sample %d, order %s, sound %d, heading %d at speed\\n",
                   i,attempts.c_str(),savedSound,savedHeading);
      return 1;
    }
    assert(attempts==(i==0 ? "MVDTAHS" : "MDTAHS"));
  }
  WindData sample{125,3,-5};
  sample.isValid=false;
  Characteristic *channels[]={&b.dir,&b.temp,&b.sound,&b.heading,&b.speed};
  for (unsigned mask=0; mask<32; ++mask) {
    attempts.clear(); delivered.clear();
    std::string expected=mask==0 ? "V" : "";
    for (unsigned bit=0; bit<5; ++bit) {
      channels[bit]->subscribed=(mask & (1U<<bit))!=0;
      if (channels[bit]->subscribed) expected+=channels[bit]->tag;
    }
    b.updateWindData(sample);
    assert(attempts==(mask==0 ? "MVDTAHS" : "MDTAHS"));
    assert(delivered==expected);
  }
  attempts.clear();
  b._connectionCount=0;
  b.updateWindData(sample);
  b._connectionCount=1; b._running=false;
  b.updateWindData(sample);
  assert(attempts.empty());
  std::puts("PASS: 100 ordered snapshots, 32 subscription combinations, status changes and inactive paths");
}
"""
        with tempfile.TemporaryDirectory() as folder:
            binary = pathlib.Path(folder) / "sender"
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Iinclude",
                            "-x", "c++", "-", "-o", str(binary)], input=fixture,
                           text=True, cwd=ROOT, check=True)
            subprocess.run([str(binary)], cwd=folder, check=True)

    def test_measurement_outputs_omit_unqualified_axes(self):
        for folder in ('src', 'include'):
            for file in (ROOT / folder).rglob('*'):
                if file.suffix in ('.cpp', '.h', '.inc'):
                    self.assertNotRegex(file.read_text(), r"(?i)372ba015|windSpeed[AB]\b|WindAxisSpeeds|WIND_AXIS_SPEEDS| A:%| B:%|Wind Speed [AB]:", str(file))
        self.assertIn('data.windSpeed, data.headingSpeed, data.temperature, data.soundSpeed', (ROOT / 'src/sensor/wind_sensor.cpp').read_text())

    def test_status_notify_is_initial_and_change_only(self):
        advertising = (ROOT / "src/ble/ble_advertising.cpp").read_text()
        callbacks = (ROOT / "src/ble/ble_callbacks.cpp").read_text()

        self.assertIn("_sensorStatusNotifyPending ||", advertising)
        self.assertIn(
            "memcmp(_sensorStatusLastNotified, status, BLE_SENSOR_STATUS_SIZE) != 0",
            advertising,
        )
        self.assertIn("_pStatusChar->notify();", advertising)
        self.assertIn("_sensorStatusNotifyPending = false;", advertising)
        self.assertIn("_sensorStatusNotifyPending = true;", callbacks)


if __name__ == "__main__":
    unittest.main()
