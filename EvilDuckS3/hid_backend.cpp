#include "hid_backend.h"
#include "ble_hid.h"
#include "debug.h"
#include "settings.h"
#include "keyboard_locale.h"
#include "USB.h"
#include "USBHID.h"
#include "USBHIDKeyboard.h"
#include "tusb.h"
#include "class/hid/hid_device.h"
#include "usb_msc.h"

// BIOS USB polling is slow on older host controllers (e.g. legacy HP BIOS / GRUB).
// Key presses must be held ~60-100 ms before release, with a ~30 ms gap between keys.
constexpr uint32_t BOOT_HOLD_MS = 80;
constexpr uint32_t BOOT_RELEASE_GAP_MS = 30;
constexpr uint8_t HID_REPORT_ID_ABSMOUSE = 10;

namespace {

constexpr uint8_t HID_A = 0x04;
constexpr uint8_t HID_1 = 0x1E;
constexpr uint8_t HID_ENTER = 0x28;
constexpr uint8_t HID_ESCAPE = 0x29;
constexpr uint8_t HID_BACKSPACE = 0x2A;
constexpr uint8_t HID_TAB = 0x2B;
constexpr uint8_t HID_SPACE = 0x2C;
constexpr uint8_t HID_MINUS = 0x2D;
constexpr uint8_t HID_EQUAL = 0x2E;
constexpr uint8_t HID_LEFT_BRACE = 0x2F;
constexpr uint8_t HID_RIGHT_BRACE = 0x30;
constexpr uint8_t HID_BACKSLASH = 0x31;
constexpr uint8_t HID_SEMICOLON = 0x33;
constexpr uint8_t HID_APOSTROPHE = 0x34;
constexpr uint8_t HID_GRAVE = 0x35;
constexpr uint8_t HID_COMMA = 0x36;
constexpr uint8_t HID_DOT = 0x37;
constexpr uint8_t HID_SLASH = 0x38;
constexpr uint8_t HID_CAPSLOCK = 0x39;
constexpr uint8_t HID_DELETE = 0x4C;
constexpr uint8_t HID_INSERT = 0x49;
constexpr uint8_t HID_HOME = 0x4A;
constexpr uint8_t HID_PAGEUP = 0x4B;
constexpr uint8_t HID_END = 0x4D;
constexpr uint8_t HID_PAGEDOWN = 0x4E;
constexpr uint8_t HID_RIGHT = 0x4F;
constexpr uint8_t HID_LEFT = 0x50;
constexpr uint8_t HID_DOWN = 0x51;
constexpr uint8_t HID_UP = 0x52;
constexpr uint8_t HID_NUMLOCK = 0x53;
constexpr uint8_t HID_NUM_SLASH = 0x54;
constexpr uint8_t HID_NUM_ASTERISK = 0x55;
constexpr uint8_t HID_NUM_MINUS = 0x56;
constexpr uint8_t HID_NUM_PLUS = 0x57;
constexpr uint8_t HID_NUM_ENTER = 0x58;
constexpr uint8_t HID_NUM_1 = 0x59;
constexpr uint8_t HID_NUM_2 = 0x5A;
constexpr uint8_t HID_NUM_3 = 0x5B;
constexpr uint8_t HID_NUM_4 = 0x5C;
constexpr uint8_t HID_NUM_5 = 0x5D;
constexpr uint8_t HID_NUM_6 = 0x5E;
constexpr uint8_t HID_NUM_7 = 0x5F;
constexpr uint8_t HID_NUM_8 = 0x60;
constexpr uint8_t HID_NUM_9 = 0x61;
constexpr uint8_t HID_NUM_0 = 0x62;
constexpr uint8_t HID_NUM_DOT = 0x63;
constexpr uint8_t HID_APP = 0x65;
constexpr uint8_t HID_PRINTSCREEN = 0x46;
constexpr uint8_t HID_SCROLLLOCK = 0x47;
constexpr uint8_t HID_PAUSE = 0x48;

// Plain standard 8-byte boot keyboard report descriptor (no report ID)
static const uint8_t boot_keyboard_report_desc[] = {
  TUD_HID_REPORT_DESC_KEYBOARD()
};

// Relative and Absolute mouse report descriptors (only registered in NORMAL mode)
static const uint8_t rel_mouse_report_desc[] = {
  TUD_HID_REPORT_DESC_MOUSE(HID_REPORT_ID(HID_REPORT_ID_MOUSE))
};
static const uint8_t abs_mouse_report_desc[] = {
  TUD_HID_REPORT_DESC_ABSMOUSE(HID_REPORT_ID(HID_REPORT_ID_ABSMOUSE))
};

// Strict Boot Protocol Keyboard (Class 3, SubClass 1, Protocol 1, no Report ID)
class BootKeyboardDevice : public USBHIDDevice {
public:
  BootKeyboardDevice(USBHID *hid) : _hid(hid) {
    memset(&_report, 0, sizeof(_report));
    _hid->addDevice(this, sizeof(boot_keyboard_report_desc));
  }

