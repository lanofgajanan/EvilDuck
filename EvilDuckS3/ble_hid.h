#pragma once
#include <Arduino.h>

namespace ble_hid {
  void begin();
  void setEnabled(bool on);
  bool clearBonds();

  bool enabled();
  bool initialized();
  bool connected();
  String stateString();

  void sendKeyboardReport(uint8_t modifiers, const uint8_t *keys, uint8_t keyCount);
  void pressModifier(uint8_t modMask);
  void pressKeyHeld(uint8_t keycode);
  void releaseKeyboard();

  void sendRelMouse(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel, int8_t pan);
  void sendAbsMouse(uint8_t buttons, int16_t x, int16_t y, int8_t wheel, int8_t pan);
}
