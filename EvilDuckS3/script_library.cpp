#include "script_library.h"
#include "storage.h"
#include "spiffs.h"
#include <SPIFFS.h>

struct ExampleScript {
  const char *name;
  const char *body;
};

static const ExampleScript EXAMPLES[] = {
  {"examples/hello_notepad.txt",
   "REM Open Notepad (Windows) and type a quick HID test\n"
   "DEFAULTDELAY 80\n"
   "GUI r\n"
   "DELAY 400\n"
   "STRING notepad\n"
   "ENTER\n"
   "DELAY 600\n"
   "STRING Hello from EvilDuck S3!\n"
   "ENTER\n"},
  {"examples/net_ping_check.txt",
   "REM Windows — quick ping connectivity check on screen (no PowerShell)\n"
   "DEFAULTDELAY 60\n"
   "GUI r\n"
   "DELAY 400\n"
   "STRING cmd /k ping -n 4 1.1.1.1 & echo. & echo Check complete.\n"
   "ENTER\n"},
  {"examples/sysinfo_check.txt",
   "REM Windows — quick OS & IP summary on screen (no PowerShell)\n"
   "DEFAULTDELAY 60\n"
   "GUI r\n"
   "DELAY 400\n"
   "STRING cmd /k systeminfo | findstr /B /C:\"OS Name\" /C:\"OS Version\" /C:\"System Type\" & ipconfig | findstr IPv4\n"
   "ENTER\n"},
  {"examples/linux_terminal.txt",
   "REM Linux — open terminal and print system summary\n"
   "DEFAULTDELAY 80\n"
   "CTRL ALT t\n"
   "DELAY 700\n"
   "STRING uname -a && ip -br a\n"
   "ENTER\n"},
  {"examples/led_rainbow_test.txt",
   "REM Cycle onboard RGB LED colors\n"
   "LED 255 0 0\n"
   "DELAY 350\n"
   "LED 0 255 0\n"
   "DELAY 350\n"
   "LED 0 0 255\n"
   "DELAY 350\n"
   "LED 0 255 136\n"},
  {"examples/mouse_square.txt",
   "REM Mouse demo (NORMAL USB mode): center cursor then trace a square\n"
   "DEFAULTDELAY 150\n"
   "MOUSE GOTO 50% 50%\n"
   "MOUSE MOVE 120 0\n"
   "MOUSE MOVE 0 120\n"
   "MOUSE MOVE -120 0\n"
   "MOUSE MOVE 0 -120\n"},
  {"examples/mouse_jiggler.txt",
   "REM Keep PC awake (NORMAL USB mode) — press Stop in Web UI to end\n"
   "VAR $run = 1\n"
   "WHILE $run\n"
   "  MOUSE MOVE 4 0\n"
   "  DELAY 1000\n"
   "  MOUSE MOVE -4 0\n"
   "  DELAY 1000\n"
   "ENDWHILE\n"},
  {"windows/rickroll.txt",
   "REM Windows — opens Rick Astley in default browser (no PowerShell/AMSI)\n"
   "DEFAULTDELAY 60\n"
   "DELAY 800\n"
   "GUI r\n"
   "DELAY 400\n"
   "STRING https://youtu.be/dQw4w9WgXcQ\n"
   "ENTER\n"},
};

static const char *LEGACY_EXAMPLES[] = {
  "/examples/hello.txt",
  "/examples/linux_shell.txt",
  "/examples/save_log.txt",
  "/examples/attackmode_demo.txt",
  "/windows/hacker_terminals_3_monitors.txt",
};

namespace script_library {

bool allExamplesOnDisk() {
  for (size_t i = 0; i < sizeof(EXAMPLES) / sizeof(EXAMPLES[0]); ++i) {
    storage::Ref ref;
    if (!storage::parseRef(String(EXAMPLES[i].name), ref)) return false;
    if (!storage::exists(ref)) return false;
  }
  return true;
}

void installIfNeeded() {
  if (!SPIFFS.exists("/examples/.v2_clean")) {
    for (size_t i = 0; i < sizeof(LEGACY_EXAMPLES) / sizeof(LEGACY_EXAMPLES[0]); ++i) {
      if (SPIFFS.exists(LEGACY_EXAMPLES[i])) {
        SPIFFS.remove(LEGACY_EXAMPLES[i]);
      }
    }
    File m = SPIFFS.open("/examples/.v2_clean", FILE_WRITE);
    if (m) { m.print("1"); m.close(); }
  }

  if (allExamplesOnDisk()) return;
  for (size_t i = 0; i < sizeof(EXAMPLES) / sizeof(EXAMPLES[0]); ++i) {
    storage::Ref ref;
    if (!storage::parseRef(String(EXAMPLES[i].name), ref)) continue;
    storage::writeFile(ref, String(EXAMPLES[i].body));
  }
  File f = SPIFFS.open("/examples/.installed", FILE_WRITE);
  if (f) { f.print("1"); f.close(); }
}

String listJson() {
  String j = "[";
  bool first = true;
  for (size_t i = 0; i < sizeof(EXAMPLES) / sizeof(EXAMPLES[0]); ++i) {
    if (!first) j += ",";
    first = false;
    j += "\"" + String(EXAMPLES[i].name) + "\"";
  }
  j += "]";
  return j;
}

String listSpiffsOnlyJson() {
  return storage::listAllScriptsJson();
}

String listCombinedJson() {
  String j = listJson();
  String spiffs = storage::listAllScriptsJson();
  if (spiffs.length() <= 2) return j;
  String inner = spiffs.substring(1, spiffs.length() - 1);
  if (!inner.length()) return j;
  if (j.length() <= 2) return spiffs;
  j.remove(j.length() - 1);
  j += ",";
  j += inner;
  j += "]";
  return j;
}

bool readFirmware(const String &name, String &out) {
  for (size_t i = 0; i < sizeof(EXAMPLES) / sizeof(EXAMPLES[0]); ++i) {
    if (name == EXAMPLES[i].name) {
      out = String(EXAMPLES[i].body);
      return true;
    }
  }
  return false;
}

bool readExample(const String &name, String &out) {
  if (readFirmware(name, out)) return true;
  storage::Ref ref;
  if (storage::parseRef(name, ref) && storage::exists(ref)) {
    out = storage::readFile(ref);
    return true;
  }
  return false;
}

}