  uint16_t _onGetDescriptor(uint8_t *dst) override {
    memcpy(dst, boot_keyboard_report_desc, sizeof(boot_keyboard_report_desc));
    return sizeof(boot_keyboard_report_desc);
  }

  void _onOutput(uint8_t report_id, const uint8_t *buffer, uint16_t len) override {
    (void)report_id;
    (void)buffer;
    (void)len;
  }

  bool sendRawReport(uint8_t modifiers, const uint8_t *keys, uint8_t keyCount) {
    _report.modifier = modifiers;
    _report.reserved = 0;
    memset(_report.keycode, 0, sizeof(_report.keycode));
    for (uint8_t i = 0; i < keyCount && i < 6; ++i) {
      _report.keycode[i] = keys[i];
    }
    return _hid->SendReport(0, &_report, sizeof(_report));
  }

  bool releaseAll() {
    memset(&_report, 0, sizeof(_report));
    return _hid->SendReport(0, &_report, sizeof(_report));
  }

  void pressKeyHeld(uint8_t keycode) {
    for (int i = 0; i < 6; ++i) {
      if (_report.keycode[i] == keycode) return;
      if (_report.keycode[i] == 0) {
        _report.keycode[i] = keycode;
        break;
      }
    }
    _hid->SendReport(0, &_report, sizeof(_report));
  }

  void setModifiers(uint8_t modifiers) {
    _report.modifier |= modifiers;
    _hid->SendReport(0, &_report, sizeof(_report));
  }

private:
  USBHID *_hid;
  hid_keyboard_report_t _report;
};

class NormalRelMouseDevice : public USBHIDDevice {
public:
  NormalRelMouseDevice(USBHID *hid) : _hid(hid) {
    _hid->addDevice(this, sizeof(rel_mouse_report_desc));
  }

  uint16_t _onGetDescriptor(uint8_t *dst) override {
    memcpy(dst, rel_mouse_report_desc, sizeof(rel_mouse_report_desc));
    return sizeof(rel_mouse_report_desc);
  }

  bool send(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel, int8_t pan) {
    hid_mouse_report_t report = {
      .buttons = buttons,
      .x = dx,
      .y = dy,
      .wheel = wheel,
      .pan = pan
    };
    return _hid->SendReport(HID_REPORT_ID_MOUSE, &report, sizeof(report));
  }

private:
  USBHID *_hid;
};

class NormalAbsMouseDevice : public USBHIDDevice {
public:
  NormalAbsMouseDevice(USBHID *hid) : _hid(hid) {
    _hid->addDevice(this, sizeof(abs_mouse_report_desc));
  }

  uint16_t _onGetDescriptor(uint8_t *dst) override {
    memcpy(dst, abs_mouse_report_desc, sizeof(abs_mouse_report_desc));
    return sizeof(abs_mouse_report_desc);
  }

