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
#include <host/ble_store.h>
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

  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->setAppearance(HID_KEYBOARD);
  adv->addServiceUUID(bleHid->hidService()->getUUID());
  adv->setScanResponse(true);
  adv->setMinPreferred(0x06);
  adv->setMaxPreferred(0x12);

  bleInitialized = true;
  debug::info("BLE HID initialized as \"" + devName + "\"");
}

} // namespace

namespace ble_hid {

void begin() {
  if (!settings::getBleEnabled()) {
    bleActive = false;
    debug::info("BLE HID disabled in settings");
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

bool enabled() {
  return settings::getBleEnabled();
}

bool initialized() {
  return bleInitialized;
}

bool connected() {
  return bleActive && bleInitialized && bleServer != nullptr && bleServer->getConnectedCount() > 0;
}

String stateString() {
  if (!bleActive) return "Off";
  if (connected()) return "Connected";
  return "Advertising";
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
