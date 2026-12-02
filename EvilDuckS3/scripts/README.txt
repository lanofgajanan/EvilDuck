EvilDuckS3 Curated Script Library
=================================

Folders
  demos/      Feature tests (Notepad, typing, RGB LED, Mouse, KEYCODE, LOCALE)
  windows/    Windows utilities & diagnostics (cmd, ping, sysinfo, shortcuts, Rickroll)
  linux/      Linux terminal, ping, sysinfo, nano
  macos/      macOS Spotlight & lock screen
  advanced/   VAR, IF/ELSE, WHILE, USBMODE, SPIFFS I/O, ATTACKMODE

Mouse Commands (NORMAL USB mode)
  MOUSE MOVE <dx> <dy>        Relative move (+dx=Right, -dx=Left, +dy=Down, -dy=Up)
  MOUSE GOTO <x> <y>          Absolute jump (0..32767 or 50% 50%)
  MOUSE CLICK <LEFT|RIGHT|MIDDLE>
  MOUSE PRESS / RELEASE <btn>
  MOUSE SCROLL <steps>        + up, - down

Built-in firmware examples (auto-installed to SPIFFS on boot): examples/* and windows/rickroll.txt
Sync scripts/ -> data/ with: .\scripts\sync_to_data.ps1

Only test on systems you own or are authorized to use.
