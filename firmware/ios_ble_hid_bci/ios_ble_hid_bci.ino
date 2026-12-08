// Copyright (C) 2026 chenshaorong0118
// SPDX-License-Identifier: AGPL-3.0-or-later
// Part of the iHIDCore family — Open-source HID capabilities for Apple devices.
// Commercial licensing available separately — see README.md and LICENSE.
//
// Standalone ESP32-S3 BLE HID Brain-Computer Interface (BCI, Usage Page 0x60)
// Uses Apple's official 107-byte BCI HID Report Descriptor with full bidirectional
// Input (ID 1..4) and Output (ID 4: BCIOutputScanInfoReport) support.
//
// Real-device verified on unjailbroken iPhone 17 Pro (iOS 27), zero MFi required.
//
// BLE GATT Reports:
//   Input  ID 1 (2 B): Signal Quality [button_id, neural_strength 0..255]
//   Input  ID 2 (4 B): 32 BCI Buttons (bitmask; default 0=Select 1=Next 2=Prev 3=Menu)
//   Input  ID 3 (3 B): Pointer x, y, z (-127..127; -128 = axis absent for 1D/2D/3D)
//   Input  ID 4 (1 B): Item Selection (itemIndex 0..255)
//   Output ID 4 (6 B): Host -> Device Scan Info [selectedItem, numberOfItems, seed, itemControlType, latInt, latFrac]

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <NimBLEHIDDevice.h>
#include "nimble/nimble/host/include/host/ble_hs.h"
#include <esp_mac.h>
#include "USB.h"

// Official Apple BCI HID Report Descriptor (Usage Page 0x60, 107 bytes)
static uint8_t bciReportMap[] = {
  0x05, 0x60,       // Usage Page (Brain Control Interface)
  0x09, 0x01,       // Usage 1 (BCI Application)
  0xA1, 0x01,       // Collection (Application)

  // Report ID 1: Signal Quality (Input, 2 bytes)
  0x05, 0x60,       //   Usage Page (Brain Control Interface)
  0x09, 0x02,       //   Usage 2 (Signal Quality)
  0x85, 0x01,       //   Report ID (1)
  0xA1, 0x02,       //   Collection (Logical)
  0x09, 0x02,       //     Usage 2 (0x2)
  0x15, 0x00,       //     Logical Minimum (0)
  0x26, 0xFF, 0x00, //     Logical Maximum (255)
  0x75, 0x08,       //     Report Size (8)
  0x95, 0x02,       //     Report Count (2)
  0x81, 0x06,       //     Input (Data, Variable, Relative)
  0xC0,             //   End Collection

  // Report ID 2: 32 BCI Buttons (Input, 4 bytes)
  0x05, 0x09,       //   Usage Page (Button)
  0x09, 0x01,       //   Usage 1 (0x1)
  0x85, 0x02,       //   Report ID (2)
  0xA1, 0x00,       //   Collection (Physical)
  0x19, 0x01,       //     Usage Minimum (1)
  0x29, 0x20,       //     Usage Maximum (32)
  0x15, 0x00,       //     Logical Minimum (0)
  0x25, 0x01,       //     Logical Maximum (1)
  0x75, 0x01,       //     Report Size (1)
  0x95, 0x20,       //     Report Count (32)
  0x81, 0x02,       //     Input (Data, Variable, Absolute)
  0xC0,             //   End Collection

  // Report ID 3: Pointer x/y/z (Input, 3 bytes; -128 = axis absent)
  0x05, 0x01,       //   Usage Page (Generic Desktop)
  0x09, 0x01,       //   Usage (Pointer)
  0x85, 0x03,       //   Report ID (3)
  0xA1, 0x00,       //   Collection (Physical)
  0x09, 0x30,       //     Usage (X)
  0x09, 0x31,       //     Usage (Y)
  0x09, 0x32,       //     Usage (Z)
  0x15, 0x81,       //     Logical Minimum (-127)
  0x25, 0x7F,       //     Logical Maximum (127)
  0x75, 0x08,       //     Report Size (8)
  0x95, 0x03,       //     Report Count (3)
  0x81, 0x06,       //     Input (Data, Variable, Relative; change to 0x02 for Absolute)
  0xC0,             //   End Collection

  // Report ID 4: Item Selection (Input, 1 byte)
  0x05, 0x60,       //   Usage Page (Brain Control Interface)
  0x09, 0x04,       //   Usage 4 (BCI - Item Selection)
  0x85, 0x04,       //   Report ID (4)
  0xA1, 0x02,       //   Collection (Logical)
  0x09, 0x04,       //     Usage 4 (0x4)
  0x15, 0x00,       //     Logical Minimum (0)
  0x26, 0xFF, 0x00, //     Logical Maximum (255)
  0x75, 0x08,       //     Report Size (8)
  0x95, 0x01,       //     Report Count (1)
  0x81, 0x06,       //     Input (Data, Variable, Relative)
  0xC0,             //   End Collection

  // Report ID 4: Scan Info (Output, 6 bytes: Host -> Device)
  0x05, 0x60,       //   Usage Page (Brain Control Interface)
  0xA1, 0x02,       //   Collection (Logical)
  0x85, 0x04,       //     Report ID (4)
  0x09, 0x03,       //     Usage 3 (BCI - Number of item)
  0x15, 0x00,       //     Logical Minimum (0)
  0x26, 0xFF, 0x00, //     Logical Maximum (255)
  0x75, 0x08,       //     Report Size (8)
  0x95, 0x06,       //     Report Count (6)
  0x91, 0x03,       //     Output (Constant) — exact Apple reference bytes
  0xC0,             //   End Collection

  0xC0              // End Collection
};

