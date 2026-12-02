#pragma once
#include <Arduino.h>

namespace hid_backend {
  constexpr uint8_t MOUSE_BTN_LEFT   = 0x01;
  constexpr uint8_t MOUSE_BTN_RIGHT  = 0x02;
  constexpr uint8_t MOUSE_BTN_MIDDLE = 0x04;

  void begin();

  bool keyNameToHid(const String &input, uint8_t &outCode);

  void sendText(const String &text);
  void sendTextLn(const String &text);

  void pressModifier(uint8_t modMask);
  void pressKeyHeld(uint8_t hidKeycode);
  void pressKeycode(uint8_t hidKeycode, uint8_t modifiers = 0);
  void pressReport(uint8_t modifiers, const uint8_t *keys, uint8_t keyCount);
  bool pressNamedCombo(const String &keyName, uint8_t modifiers = 0);
  void releaseAll();

  void pressEnter();
  void pressTab();
  void pressEscape();
  void pressSpace();
  void pressBackspace();
  void pressDelete();
  void pressArrowUp();
  void pressArrowDown();
  void pressArrowLeft();
  void pressArrowRight();

  // USB link state
  bool usbConnected();
  bool usbMounted();
  bool usbSuspended();
  bool usbReady();

  // Mouse HID (active in NORMAL mode or when BLE is connected)
  bool mouseAvailable();
  void mouseMove(int16_t dx, int16_t dy, int8_t wheel = 0, int8_t pan = 0);
  void mouseMoveAbs(int16_t x, int16_t y, int8_t wheel = 0, int8_t pan = 0);
  void mouseClick(uint8_t buttons = MOUSE_BTN_LEFT);
  void mousePress(uint8_t buttons = MOUSE_BTN_LEFT);
  void mouseRelease(uint8_t buttons = MOUSE_BTN_LEFT);
  void mouseReleaseAll();
  uint8_t mouseButtons();
}
