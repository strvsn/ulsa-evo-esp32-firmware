#include "sensor/usb_measurement.h"
#include <cassert>
#include <string>
#include <limits>
using namespace evo_usb;
struct Port {
  int room = 1024;
  bool connected = true;
  bool shortWrite = false;
  std::string sent;
  explicit operator bool() const { return connected; }
  int availableForWrite() { return room; }
  size_t write(const uint8_t* data, size_t n) {
    assert(int(n) <= room);
    if (shortWrite) --n;
    sent.append(reinterpret_cast<const char*>(data), n);
    room -= n;
    return n;
  }
};

namespace {
struct Stream {
  Port port;
  Writer writer;
  Identity id;
  uint32_t now = UINT32_MAX - 160;
  uint32_t epoch = 0;
  Sample sample{123,65533,UINT32_MAX-150,10,true,0,100.f,1.f,0.01f,25.f,343.f,192,6,0,'S',255};
  std::string expected;
  void step(bool connected, int space = 1024, bool restart = false) {
    port.room = space;
    port.connected = connected;
    char buf[kCapacity];
    const auto n = measurement(buf, sample, 1, 0);
    assert(n);
    expected.append(buf, n);
    writer.send(port, sample, id, "demo", "test", 1, 0, now, [&](){return ++epoch;}, restart);
    ++sample.sequence;
    sample.speed += 0.01f;
    sample.ms += 100;
    now += 100;
  }
  std::string lines() const {
    std::string text;
    for (size_t pos = 0; pos < port.sent.size();) {
      const size_t end = port.sent.find('\n', pos);
      assert(end != std::string::npos);
      if (port.sent.compare(pos,5,"$EVO,")==0) text.append(port.sent,pos,end-pos+1);
      pos=end+1;
    }
    return text;
  }
};

void briefInterruptions() {
  // Start and finish online. Exercise every pattern for the eight middle calls.
  unsigned complete = 0;
  for (unsigned mask=0;mask<256;++mask) {
    Stream t;
    t.step(true);
    unsigned consecutive=0, worst=0;
    for (unsigned i=0;i<8;++i) {
      const bool up=(mask & (1u<<i))!=0;
      consecutive=up ? 0 : consecutive+1;
      if (consecutive>worst) worst=consecutive;
      const auto sent=t.port.sent.size();
      t.step(up);
      if (!up) assert(t.port.sent.size()==sent);
    }
    t.step(true);
    if (worst<=3) {
      assert(t.epoch==1 && t.lines()==t.expected);
      ++complete;
    } else {
      assert(t.epoch>1 && t.lines().size()<t.expected.size());
    }
  }
  assert(complete==208);
  Stream t;
  t.step(true);
  t.sample.valid=false;t.sample.status=128;t.sample.cause=5;
  t.step(false);
  t.sample.valid=true;t.sample.status=192;t.sample.cause=0;
  t.step(false);t.step(false);
  t.now+=50; // oldest retained reading is exactly 350 ms old
  t.step(true,4*kCapacity);
  assert(t.lines()==t.expected && t.epoch==1);
}

void discardBoundaries() {
  Stream cold;
  cold.step(false);cold.step(false);cold.step(true);
  assert(cold.epoch==1 && cold.lines().find("$EVO,1,123,65535,")==0);
  for (unsigned i=0;i<10;++i) {
    Stream t;
    t.step(true);
    t.step(false);t.step(false);
    t.port.sent.clear();
    switch(i) {
      case 0: ++t.sample.node; break;
      case 1: ++t.sample.sequence; break;
      case 2: t.sample.sequence-=1; break;
      case 3: ++t.sample.ms; break;
      case 4: t.now+=151; break;
      case 5: t.sample.source='I'; break;
      case 6: t.sample.hz=5; break;
      case 7: t.writer.reset(); break; // bus reset, mode change
      case 8: break; // explicit sequence restart
      case 9: t.step(false);t.step(false);break; // too many pending
    }
    char expected[kCapacity];
    const auto n=measurement(expected,t.sample,2,0);
    t.step(true,1024,i==8);
    assert(t.epoch==2 && t.lines()==std::string(expected,n));
    assert(t.port.sent.find("$EVOID,1,")!=std::string::npos);
  }
  Stream uart;
  uart.sample.source='U';uart.sample.hz=0;
  uart.step(true);uart.step(false);uart.step(true);
  assert(uart.epoch==2 && uart.lines().find(",65534,")==std::string::npos);
}

void pressureDuringRecovery() {
  for (int shortWrite=0;shortWrite<2;++shortWrite) {
    Stream t;
    t.step(true);t.step(false);t.step(false);
    t.port.sent.clear();
    t.port.shortWrite=shortWrite;
    t.step(true,shortWrite ? 1024 : 3*kCapacity-1);
    if (!shortWrite) assert(t.port.sent.empty());
    else assert(t.port.sent.find('\n')==std::string::npos);
    t.port.shortWrite=false;
    t.port.sent.clear();
    char expected[kCapacity];
    const auto n=measurement(expected,t.sample,1,3);
    t.step(true);
    // Never send any part of a previous write twice.
    assert(t.epoch==1 && t.lines()==std::string(expected,n));
  }
}
} // namespace

