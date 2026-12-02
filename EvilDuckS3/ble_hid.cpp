#include "ble_hid.h"
#include "debug.h"
#include "settings.h"

#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLEHIDDevice.h>
#include <BLESecurity.h>
#include "class/hid/hid_device.h"

#if defined(CONFIG_NIMBLE_ENABLED)
#include <host/ble_gap.h>
#include <host/ble_store.h>
#include <services/gap/ble_svc_gap.h>
#endif

namespace {

constexpr uint8_t BLE_RPT_ID_KEYBOARD = 1;
constexpr uint8_t BLE_RPT_ID_REL_MOUSE = 2;
constexpr uint8_t BLE_RPT_ID_ABS_MOUSE = 3;

static const uint8_t ble_hid_report_desc[] = {
  TUD_HID_REPORT_DESC_KEYBOARD(HID_REPORT_ID(BLE_RPT_ID_KEYBOARD)),
  TUD_HID_REPORT_DESC_MOUSE(HID_REPORT_ID(BLE_RPT_ID_REL_MOUSE)),
  TUD_HID_REPORT_DESC_ABSMOUSE(HID_REPORT_ID(BLE_RPT_ID_ABS_MOUSE))
};

static BLEServer *bleServer = nullptr;
static BLEHIDDevice *bleHid = nullptr;
static BLECharacteristic *inputKb = nullptr;
static BLECharacteristic *outputKb = nullptr;
static BLECharacteristic *inputRelMouse = nullptr;
static BLECharacteristic *inputAbsMouse = nullptr;

static bool bleInitialized = false;
static bool bleActive = false;
static hid_keyboard_report_t kbReport = {};

uint16_t currentAppearance() {
  String app = settings::getBleAppearance();
  if (app == "mouse") return HID_MOUSE;
  if (app == "combo") return GENERIC_HID;
  return HID_KEYBOARD;
}

esp_power_level_t currentTxPower() {
  String p = settings::getBlePower();
  if (p == "low") return ESP_PWR_LVL_N3;
  if (p == "med") return ESP_PWR_LVL_P3;
  return ESP_PWR_LVL_P9;
}

#if defined(CONFIG_NIMBLE_ENABLED)
String formatBleAddr(const ble_addr_t &addr) {
  char buf[20];
  snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
           addr.val[5], addr.val[4], addr.val[3], addr.val[2], addr.val[1], addr.val[0]);
  return String(buf);
}

bool parseBleAddr(const String &s, ble_addr_t &out) {
  int v[6] = {};
  if (sscanf(s.c_str(), "%x:%x:%x:%x:%x:%x", &v[5], &v[4], &v[3], &v[2], &v[1], &v[0]) != 6) {
    return false;
  }
  for (int i = 0; i < 6; ++i) out.val[i] = static_cast<uint8_t>(v[i] & 0xFF);
  out.type = BLE_ADDR_PUBLIC;
  return true;
}
#endif

void applyAdvertisingConfig() {
  if (!bleInitialized) return;
  String devName = settings::getBleName();
  if (!devName.length()) devName = "EvilDuck BLE";

  BLEDevice::setPower(currentTxPower(), ESP_BLE_PWR_TYPE_DEFAULT);
  BLEDevice::setPower(currentTxPower(), ESP_BLE_PWR_TYPE_ADV);

#if defined(CONFIG_NIMBLE_ENABLED)
  ble_svc_gap_device_name_set(devName.c_str());
#endif

  BLEAdvertising *adv = BLEDevice::getAdvertising();
  if (adv->isAdvertising()) adv->stop();
  adv->setScanResponse(true);
  adv->setMinPreferred(0x06);
  adv->setMaxPreferred(0x12);

  BLEAdvertisementData advData;
  advData.setFlags(ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT);
  advData.setAppearance(currentAppearance());
  advData.setCompleteServices(BLEUUID((uint16_t)0x1812));

  if (settings::getBleSwiftPair()) {
    // Microsoft Swift Pair beacon: Company ID 0x0006, Beacon ID 0x03, Sub-scenario 0x00, RSSI 0x80
    const char swiftPair[5] = { 0x06, 0x00, 0x03, 0x00, static_cast<char>(0x80) };
    advData.setManufacturerData(String(swiftPair, 5));
  }

  size_t used = advData.getPayload().length();
  if (used + 2 + devName.length() <= 31) {
    advData.setName(devName);
  } else if (used + 6 <= 31) {
    size_t maxShort = 31 - used - 2;
    advData.setShortName(devName.substring(0, maxShort));
  }

  BLEAdvertisementData scanData;
  scanData.setName(devName);

  adv->setAdvertisementData(advData);
  adv->setScanResponseData(scanData);
}

class BleServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *pServer) override {
    (void)pServer;
    debug::info("BLE HID: host connected");
  }

  void onDisconnect(BLEServer *pServer) override {
    (void)pServer;
    debug::info("BLE HID: host disconnected");
    if (bleActive) {
      BLEDevice::startAdvertising();
    }
  }
};