  bool send(uint8_t buttons, int16_t x, int16_t y, int8_t wheel, int8_t pan) {
    hid_abs_mouse_report_t report = {
      .buttons = buttons,
      .x = x,
      .y = y,
      .wheel = wheel,
      .pan = pan
    };
    return _hid->SendReport(HID_REPORT_ID_ABSMOUSE, &report, sizeof(report));
  }

private:
  USBHID *_hid;
};

static bool isBootMode = true;
static USBHID *pHid = nullptr;
static BootKeyboardDevice *pBootKb = nullptr;
static USBHIDKeyboard *pNormalKb = nullptr;
static NormalRelMouseDevice *pRelMouse = nullptr;
static NormalAbsMouseDevice *pAbsMouse = nullptr;
static uint8_t mouseBtns = 0;
static int16_t lastAbsX = 0;
static int16_t lastAbsY = 0;

bool usbHidReady() {
  return pHid != nullptr && pHid->ready();
}

bool bleReady() {
  return ble_hid::connected();
}

void applyModifiersNormal(uint8_t modifiers) {
  if (!pNormalKb) return;
  if (modifiers & 0x01) pNormalKb->pressRaw(0xE0);
  if (modifiers & 0x02) pNormalKb->pressRaw(0xE1);
  if (modifiers & 0x04) pNormalKb->pressRaw(0xE2);
  if (modifiers & 0x08) pNormalKb->pressRaw(0xE3);
  if (modifiers & 0x10) pNormalKb->pressRaw(0xE4);
  if (modifiers & 0x20) pNormalKb->pressRaw(0xE5);
  if (modifiers & 0x40) pNormalKb->pressRaw(0xE6);
  if (modifiers & 0x80) pNormalKb->pressRaw(0xE7);
}

} // namespace