int main() {
  briefInterruptions();
  discardBoundaries();
  pressureDuringRecovery();
  assert(crc16("123456789", 9) == 0x29B1);
  Writer writer;
  Identity id;
  Port port;
  Sample s{123, 65535, 4294967250u, 10, true, 0, 190, 2.25f, -2.2f, -12.34f, 341.2f, 192, 6, 0, 'S',255};
  uint32_t rnd = 0xABCDE000;
  auto send = [&](bool reset = false) {
    writer.send(port, s, id, "demo", "1.2.0", 13, -1, s.ms, [&](){return ++rnd;}, reset);
  };
  send();
  assert(port.sent.find("$EVO,1,123,65535,4294967250,10,1,0,190.00,2.25,-2.20,-12.34,341.20,192,6,0,0,S,ABCDE001,255*")==0);
  assert(port.sent.find("$EVOID,1,ULSA-EVO,-,demo,1.2.0,13,00000000,0,123,0,-1,10,ABCDE001*")!=std::string::npos);
  printf("%s",port.sent.c_str());
  port.sent.clear();
  ++s.sequence; s.ms+=100;
  send();
  assert(port.sent.find("$EVO,1,123,0,54,")==0 && port.sent.find("$EVOID")==std::string::npos);
  printf("%s",port.sent.c_str());
  port.sent.clear();
  port.room=1; send();
  assert(port.sent.empty());
  port.room=1024; ++s.sequence; s.ms+=100; send();
  assert(port.sent.find(",1,S,ABCDE001,255*")!=std::string::npos);
  port.sent.clear();
  port.shortWrite=true; send();port.shortWrite=false;send();
  assert(port.sent.find(",2,S,ABCDE001,255*")!=std::string::npos);
  port.sent.clear();port.room=1024;port.connected=false;send();assert(port.sent.empty());
  port.connected=true; s.valid=false; s.status=128; s.cause=5; send();
  assert(port.sent.find(",10,0,5,")!=std::string::npos && rnd==0xABCDE002);
  send(true); assert(rnd==0xABCDE003);
  s.source='F';send();assert(rnd==0xABCDE004);
  s.hz=50; send();assert(rnd==0xABCDE005);
  char text[kCapacity];
  s={255,65535,UINT32_MAX,50,true,12,359.99f,100,-100,-100,450,255,255,255,'F',255};
  const auto n=measurement(text,s,UINT32_MAX,UINT32_MAX);
  assert(n>70 && n<=119 && text[n-1]=='\n');
  id.serial[0]=1; id.stmVersion=0x7e010000;id.stmRevision=37;id.average=64;
  assert(identity(text,id,s,UINT32_MAX,"initial","123.123.123",UINT32_MAX,1)>0);
  assert(strstr(text,"010000000000,initial")!=nullptr);
  assert(identity(text,id,s,0,std::string(256,'x').c_str(),"0",0,0)==0);
}