class BleSecCallbacks : public BLESecurityCallbacks {
  bool onSecurityRequest() override {
    return true;
  }

#if defined(CONFIG_BLUEDROID_ENABLED)
  void onAuthenticationComplete(esp_ble_auth_cmpl_t auth_cmpl) override {
    if (auth_cmpl.success) debug::info("BLE HID: pairing successful");
    else debug::error("BLE HID: pairing failed");
  }
#elif defined(CONFIG_NIMBLE_ENABLED)
  void onAuthenticationComplete(ble_gap_conn_desc *desc) override {
    if (desc && desc->sec_state.encrypted) debug::info("BLE HID: pairing/encryption established");
    else debug::error("BLE HID: pairing failed");
  }
#endif

  uint32_t onPassKeyRequest() override { return 0; }
  void onPassKeyNotify(uint32_t pass_key) override { (void)pass_key; }
  bool onConfirmPIN(uint32_t pass_key) override { (void)pass_key; return true; }
};

void initStackIfNeeded() {
  if (bleInitialized) return;

  String devName = settings::getBleName();
  if (!devName.length()) devName = "EvilDuck BLE";

  BLEDevice::init(devName);

  BLESecurity *pSecurity = new BLESecurity();
  pSecurity->setCapability(ESP_IO_CAP_NONE);
  pSecurity->setAuthenticationMode(true, false, true);
  BLEDevice::setSecurityCallbacks(new BleSecCallbacks());

  bleServer = BLEDevice::createServer();
  bleServer->setCallbacks(new BleServerCallbacks());

  bleHid = new BLEHIDDevice(bleServer);
  bleHid->manufacturer()->setValue("EvilDuck");
  bleHid->pnp(0x02, 0xe502, 0xa111, 0x0210);
  bleHid->hidInfo(0x00, 0x01);

  bleHid->reportMap(const_cast<uint8_t *>(ble_hid_report_desc), sizeof(ble_hid_report_desc));

  inputKb = bleHid->inputReport(BLE_RPT_ID_KEYBOARD);
  outputKb = bleHid->outputReport(BLE_RPT_ID_KEYBOARD);
  inputRelMouse = bleHid->inputReport(BLE_RPT_ID_REL_MOUSE);
  inputAbsMouse = bleHid->inputReport(BLE_RPT_ID_ABS_MOUSE);
  (void)outputKb;

  bleHid->setBatteryLevel(100);
  bleHid->startServices();

  bleInitialized = true;
  applyAdvertisingConfig();
  debug::info("BLE HID initialized as \"" + devName + "\"");
}

} // namespace