static NimBLEServer *bleServer = nullptr;
static NimBLEHIDDevice *bleHid = nullptr;
static NimBLECharacteristic *bleIn[4] = {};   // 0:ID1(Signal), 1:ID2(Buttons), 2:ID3(Ptr), 3:ID4(ItemSel)
static NimBLECharacteristic *bleOut4 = nullptr;
static volatile int bleConnHandle = -1;
static volatile bool bleEncrypted = false;
static volatile uint16_t subMask[4] = {};
static volatile uint32_t outCount = 0;

struct OutEvent {
  uint32_t ms;
  uint8_t len;
  uint8_t data[16];
};
static OutEvent outRing[16];
static volatile uint8_t outHead = 0, outTail = 0;

class InSubCb : public NimBLECharacteristicCallbacks {
  int idx_;
public:
  explicit InSubCb(int idx) : idx_(idx) {}
  void onSubscribe(NimBLECharacteristic *, NimBLEConnInfo &info, uint16_t subVal) override {
    subMask[idx_] = subVal;
    Serial.printf("[BLE] Input ID %d subscribe=%u (handle=%d)\n", idx_ + 1, subVal, info.getConnHandle());
  }
};

static InSubCb inSubCbs[4] = {InSubCb(0), InSubCb(1), InSubCb(2), InSubCb(3)};

class OutReportCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *chr, NimBLEConnInfo &) override {
    NimBLEAttValue v = chr->getValue();
    uint8_t next = (outHead + 1) & 15;
    if (next != outTail) {
      OutEvent &ev = outRing[outHead];
      ev.ms = millis();
      ev.len = v.size() < sizeof(ev.data) ? v.size() : sizeof(ev.data);
      memcpy(ev.data, v.data(), ev.len);
      outHead = next;
    }
    outCount++;
  }
};

static OutReportCb outReportCb;

class ServerCb : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *, NimBLEConnInfo &info) override {
    bleConnHandle = info.getConnHandle();
    bleEncrypted = info.isEncrypted();
    Serial.printf("[BLE] connected handle=%d enc=%d\n", bleConnHandle, bleEncrypted);
  }
  void onAuthenticationComplete(NimBLEConnInfo &info) override {
    bleConnHandle = info.getConnHandle();
    bleEncrypted = info.isEncrypted();
    Serial.printf("[BLE] auth complete handle=%d enc=%d bonded=%d\n",
                  bleConnHandle, bleEncrypted, info.isBonded());
  }
  void onDisconnect(NimBLEServer *, NimBLEConnInfo &, int reason) override {
    Serial.printf("[BLE] disconnected reason=%d\n", reason);
    bleConnHandle = -1;
    bleEncrypted = false;
    for (int i = 0; i < 4; i++) subMask[i] = 0;
    NimBLEDevice::startAdvertising();
  }
};