namespace hid_backend {

void begin() {
  String mode = settings::getUsbMode();
  mode.toUpperCase();

  if (mode == "NORMAL") {
    isBootMode = false;
    debug::info("USB Mode: NORMAL (Standard HID Keyboard + Rel/Abs Mouse, fast timing)");
    pHid = new USBHID(HID_ITF_PROTOCOL_NONE);
    pNormalKb = new USBHIDKeyboard();
    pRelMouse = new NormalRelMouseDevice(pHid);
    pAbsMouse = new NormalAbsMouseDevice(pHid);
    pHid->begin();
    pNormalKb->begin();
    usb_msc::init();
    USB.begin();
  } else {
    isBootMode = true;
    debug::info("USB Mode: BOOT (Strict BIOS Boot Keyboard: Class 3, SubClass 1, Protocol 1, EP 1)");
    pHid = new USBHID(HID_ITF_PROTOCOL_KEYBOARD);
    pBootKb = new BootKeyboardDevice(pHid);
    pHid->begin();
    USB.begin();
  }
}

bool keyNameToHid(const String &input, uint8_t &outCode) {
  String key = input;
  key.trim();
  key.toUpperCase();

  if (key.length() == 1) {
    char c = key[0];
    if (c >= 'A' && c <= 'Z') {
      outCode = HID_A + static_cast<uint8_t>(c - 'A');
      return true;
    }
    if (c >= '1' && c <= '9') {
      outCode = HID_1 + static_cast<uint8_t>(c - '1');
      return true;
    }
    if (c == '0') { outCode = 0x27; return true; }
  }

  if (key == "ENTER" || key == "RETURN") { outCode = HID_ENTER; return true; }
  if (key == "ESC" || key == "ESCAPE") { outCode = HID_ESCAPE; return true; }
  if (key == "TAB") { outCode = HID_TAB; return true; }
  if (key == "SPACE") { outCode = HID_SPACE; return true; }
  if (key == "MINUS") { outCode = HID_MINUS; return true; }
  if (key == "EQUAL") { outCode = HID_EQUAL; return true; }
  if (key == "LBRACE" || key == "LEFTBRACE") { outCode = HID_LEFT_BRACE; return true; }
  if (key == "RBRACE" || key == "RIGHTBRACE") { outCode = HID_RIGHT_BRACE; return true; }
  if (key == "BACKSLASH") { outCode = HID_BACKSLASH; return true; }
  if (key == "SEMICOLON") { outCode = HID_SEMICOLON; return true; }
  if (key == "APOSTROPHE" || key == "QUOTE") { outCode = HID_APOSTROPHE; return true; }
  if (key == "GRAVE" || key == "BACKTICK") { outCode = HID_GRAVE; return true; }
  if (key == "COMMA") { outCode = HID_COMMA; return true; }
  if (key == "DOT" || key == "PERIOD") { outCode = HID_DOT; return true; }
  if (key == "SLASH") { outCode = HID_SLASH; return true; }
  if (key == "BACKSPACE") { outCode = HID_BACKSPACE; return true; }
  if (key == "INSERT") { outCode = HID_INSERT; return true; }
  if (key == "HOME") { outCode = HID_HOME; return true; }
  if (key == "PAGEUP") { outCode = HID_PAGEUP; return true; }
  if (key == "PAGEDOWN") { outCode = HID_PAGEDOWN; return true; }
  if (key == "END") { outCode = HID_END; return true; }
  if (key == "DELETE" || key == "DEL") { outCode = HID_DELETE; return true; }
  if (key == "UP" || key == "UPARROW") { outCode = HID_UP; return true; }
  if (key == "DOWN" || key == "DOWNARROW") { outCode = HID_DOWN; return true; }
  if (key == "LEFT" || key == "LEFTARROW") { outCode = HID_LEFT; return true; }
  if (key == "RIGHT" || key == "RIGHTARROW") { outCode = HID_RIGHT; return true; }
  if (key == "MENU" || key == "APP") { outCode = HID_APP; return true; }
  if (key == "PAUSE" || key == "BREAK") { outCode = HID_PAUSE; return true; }
  if (key == "CAPSLOCK") { outCode = HID_CAPSLOCK; return true; }
  if (key == "NUMLOCK") { outCode = HID_NUMLOCK; return true; }
  if (key == "PRINTSCREEN") { outCode = HID_PRINTSCREEN; return true; }
  if (key == "SCROLLLOCK") { outCode = HID_SCROLLLOCK; return true; }
  if (key == "NUM_ASTERIX" || key == "NUM_ASTERISK") { outCode = HID_NUM_ASTERISK; return true; }
  if (key == "NUM_ENTER") { outCode = HID_NUM_ENTER; return true; }
  if (key == "NUM_MINUS") { outCode = HID_NUM_MINUS; return true; }
  if (key == "NUM_DOT") { outCode = HID_NUM_DOT; return true; }
  if (key == "NUM_PLUS") { outCode = HID_NUM_PLUS; return true; }
  if (key == "NUM_SLASH") { outCode = HID_NUM_SLASH; return true; }
  if (key == "NUM_0") { outCode = HID_NUM_0; return true; }
  if (key == "NUM_1") { outCode = HID_NUM_1; return true; }
  if (key == "NUM_2") { outCode = HID_NUM_2; return true; }
  if (key == "NUM_3") { outCode = HID_NUM_3; return true; }
  if (key == "NUM_4") { outCode = HID_NUM_4; return true; }
  if (key == "NUM_5") { outCode = HID_NUM_5; return true; }
  if (key == "NUM_6") { outCode = HID_NUM_6; return true; }
  if (key == "NUM_7") { outCode = HID_NUM_7; return true; }
  if (key == "NUM_8") { outCode = HID_NUM_8; return true; }
  if (key == "NUM_9") { outCode = HID_NUM_9; return true; }

  if (key.startsWith("F")) {
    int n = key.substring(1).toInt();
    if (n >= 1 && n <= 24) {
      outCode = static_cast<uint8_t>(0x3A + (n - 1));
      return true;
    }
  }
  return false;
}

void pressModifier(uint8_t modMask) {
  bool u = usbHidReady();
  bool b = bleReady();
  if (b) ble_hid::pressModifier(modMask);
  if (u) {
    if (isBootMode && pBootKb) {
      pBootKb->setModifiers(modMask);
      delay(BOOT_HOLD_MS);
    } else if (!isBootMode) {
      applyModifiersNormal(modMask);
    }
  } else if (b) {
    delay(8);
  }
}

void pressKeyHeld(uint8_t hidKeycode) {
  bool u = usbHidReady();
  bool b = bleReady();
  if (b) ble_hid::pressKeyHeld(hidKeycode);
  if (u) {
    if (isBootMode && pBootKb) {
      pBootKb->pressKeyHeld(hidKeycode);
      delay(BOOT_HOLD_MS);
    } else if (!isBootMode && pNormalKb) {
      pNormalKb->pressRaw(hidKeycode);
    }
  } else if (b) {
    delay(8);
  }
}

void pressReport(uint8_t modifiers, const uint8_t *keys, uint8_t keyCount) {
  bool u = usbHidReady();
  bool b = bleReady();
  if (b) ble_hid::sendKeyboardReport(modifiers, keys, keyCount);
  if (u) {
    if (isBootMode && pBootKb) {
      pBootKb->sendRawReport(modifiers, keys, keyCount);
      delay(BOOT_HOLD_MS);
    } else if (!isBootMode) {
      applyModifiersNormal(modifiers);
      for (uint8_t i = 0; i < keyCount && i < 6; ++i) {
        if (keys[i] && pNormalKb) pNormalKb->pressRaw(keys[i]);
      }
      delay(5);
    }
  } else if (b) {
    delay(8);
  }
}

void pressKeycode(uint8_t hidKeycode, uint8_t modifiers) {
  pressReport(modifiers, &hidKeycode, hidKeycode ? 1 : 0);
  releaseAll();
}

bool pressNamedCombo(const String &keyName, uint8_t modifiers) {
  uint8_t keycode = 0;
  if (!keyNameToHid(keyName, keycode)) return false;
  pressKeycode(keycode, modifiers);
  return true;
}

void releaseAll() {
  bool u = usbHidReady();
  bool b = bleReady();
  if (b) ble_hid::releaseKeyboard();
  if (u) {
    if (isBootMode && pBootKb) {
      pBootKb->releaseAll();
      delay(BOOT_RELEASE_GAP_MS);
    } else if (!isBootMode && pNormalKb) {
      pNormalKb->releaseAll();
      delay(4);
    }
  } else if (b) {
    delay(8);
  }
}

void sendText(const String &text) {
  if (isBootMode || bleReady()) {
    keyboard_locale::write(text);
  } else if (pNormalKb && usbHidReady()) {
    pNormalKb->print(text);
  }
}

void sendTextLn(const String &text) {
  sendText(text);
  pressEnter();
}

void pressEnter() { pressKeycode(HID_ENTER, 0); }
void pressTab() { pressKeycode(HID_TAB, 0); }
void pressEscape() { pressKeycode(HID_ESCAPE, 0); }
void pressSpace() { pressKeycode(HID_SPACE, 0); }
void pressBackspace() { pressKeycode(HID_BACKSPACE, 0); }
void pressDelete() { pressKeycode(HID_DELETE, 0); }
void pressArrowUp() { pressKeycode(HID_UP, 0); }
void pressArrowDown() { pressKeycode(HID_DOWN, 0); }
void pressArrowLeft() { pressKeycode(HID_LEFT, 0); }
void pressArrowRight() { pressKeycode(HID_RIGHT, 0); }

bool usbConnected() {
  return tud_connected();
}

bool usbMounted() {
  return tud_mounted();
}

bool usbSuspended() {
  return tud_suspended();
}

bool usbReady() {
  return usbHidReady();
}

bool mouseAvailable() {
  return (!isBootMode && pRelMouse != nullptr && pAbsMouse != nullptr) || bleReady();
}

void mouseMove(int16_t dx, int16_t dy, int8_t wheel, int8_t pan) {
  bool usbOk = (!isBootMode && pRelMouse != nullptr && usbHidReady());
  bool bleOk = bleReady();
  if (!usbOk && !bleOk) return;
  int16_t remX = dx;
  int16_t remY = dy;
  int8_t remW = wheel;
  int8_t remP = pan;
  do {
    int8_t sx = (remX > 127) ? 127 : ((remX < -127) ? -127 : static_cast<int8_t>(remX));
    int8_t sy = (remY > 127) ? 127 : ((remY < -127) ? -127 : static_cast<int8_t>(remY));
    if (usbOk) pRelMouse->send(mouseBtns, sx, sy, remW, remP);
    if (bleOk) ble_hid::sendRelMouse(mouseBtns, sx, sy, remW, remP);
    remX -= sx;
    remY -= sy;
    remW = 0;
    remP = 0;
    if (remX != 0 || remY != 0) delay(4);
  } while (remX != 0 || remY != 0);
}

void mouseMoveAbs(int16_t x, int16_t y, int8_t wheel, int8_t pan) {
  bool usbOk = (!isBootMode && pAbsMouse != nullptr && usbHidReady());
  bool bleOk = bleReady();
  if (!usbOk && !bleOk) return;
  lastAbsX = constrain(x, 0, 32767);
  lastAbsY = constrain(y, 0, 32767);
  if (usbOk) pAbsMouse->send(mouseBtns, lastAbsX, lastAbsY, wheel, pan);
  if (bleOk) ble_hid::sendAbsMouse(mouseBtns, lastAbsX, lastAbsY, wheel, pan);
}

void mouseClick(uint8_t buttons) {
  bool usbOk = (!isBootMode && pRelMouse != nullptr && usbHidReady());
  bool bleOk = bleReady();
  if (!usbOk && !bleOk) return;
  uint8_t prev = mouseBtns;
  uint8_t down = prev | buttons;
  uint8_t up = prev & static_cast<uint8_t>(~buttons);
  if (usbOk) pRelMouse->send(down, 0, 0, 0, 0);
  if (bleOk) ble_hid::sendRelMouse(down, 0, 0, 0, 0);
  delay(12);
  if (usbOk) pRelMouse->send(up, 0, 0, 0, 0);
  if (bleOk) ble_hid::sendRelMouse(up, 0, 0, 0, 0);
  mouseBtns = up;
  delay(4);
}

void mousePress(uint8_t buttons) {
  bool usbOk = (!isBootMode && pRelMouse != nullptr && usbHidReady());
  bool bleOk = bleReady();
  if (!usbOk && !bleOk) return;
  mouseBtns |= buttons;
  if (usbOk) pRelMouse->send(mouseBtns, 0, 0, 0, 0);
  if (bleOk) ble_hid::sendRelMouse(mouseBtns, 0, 0, 0, 0);
}

void mouseRelease(uint8_t buttons) {
  bool usbOk = (!isBootMode && pRelMouse != nullptr && usbHidReady());
  bool bleOk = bleReady();
  if (!usbOk && !bleOk) return;
  mouseBtns &= static_cast<uint8_t>(~buttons);
  if (usbOk) pRelMouse->send(mouseBtns, 0, 0, 0, 0);
  if (bleOk) ble_hid::sendRelMouse(mouseBtns, 0, 0, 0, 0);
}

void mouseReleaseAll() {
  bool usbOk = (!isBootMode && pRelMouse != nullptr && usbHidReady());
  bool bleOk = bleReady();
  if (!usbOk && !bleOk) return;
  mouseBtns = 0;
  if (usbOk) pRelMouse->send(0, 0, 0, 0, 0);
  if (bleOk) ble_hid::sendRelMouse(0, 0, 0, 0, 0);
}

uint8_t mouseButtons() {
  return mouseBtns;
}

} // namespace hid_backend