namespace ble_hid {

void begin() {
  if (!settings::getBleEnabled()) {
    bleActive = false;
    debug::info("BLE HID off by default (enable from Web UI / settings)");
    return;
  }
  initStackIfNeeded();
  bleActive = true;
  BLEDevice::startAdvertising();
  debug::info("BLE HID advertising started");
}

void setEnabled(bool on) {
  settings::setBleEnabled(on);
  settings::save();
  if (on) {
    initStackIfNeeded();
    applyAdvertisingConfig();
    bleActive = true;
    BLEDevice::startAdvertising();
    debug::info("BLE HID enabled & advertising");
  } else {
    bleActive = false;
    if (bleInitialized) {
      BLEDevice::stopAdvertising();
      if (bleServer) {
        auto peers = bleServer->getPeerDevices(false);
        for (auto &kv : peers) {
          bleServer->disconnect(kv.first);
        }
      }
    }
    debug::info("BLE HID disabled");
  }
}

void reconfigure() {
  if (!bleInitialized) return;
  applyAdvertisingConfig();
  if (bleActive) {
    BLEDevice::startAdvertising();
  }
}

bool clearBonds() {
  if (!bleInitialized) initStackIfNeeded();
#if defined(CONFIG_NIMBLE_ENABLED)
  if (bleServer) {
    auto peers = bleServer->getPeerDevices(false);
    for (auto &kv : peers) {
      bleServer->disconnect(kv.first);
    }
  }
  int rc = ble_store_clear();
  if (bleActive) BLEDevice::startAdvertising();
  debug::info("BLE HID cleared stored pairings (rc=" + String(rc) + ")");
  return rc == 0;
#else
  return false;
#endif
}

bool disconnectPeer(uint16_t connHandle) {
  if (!bleInitialized || !bleServer) return false;
#if defined(CONFIG_NIMBLE_ENABLED)
  return bleServer->disconnect(connHandle) == 0;
#else
  bleServer->disconnect(connHandle);
  return true;
#endif
}

bool unpairAddress(const String &addrStr) {
  if (!bleInitialized) initStackIfNeeded();
#if defined(CONFIG_NIMBLE_ENABLED)
  ble_addr_t addr;
  if (!parseBleAddr(addrStr, addr)) return false;
  if (ble_gap_unpair(&addr) == 0) return true;
  addr.type = BLE_ADDR_RANDOM;
  return ble_gap_unpair(&addr) == 0;
#else
  return false;
#endif
}

bool enabled() {
  return settings::getBleEnabled();
}

bool initialized() {
  return bleInitialized;
}

bool connected() {
  return bleActive && bleInitialized && bleServer != nullptr && bleServer->getConnectedCount() > 0;
}

uint32_t connectedCount() {
  if (!bleInitialized || !bleServer) return 0;
  return bleServer->getConnectedCount();
}

String stateString() {
  if (!bleActive) return "Off";
  if (connected()) return "Connected";
  return "Advertising";
}

String peersJson() {
  String j = "[";
#if defined(CONFIG_NIMBLE_ENABLED)
  if (bleInitialized && bleServer) {
    auto peers = bleServer->getPeerDevices(false);
    bool first = true;
    for (auto &kv : peers) {
      struct ble_gap_conn_desc desc;
      if (ble_gap_conn_find(kv.first, &desc) != 0) continue;
      int8_t rssi = 0;
      bool hasRssi = (ble_gap_conn_rssi(kv.first, &rssi) == 0);
      if (!first) j += ",";
      first = false;
      j += "{";
      j += "\"handle\":" + String(kv.first);
      j += ",\"addr\":\"" + formatBleAddr(desc.peer_id_addr) + "\"";
      j += ",\"rssi\":" + String(hasRssi ? rssi : 0);
      j += ",\"encrypted\":" + String(desc.sec_state.encrypted ? "true" : "false");
      j += ",\"bonded\":" + String(desc.sec_state.bonded ? "true" : "false");
      j += "}";
    }
  }
#endif
  j += "]";
  return j;
}

String bondedJson() {
  String j = "[";
#if defined(CONFIG_NIMBLE_ENABLED)
  if (bleInitialized) {
    ble_addr_t addrs[8];
    int count = 0;
    if (ble_store_util_bonded_peers(addrs, &count, 8) == 0) {
      for (int i = 0; i < count; ++i) {
        if (i > 0) j += ",";
        j += "\"" + formatBleAddr(addrs[i]) + "\"";
      }
    }
  }
#endif
  j += "]";
  return j;
}

void sendKeyboardReport(uint8_t modifiers, const uint8_t *keys, uint8_t keyCount) {
  if (!connected() || !inputKb) return;
  kbReport.modifier = modifiers;
  kbReport.reserved = 0;
  memset(kbReport.keycode, 0, sizeof(kbReport.keycode));
  for (uint8_t i = 0; i < keyCount && i < 6; ++i) {
    kbReport.keycode[i] = keys[i];
  }
  inputKb->setValue(reinterpret_cast<uint8_t *>(&kbReport), sizeof(kbReport));
  inputKb->notify();
}

void pressModifier(uint8_t modMask) {
  if (!connected() || !inputKb) return;
  kbReport.modifier |= modMask;
  inputKb->setValue(reinterpret_cast<uint8_t *>(&kbReport), sizeof(kbReport));
  inputKb->notify();
}

void pressKeyHeld(uint8_t keycode) {
  if (!connected() || !inputKb) return;
  for (int i = 0; i < 6; ++i) {
    if (kbReport.keycode[i] == keycode) return;
    if (kbReport.keycode[i] == 0) {
      kbReport.keycode[i] = keycode;
      break;
    }
  }
  inputKb->setValue(reinterpret_cast<uint8_t *>(&kbReport), sizeof(kbReport));
  inputKb->notify();
}

void releaseKeyboard() {
  if (!connected() || !inputKb) return;
  memset(&kbReport, 0, sizeof(kbReport));
  inputKb->setValue(reinterpret_cast<uint8_t *>(&kbReport), sizeof(kbReport));
  inputKb->notify();
}

void sendRelMouse(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel, int8_t pan) {
  if (!connected() || !inputRelMouse) return;
  hid_mouse_report_t report = {
    .buttons = buttons,
    .x = dx,
    .y = dy,
    .wheel = wheel,
    .pan = pan
  };
  inputRelMouse->setValue(reinterpret_cast<uint8_t *>(&report), sizeof(report));
  inputRelMouse->notify();
}

void sendAbsMouse(uint8_t buttons, int16_t x, int16_t y, int8_t wheel, int8_t pan) {
  if (!connected() || !inputAbsMouse) return;
  hid_abs_mouse_report_t report = {
    .buttons = buttons,
    .x = x,
    .y = y,
    .wheel = wheel,
    .pan = pan
  };
  inputAbsMouse->setValue(reinterpret_cast<uint8_t *>(&report), sizeof(report));
  inputAbsMouse->notify();
}

} // namespace ble_hid