static ServerCb serverCb;

static bool bleNotify(int idx, const void *data, size_t len) {
  if (bleConnHandle < 0 || !bleIn[idx]) {
    Serial.println("[BLE] Not connected");
    return false;
  }
  os_mbuf *mb = ble_hs_mbuf_from_flat(data, len);
  if (!mb) return false;
  int rc = ble_gatts_notify_custom(bleConnHandle, bleIn[idx]->getHandle(), mb);
  Serial.printf("[BLE] notify ID %d (%u B) rc=%d\n", idx + 1, (unsigned)len, rc);
  return rc == 0;
}

static void sendSignal(uint8_t btnId, uint8_t pct) {
  uint8_t r[2] = {btnId, (uint8_t)((pct > 100 ? 100 : pct) * 255 / 100)};
  Serial.printf("[BCI->iOS] Signal btn=%u strength=%u%% (raw=%u)\n", btnId, pct, r[1]);
  bleNotify(0, r, 2);
}

static void clickButton(uint8_t idx) {
  if (idx >= 32) return;
  uint8_t down[4] = {}, up[4] = {};
  down[idx / 8] = (uint8_t)(1u << (idx % 8));
  Serial.printf("[BCI->iOS] Button click idx=%u\n", idx);
  bleNotify(1, down, 4);
  delay(60);
  bleNotify(1, up, 4);
}

static void sendPointer(int8_t dx, int8_t dy, int8_t dz) {
  int8_t r[3] = {dx, dy, dz};
  Serial.printf("[BCI->iOS] Pointer dx=%d dy=%d dz=%d\n", dx, dy, dz);
  bleNotify(2, r, 3);
}

static void sendItemSelect(uint8_t itemIndex) {
  Serial.printf("[BCI->iOS] ItemSelection index=%u\n", itemIndex);
  bleNotify(3, &itemIndex, 1);
}

static void setupBle() {
  NimBLEDevice::init("iHIDCore-BCI");
  NimBLEDevice::setMTU(517);
  NimBLEDevice::setPower(9);
  NimBLEDevice::setSecurityAuth(true, false, true);  // bonding, Just Works, LE Secure Connections
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
  NimBLEDevice::setSecurityInitKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);
  NimBLEDevice::setSecurityRespKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);

  uint8_t mac[6], addr[6];
  esp_read_mac(mac, ESP_MAC_BT);
  for (int i = 0; i < 6; i++) addr[i] = mac[5 - i] ^ 0x60;
  addr[5] |= 0xC0;
  NimBLEDevice::setOwnAddr(addr);
  NimBLEDevice::setOwnAddrType(BLE_OWN_ADDR_RANDOM);

  bleServer = NimBLEDevice::createServer();
  bleServer->setCallbacks(&serverCb);

  bleHid = new NimBLEHIDDevice(bleServer);
  bleHid->setReportMap(bciReportMap, sizeof(bciReportMap));
  bleHid->setManufacturer("iHIDCore");
  // Test-only PnP ID (pid.codes 0x1209:0x0001, reserved for private/in-house testing).
  // Commercial hardware must obtain its own VID/PID and complete Bluetooth SIG Qualification.
  bleHid->setPnp(0x02, 0x1209, 0x0001, 0x0100);
  bleHid->setHidInfo(0, 3);

  for (int i = 0; i < 4; i++) {
    bleIn[i] = bleHid->getInputReport(i + 1);
    bleIn[i]->setCallbacks(&inSubCbs[i]);
  }
  uint8_t z[6] = {};
  bleIn[0]->setValue(z, 2);
  bleIn[1]->setValue(z, 4);
  bleIn[2]->setValue(z, 3);
  bleIn[3]->setValue(z, 1);

  bleOut4 = bleHid->getOutputReport(4);
  bleOut4->setValue(z, 6);
  bleOut4->setCallbacks(&outReportCb);

  bleHid->setBatteryLevel(100);
  bleHid->startServices();

  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  NimBLEAdvertisementData advData, scanData;
  advData.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  advData.setAppearance(0x03C0);  // Generic HID
  advData.addServiceUUID(NimBLEUUID(uint16_t(0x1812)));
  advData.addServiceUUID(NimBLEUUID(uint16_t(0x180F)));
  scanData.setName("iHIDCore-BCI");
  adv->setAdvertisementData(advData);
  adv->setScanResponseData(scanData);
  adv->start();
  Serial.printf("[BLE] Advertising as iHIDCore-BCI (map=%u bytes)\n", (unsigned)sizeof(bciReportMap));
}

static void printHelp() {
  Serial.println("=== iHIDCore: BLE HID Brain-Computer Interface (Usage Page 0x60) ===");
  Serial.println("  s           : status (conn, enc, input subscriptions, outRx count)");
  Serial.println("  q [id] [%]  : Report ID 1 Signal Quality (default id=0, 85%)");
  Serial.println("  b <0..31>   : Report ID 2 Button click (default bound: 0=Select 1=Next 2=Prev 3=Menu)");
  Serial.println("  i <0..255>  : Report ID 4 Input Item Selection (direct selection by index)");
  Serial.println("  p <dx> <dy> : Report ID 3 2D Pointer (z=-128)");
  Serial.println("  p1 <dx>     : Report ID 3 1D Gliding Cursor (y=z=-128)");
}

void setup() {
  Serial.begin(115200);
  USB.begin();
  delay(800);
  printHelp();
  setupBle();
}

static String lineBuf;

static void handleLine(String cmd) {
  cmd.trim();
  if (!cmd.length()) return;
  if (cmd == "s") {
    Serial.printf("[STATUS] conn=%d enc=%d subs=[%u,%u,%u,%u] outRx=%lu\n",
                  bleConnHandle, bleEncrypted, subMask[0], subMask[1], subMask[2], subMask[3],
                  (unsigned long)outCount);
  } else if (cmd == "h" || cmd == "?") {
    printHelp();
  } else if (cmd == "q" || cmd.startsWith("q ")) {
    int id = 0, pct = 85;
    sscanf(cmd.c_str(), "q %d %d", &id, &pct);
    sendSignal((uint8_t)id, (uint8_t)pct);
  } else if (cmd.startsWith("b ")) {
    int idx = -1;
    if (sscanf(cmd.c_str(), "b %d", &idx) == 1 && idx >= 0 && idx < 32) clickButton((uint8_t)idx);
  } else if (cmd.startsWith("i ")) {
    int idx = -1;
    if (sscanf(cmd.c_str(), "i %d", &idx) == 1 && idx >= 0 && idx <= 255) sendItemSelect((uint8_t)idx);
  } else if (cmd.startsWith("p1 ")) {
    int dx = 0;
    if (sscanf(cmd.c_str(), "p1 %d", &dx) == 1) sendPointer((int8_t)constrain(dx, -127, 127), -128, -128);
  } else if (cmd.startsWith("p ")) {
    int dx = 0, dy = 0;
    if (sscanf(cmd.c_str(), "p %d %d", &dx, &dy) == 2)
      sendPointer((int8_t)constrain(dx, -127, 127), (int8_t)constrain(dy, -127, 127), -128);
  } else {
    Serial.printf("Unknown: %s\n", cmd.c_str());
  }
}

void loop() {
  while (outTail != outHead) {
    OutEvent ev = outRing[outTail];
    outTail = (outTail + 1) & 15;
    Serial.printf("[BCI<-iOS @%lums] OUT ID4 len=%u hex=", (unsigned long)ev.ms, ev.len);
    for (uint8_t i = 0; i < ev.len; i++) Serial.printf("%02X ", ev.data[i]);
    if (ev.len >= 6) {
      int off = (ev.len == 7 && ev.data[0] == 4) ? 1 : 0;
      uint8_t sel = ev.data[off + 0];
      uint8_t num = ev.data[off + 1];
      uint8_t seed = ev.data[off + 2];
      uint8_t ctype = ev.data[off + 3];
      float lat = (float)ev.data[off + 4] + (float)ev.data[off + 5] / 255.0f;
      Serial.printf("| sel=%u num=%u seed=%u ctrlType=%u lat=%.3fs", sel, num, seed, ctype, lat);
    }
    Serial.println();
  }

  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      if (lineBuf.length()) {
        handleLine(lineBuf);
        lineBuf = "";
      }
    } else if (lineBuf.length() < 128) {
      lineBuf += c;
    }
  }
  delay(5);
}
