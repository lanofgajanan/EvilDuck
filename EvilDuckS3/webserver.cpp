#include "webserver.h"
#include "debug.h"
#include "duckscript.h"
#include "settings.h"
#include "com.h"
#include "cli.h"
#include "config.h"
#include "webfiles.h"
#include "storage.h"
#include "script_log.h"
#include "script_library.h"
#include "attackmode.h"
#include "led.h"
#include "thermal.h"
#include "hid_backend.h"
#include "ble_hid.h"

#include <WiFi.h>
#include <DNSServer.h>
#include <SPIFFS.h>
#include <SD.h>
#include <ESPAsyncWebServer.h>
#include <Update.h>

static AsyncWebServer server(80);
static AsyncWebSocket ws("/ws");
static DNSServer dnsServer;
static File uploadFile;
static bool uploadRejected = false;
static bool fwUpdateOk = false;
static AsyncWebSocketClient *activeWsClient = nullptr;

static bool checkAuth(AsyncWebServerRequest *req) {
  String pw = settings::getWebPassword();
  if (!pw.length()) return true;
  if (req->hasHeader("X-Duck-Password")) {
    return req->header("X-Duck-Password") == pw;
  }
  if (req->hasParam("pw")) {
    return req->getParam("pw")->value() == pw;
  }
  return false;
}

static void sendAuthRequired(AsyncWebServerRequest *req) {
  req->send(401, "text/plain", "Unauthorized — set X-Duck-Password header or ?pw=");
}

static String jsonEsc(const String &s) {
  String out;
  out.reserve(s.length() + 4);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == '\t') {
      out += "\\t";
    } else {
      out += c;
    }
  }
  return out;
}

static bool isScriptFile(const String &filename) {
  return filename.endsWith(".txt") || filename.endsWith(".duck");
}

static String scriptBaseName(const String &name) {
  if (name.startsWith("sd:") || name.startsWith("SD:")) return name.substring(3);
  return name;
}

static bool isSafeScriptName(const String &name) {
  String base = scriptBaseName(name);
  if (!base.length() || !isScriptFile(base)) return false;
  if (base.indexOf("..") >= 0 || base.indexOf('\\') >= 0) return false;
  for (size_t i = 0; i < base.length(); ++i) {
    char c = base[i];
    bool ok = (c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.' || c == '/';
    if (!ok) return false;
  }
  return true;
}

static bool parseScriptParam(const String &name, storage::Ref &ref) {
  if (!isSafeScriptName(name)) return false;
  if (!storage::parseRef(name, ref)) return false;
  return true;
}

static bool wantsSdStorage(AsyncWebServerRequest *req) {
  if (req->hasParam("storage")) {
    String v = req->getParam("storage")->value();
    v.toLowerCase();
    return v == "sd";
  }
  if (req->hasParam("storage", true)) {
    String v = req->getParam("storage", true)->value();
    v.toLowerCase();
    return v == "sd";
  }
  return false;
}

static String getContentType(const String &filename) {
  if (filename.endsWith(".html")) return "text/html";
  if (filename.endsWith(".css"))  return "text/css";
  if (filename.endsWith(".js"))   return "application/javascript";
  if (filename.endsWith(".png"))  return "image/png";
  if (filename.endsWith(".jpg"))  return "image/jpeg";
  if (filename.endsWith(".ico"))  return "image/x-icon";
  return "text/plain";
}

static bool loadScriptBody(const String &filename, String &body, String &err, int &httpCode);

static void handleListScripts(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  req->send(200, "application/json", storage::listAllScriptsJson());
}

static void handleLibrary(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  if (req->hasParam("s")) {
    String body, err;
    int code = 500;
    if (!loadScriptBody(req->getParam("s")->value(), body, err, code)) {
      req->send(code, "text/plain", err);
      return;
    }
    req->send(200, "text/plain", body);
    return;
  }
  if (req->hasParam("all")) {
    req->send(200, "application/json", script_library::listCombinedJson());
    return;
  }
  req->send(200, "application/json", script_library::listJson());
}

static void handleExecLog(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  if (req->hasParam("format") && req->getParam("format")->value() == "text") {
    req->send(200, "text/plain", script_log::getText());
    return;
  }
  req->send(200, "application/json", script_log::getJson());
}

static void handleStorageInfo(AsyncWebServerRequest *req) {
  req->send(200, "application/json", storage::infoJson());
}

static void handleDeleteScript(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  if (!req->hasParam("s")) {
    req->send(400, "text/plain", "Missing parameter s");
    return;
  }
  String filename = req->getParam("s")->value();
  storage::Ref ref;
  if (!parseScriptParam(filename, ref)) {
    req->send(400, "text/plain", "Invalid script name");
    return;
  }
  if (!storage::exists(ref)) {
    req->send(404, "text/plain", "Not found");
    return;
  }
  if (!storage::remove(ref)) {
    req->send(500, "text/plain", "Delete failed");
    return;
  }
  String curAutorun = settings::getAutorun();
  if (curAutorun.length() > 0) {
    bool sameScript = curAutorun.equalsIgnoreCase(filename) ||
                      curAutorun.equalsIgnoreCase(ref.display) ||
                      curAutorun.equalsIgnoreCase(ref.path);
    if (!sameScript && ref.volume == storage::Volume::SPIFFS &&
        curAutorun.indexOf(':') < 0 && curAutorun.indexOf('/') < 0 &&
        ref.path.endsWith("/" + curAutorun)) {
      storage::Ref tmp;
      sameScript = !storage::resolveScript(curAutorun, tmp);
    }
    if (sameScript) {
      settings::setAutorun("");
      settings::save();
      debug::info("Cleared autorun because deleted script was active target");
    }
  }
  req->send(200, "text/plain", "Deleted");
}

static void handleRunScript(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  if (req->hasParam("stop") || (req->hasParam("s") && req->getParam("s")->value() == "stop")) {
    duckscript::stop();
    req->send(200, "text/plain", "Execution stopped");
    return;
  }
  if (req->hasParam("cmd")) {
    String cmd = req->getParam("cmd")->value();
    if (!cmd.length()) {
      req->send(400, "text/plain", "Empty cmd");
      return;
    }
    if (!com::executeNow(cmd)) {
      req->send(400, "text/plain", "Command parse failed");
      return;
    }
    req->send(200, "text/plain", "Run: " + cmd);
    return;
  }

  if (!req->hasParam("s")) {
    req->send(400, "text/plain", "Missing parameter s");
    return;
  }
  String filename = req->getParam("s")->value();
  if (!isSafeScriptName(filename)) {
    req->send(400, "text/plain", "Invalid script name");
    return;
  }
  storage::Ref ref;
  if (!storage::resolveScript(filename, ref)) {
    String libraryBody;
    if (!script_library::readExample(filename, libraryBody)) {
      req->send(404, "text/plain", "Not found");
      return;
    }
    if (!storage::parseRef(filename, ref)) {
      req->send(400, "text/plain", "Invalid script name");
      return;
    }
    if (!storage::writeFile(ref, libraryBody)) {
      req->send(500, "text/plain", "Failed to install library script");
      return;
    }
    if (!storage::resolveScript(filename, ref)) {
      req->send(500, "text/plain", "Installed library script but could not resolve it");
      return;
    }
  }
  if (!duckscript::run(ref.display)) {
    req->send(409, "text/plain", "Already running or failed");
    return;
  }
  req->send(200, "text/plain", "Running");
}

static void handleSaveSettings(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  if (req->hasParam("ssid", true)) {
    String ssid = req->getParam("ssid", true)->value();
    if (!ssid.length() || ssid.length() > 32) {
      req->send(400, "text/plain", "Invalid ssid");
      return;
    }
    settings::setSSID(ssid);
  }

  if (req->hasParam("password", true)) {
    String password = req->getParam("password", true)->value();
    if (password.length() < 8 || password.length() > 63) {
      req->send(400, "text/plain", "Invalid password");
      return;
    }
    settings::setPassword(password);
  }

  if (req->hasParam("channel", true)) {
    uint8_t channel = static_cast<uint8_t>(req->getParam("channel", true)->value().toInt());
    if (channel < 1 || channel > 13) {
      req->send(400, "text/plain", "Invalid channel");
      return;
    }
    settings::setChannel(channel);
  }

  if (req->hasParam("autorun_script", true)) {
    String scriptName = req->getParam("autorun_script", true)->value();
    scriptName.trim();
    if (scriptName.equalsIgnoreCase("off") || scriptName.equalsIgnoreCase("none") ||
        scriptName.equalsIgnoreCase("disable") || scriptName.equalsIgnoreCase("disabled") ||
        scriptName.equalsIgnoreCase("clear") || scriptName == "\"\"" || scriptName == "''") {
      scriptName = "";
    }
    if (scriptName.length() && !isSafeScriptName(scriptName)) {
      req->send(400, "text/plain", "Invalid script name");
      return;
    }
    if (scriptName.length()) {
      storage::Ref ref;
      if (!storage::resolveScript(scriptName, ref)) {
        req->send(404, "text/plain", "Script not found");
        return;
      }
    }
    settings::setAutorun(scriptName);
  }

  if (req->hasParam("stealth", true)) {
    settings::setStealthMode(req->getParam("stealth", true)->value() == "1");
  }
  if (req->hasParam("hidden_ap", true)) {
    settings::setHiddenAp(req->getParam("hidden_ap", true)->value() == "1");
  }
  if (req->hasParam("disable_led", true)) {
    settings::setDisableLed(req->getParam("disable_led", true)->value() == "1");
  }
  if (req->hasParam("led_brightness", true)) {
    int b = req->getParam("led_brightness", true)->value().toInt();
    settings::setLedBrightness(constrain(b, 0, 255));
    led::setBrightness(settings::getLedBrightness());
  }
  if (req->hasParam("wifi_power", true)) {
    settings::setWifiPowerLevel(req->getParam("wifi_power", true)->value());
    WiFi.setTxPower((wifi_power_t)settings::getWifiPower());
  }
  if (req->hasParam("wifi_enabled", true)) {
    settings::setWifiEnabled(req->getParam("wifi_enabled", true)->value() == "1");
  }
  bool bleConfigChanged = false;
  if (req->hasParam("ble_name", true)) {
    String bn = req->getParam("ble_name", true)->value();
    bn.trim();
    if (!bn.length() || bn.length() > 24) {
      req->send(400, "text/plain", "Invalid BLE name (1-24 chars)");
      return;
    }
    settings::setBleName(bn);
    bleConfigChanged = true;
  }
  if (req->hasParam("ble_swift_pair", true)) {
    settings::setBleSwiftPair(req->getParam("ble_swift_pair", true)->value() == "1");
    bleConfigChanged = true;
  }
  if (req->hasParam("ble_appearance", true)) {
    String app = req->getParam("ble_appearance", true)->value();
    app.trim();
    app.toLowerCase();
    if (app != "keyboard" && app != "mouse" && app != "combo") {
      req->send(400, "text/plain", "Invalid BLE appearance (keyboard/mouse/combo)");
      return;
    }
    settings::setBleAppearance(app);
    bleConfigChanged = true;
  }
  if (req->hasParam("ble_power", true)) {
    String pwr = req->getParam("ble_power", true)->value();
    pwr.trim();
    pwr.toLowerCase();
    if (pwr != "low" && pwr != "med" && pwr != "medium" && pwr != "high") {
      req->send(400, "text/plain", "Invalid BLE TX power (low/med/high)");
      return;
    }
    settings::setBlePower(pwr == "medium" ? "med" : pwr);
    bleConfigChanged = true;
  }
  if (req->hasParam("ble_enabled", true)) {
    ble_hid::setEnabled(req->getParam("ble_enabled", true)->value() == "1");
  } else if (bleConfigChanged) {
    ble_hid::reconfigure();
  }

  if (req->hasParam("led_color", true)) {
    if (!settings::setLedColorHex(req->getParam("led_color", true)->value())) {
      req->send(400, "text/plain", "Invalid LED color");
      return;
    }
  }
  if (req->hasParam("web_password", true)) {
    settings::setWebPassword(req->getParam("web_password", true)->value());
  }
  if (req->hasParam("autorun_delay_min", true) && req->hasParam("autorun_delay_max", true)) {
    settings::setAutorunDelay(
        static_cast<uint16_t>(req->getParam("autorun_delay_min", true)->value().toInt()),
        static_cast<uint16_t>(req->getParam("autorun_delay_max", true)->value().toInt()));
  }

  settings::save();
  if (settings::getDisableLed()) {
    led::setColor(0, 0, 0);
  } else if (!duckscript::running()) {
    uint32_t color = settings::getLedColor();
    led::setColor((color >> 16) & 0xFF, (color >> 8) & 0xFF, color & 0xFF);
  }
  req->send(200, "text/plain", "OK (reboot to apply hidden AP)");
}

static void handleGetSettings(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  String json = "{";
  json += "\"ssid\":\"" + settings::getSSID() + "\",";
  json += "\"password\":\"" + settings::getPassword() + "\",";
  json += "\"channel\":" + String(settings::getChannel()) + ",";
  json += "\"autorun_script\":\"" + settings::getAutorun() + "\",";
  json += "\"stealth\":" + String(settings::getStealthMode() ? "true" : "false") + ",";
  json += "\"hidden_ap\":" + String(settings::getHiddenAp() ? "true" : "false") + ",";
  json += "\"disable_led\":" + String(settings::getDisableLed() ? "true" : "false") + ",";
  json += "\"led_brightness\":" + String(settings::getLedBrightness()) + ",";
  json += "\"wifi_power\":\"" + settings::getWifiPowerLevel() + "\",";
  json += "\"wifi_enabled\":" + String(settings::getWifiEnabled() ? "true" : "false") + ",";
  json += "\"ble_enabled\":" + String(settings::getBleEnabled() ? "true" : "false") + ",";
  json += "\"ble_name\":\"" + jsonEsc(settings::getBleName()) + "\",";
  json += "\"ble_swift_pair\":" + String(settings::getBleSwiftPair() ? "true" : "false") + ",";
  json += "\"ble_appearance\":\"" + jsonEsc(settings::getBleAppearance()) + "\",";
  json += "\"ble_power\":\"" + jsonEsc(settings::getBlePower()) + "\",";
  json += "\"led_color\":\"" + settings::getLedColorHex() + "\",";
  json += "\"web_password\":\"" + settings::getWebPassword() + "\",";
  json += "\"autorun_delay_min\":" + String(settings::getAutorunDelayMin()) + ",";
  json += "\"autorun_delay_max\":" + String(settings::getAutorunDelayMax());
  json += "}";
  req->send(200, "application/json", json);
}

static void onUpload(AsyncWebServerRequest *request, String filename, size_t index,
                     uint8_t *data, size_t len, bool final) {
  if (!index) {
    if (!checkAuth(request)) {
      uploadRejected = true;
      request->send(401, "text/plain", "Unauthorized");
      return;
    }
    uploadRejected = false;
    if (!isSafeScriptName(filename)) {
      uploadRejected = true;
      request->send(400, "text/plain", "Invalid script name");
      return;
    }
    storage::Ref ref;
    if (wantsSdStorage(request)) {
      if (!storage::parseRef("sd:" + scriptBaseName(filename), ref)) {
        uploadRejected = true;
        request->send(400, "text/plain", "SD not available");
        return;
      }
#if SD_ENABLED
      uploadFile = SD.open(ref.path, FILE_WRITE);
#else
      uploadRejected = true;
      request->send(400, "text/plain", "SD disabled");
      return;
#endif
    } else {
      uploadFile = SPIFFS.open("/" + scriptBaseName(filename), FILE_WRITE);
    }
    if (!uploadFile) {
      uploadRejected = true;
      request->send(500, "text/plain", "Open failed");
      return;
    }
  }

  if (!uploadRejected && uploadFile) {
    uploadFile.write(data, len);
  }

  if (final) {
    if (uploadFile) uploadFile.close();
    if (!uploadRejected) {
      request->send(200, "text/plain", "Uploaded");
    }
  }
}

static void onFirmwareUpload(AsyncWebServerRequest *request, String filename, size_t index,
                             uint8_t *data, size_t len, bool final) {
  (void)filename;
  if (!index) {
    fwUpdateOk = false;
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) {
      request->send(500, "text/plain", "Update begin failed");
      return;
    }
  }

  if (Update.write(data, len) != len) {
    Update.abort();
    request->send(500, "text/plain", "Update write failed");
    return;
  }

  if (final) {
    fwUpdateOk = Update.end(true);
  }
}

static void handleStatus(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  String json = "{";
  json += "\"running\":";
  json += duckscript::running() ? "true" : "false";
  json += ",\"autorunEnabled\":";
  json += settings::autorunEnabled() ? "true" : "false";
  json += ",\"autorunScript\":\"";
  json += settings::getAutorun();
  json += "\",\"ssid\":\"";
  json += settings::getSSID();
  json += "\",\"channel\":";
  json += String(settings::getChannel());
  json += ",\"sdReady\":";
  json += storage::sdReady() ? "true" : "false";
  json += ",\"script\":\"";
  json += duckscript::runningScript();
  json += "\",\"line\":";
  json += String(duckscript::currentLine());
  json += ",\"lastError\":\"";
  json += duckscript::lastError();
  json += "\",\"hid\":";
  json += attackmode::hidEnabled() ? "true" : "false";
  json += ",\"storage\":";
  json += attackmode::storageEnabled() ? "true" : "false";
  json += ",\"temp\":";
  json += String(thermal::getTemp(), 1);
  json += ",\"throttled\":";
  json += thermal::isThrottled() ? "true" : "false";
  json += ",\"usbMode\":\"";
  json += settings::getUsbMode();
  json += "\",\"mouseAvailable\":";
  json += hid_backend::mouseAvailable() ? "true" : "false";
  json += ",\"bleEnabled\":";
  json += ble_hid::enabled() ? "true" : "false";
  json += ",\"bleConnected\":";
  json += ble_hid::connected() ? "true" : "false";
  json += ",\"bleState\":\"";
  json += ble_hid::stateString();
  json += "\",\"bleName\":\"";
  json += jsonEsc(settings::getBleName());
  json += "\",\"bleSwiftPair\":";
  json += settings::getBleSwiftPair() ? "true" : "false";
  json += ",\"usbMounted\":";
  json += hid_backend::usbMounted() ? "true" : "false";
  json += ",\"usbConnected\":";
  json += hid_backend::usbConnected() ? "true" : "false";
  json += "}";
  req->send(200, "application/json", json);
}

static void handleSetUsbMode(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  String mode;
  if (req->hasParam("mode", true)) mode = req->getParam("mode", true)->value();
  else if (req->hasParam("mode")) mode = req->getParam("mode")->value();
  mode.toUpperCase();
  mode.trim();
  if (mode == "BOOT" || mode == "NORMAL") {
    settings::setUsbMode(mode);
    settings::save();
    req->send(200, "text/plain", "USB Mode set to " + mode + ". Descriptors fixed at enumeration: device is rebooting now...");
    xTaskCreate([](void *) {
      vTaskDelay(pdMS_TO_TICKS(800));
      ESP.restart();
    }, "reboot", 2048, NULL, 1, NULL);
    return;
  }
  req->send(400, "text/plain", "Invalid mode. Use BOOT or NORMAL.");
}

static void handleSetLed(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  if (req->hasParam("brightness", true)) {
    int b = req->getParam("brightness", true)->value().toInt();
    settings::setLedBrightness(constrain(b, 0, 255));
    led::setBrightness(settings::getLedBrightness());
  }
  if (req->hasParam("color", true)) {
    settings::setLedColorHex(req->getParam("color", true)->value());
  }
  settings::save();
  if (settings::getDisableLed()) {
    led::setColor(0, 0, 0);
  } else if (!duckscript::running()) {
    uint32_t color = settings::getLedColor();
    led::setColor((color >> 16) & 0xFF, (color >> 8) & 0xFF, color & 0xFF);
  }
  req->send(200, "text/plain", "OK");
}

static bool loadScriptBody(const String &filename, String &body, String &err, int &httpCode) {
  String name = filename;
  name.trim();
  if (!name.length()) {
    err = "Empty name";
    httpCode = 400;
    return false;
  }
  if (!isSafeScriptName(name)) {
    err = "Invalid script name";
    httpCode = 400;
    return false;
  }
  storage::Ref ref;
  if (storage::resolveScriptForLoad(name, ref)) {
    body = storage::readFile(ref);
    httpCode = 200;
    return true;
  }
  if (script_library::readFirmware(name, body)) {
    httpCode = 200;
    return true;
  }
  err = "Not found: " + name;
  httpCode = 404;
  return false;
}

static void handleGetScript(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  if (!req->hasParam("s")) {
    req->send(400, "text/plain", "Missing parameter s");
    return;
  }
  String body, err;
  int code = 500;
  if (!loadScriptBody(req->getParam("s")->value(), body, err, code)) {
    req->send(code, "text/plain", err);
    return;
  }
  req->send(200, "text/plain", body);
}

static void handleLoadScriptPost(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  if (!req->hasParam("name", true)) {
    req->send(400, "text/plain", "Missing name");
    return;
  }
  String body, err;
  int code = 500;
  if (!loadScriptBody(req->getParam("name", true)->value(), body, err, code)) {
    req->send(code, "text/plain", err);
    return;
  }
  req->send(200, "text/plain", body);
}

static void handleSaveScript(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  if (!req->hasParam("name", true) || !req->hasParam("content", true)) {
    req->send(400, "text/plain", "Missing name or content");
    return;
  }
  String filename = req->getParam("name", true)->value();
  filename.trim();
  if (!isSafeScriptName(filename)) {
    req->send(400, "text/plain", "Invalid script name");
    return;
  }
  storage::Ref ref;
  if (wantsSdStorage(req)) {
    String sdName = filename;
    if (!sdName.startsWith("sd:") && !sdName.startsWith("SD:")) {
      sdName = "sd:" + scriptBaseName(filename);
    }
    if (!parseScriptParam(sdName, ref)) {
      req->send(400, "text/plain", "SD not available");
      return;
    }
  } else {
    if (!parseScriptParam(filename, ref)) {
      req->send(400, "text/plain", "Invalid name");
      return;
    }
  }
  String content = req->getParam("content", true)->value();
  if (!storage::writeFile(ref, content)) {
    req->send(500, "text/plain", "Write failed");
    return;
  }
  req->send(200, "text/plain", "Saved to " + ref.display);
}

static uint8_t parseMouseBtnParam(String b) {
  b.trim();
  b.toLowerCase();
  if (b == "right" || b == "r" || b == "2") return hid_backend::MOUSE_BTN_RIGHT;
  if (b == "middle" || b == "m" || b == "4") return hid_backend::MOUSE_BTN_MIDDLE;
  if (b == "all") {
    return hid_backend::MOUSE_BTN_LEFT | hid_backend::MOUSE_BTN_RIGHT | hid_backend::MOUSE_BTN_MIDDLE;
  }
  return hid_backend::MOUSE_BTN_LEFT;
}

static bool applyMouseOp(const String &actIn, int16_t a1, int16_t a2, int8_t wheel, const String &btnStr) {
  if (!attackmode::hidEnabled() || !hid_backend::mouseAvailable()) return false;
  String act = actIn;
  act.trim();
  act.toLowerCase();
  if (act == "" || act == "move") {
    hid_backend::mouseMove(a1, a2, wheel, 0);
    return true;
  }
  if (act == "abs" || act == "goto") {
    hid_backend::mouseMoveAbs(a1, a2, wheel, 0);
    return true;
  }
  if (act == "scroll") {
    hid_backend::mouseMove(0, 0, wheel ? wheel : static_cast<int8_t>(constrain(a1, -127, 127)), 0);
    return true;
  }
  if (act == "click") {
    hid_backend::mouseClick(parseMouseBtnParam(btnStr));
    return true;
  }
  if (act == "dblclick") {
    hid_backend::mouseClick(hid_backend::MOUSE_BTN_LEFT);
    delay(60);
    hid_backend::mouseClick(hid_backend::MOUSE_BTN_LEFT);
    return true;
  }
  if (act == "press") {
    hid_backend::mousePress(parseMouseBtnParam(btnStr));
    return true;
  }
  if (act == "release") {
    if (!btnStr.length() || btnStr == "all") hid_backend::mouseReleaseAll();
    else hid_backend::mouseRelease(parseMouseBtnParam(btnStr));
    return true;
  }
  return false;
}

static String getParamAny(AsyncWebServerRequest *req, const char *name) {
  if (req->hasParam(name, true)) return req->getParam(name, true)->value();
  if (req->hasParam(name)) return req->getParam(name)->value();
  return "";
}

static void handleMouse(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  if (!hid_backend::mouseAvailable()) {
    req->send(409, "text/plain", "Mouse requires NORMAL USB mode or BLE connected");
    return;
  }
  String act = getParamAny(req, "act");
  String btn = getParamAny(req, "btn");
  int16_t a1 = static_cast<int16_t>((act == "abs" || act == "goto")
                                        ? getParamAny(req, "x").toInt()
                                        : getParamAny(req, "dx").toInt());
  int16_t a2 = static_cast<int16_t>((act == "abs" || act == "goto")
                                        ? getParamAny(req, "y").toInt()
                                        : getParamAny(req, "dy").toInt());
  int8_t wheel = static_cast<int8_t>(constrain(getParamAny(req, "wheel").toInt(), -127L, 127L));
  if (!applyMouseOp(act, a1, a2, wheel, btn)) {
    req->send(400, "text/plain", "Invalid mouse action");
    return;
  }
  req->send(200, "text/plain", "OK");
}

static void handleBle(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  String act = getParamAny(req, "act");
  act.trim();
  act.toLowerCase();
  if (act == "on" || act == "1") {
    ble_hid::setEnabled(true);
    req->send(200, "text/plain", "BLE HID enabled (" + settings::getBleName() + ")");
    return;
  }
  if (act == "off" || act == "0") {
    ble_hid::setEnabled(false);
    req->send(200, "text/plain", "BLE HID disabled");
    return;
  }
  if (act == "clear") {
    bool ok = ble_hid::clearBonds();
    req->send(ok ? 200 : 500, "text/plain", ok ? "BLE pairings cleared" : "BLE clear failed");
    return;
  }
  if (act == "rename") {
    String name = getParamAny(req, "name");
    name.trim();
    if (!name.length() || name.length() > 24) {
      req->send(400, "text/plain", "Invalid BLE name (1-24 chars)");
      return;
    }
    settings::setBleName(name);
    settings::save();
    ble_hid::reconfigure();
    req->send(200, "text/plain", "BLE name updated to " + settings::getBleName());
    return;
  }
  if (act == "disconnect") {
    String hStr = getParamAny(req, "handle");
    hStr.trim();
    if (!hStr.length()) {
      req->send(400, "text/plain", "Missing handle");
      return;
    }
    uint16_t handle = static_cast<uint16_t>(hStr.toInt());
    bool ok = ble_hid::disconnectPeer(handle);
    req->send(ok ? 200 : 404, "text/plain", ok ? "Peer disconnected" : "Disconnect failed");
    return;
  }
  if (act == "unpair") {
    String addr = getParamAny(req, "addr");
    addr.trim();
    if (!addr.length()) {
      req->send(400, "text/plain", "Missing addr");
      return;
    }
    bool ok = ble_hid::unpairAddress(addr);
    req->send(ok ? 200 : 404, "text/plain", ok ? ("Unpaired " + addr) : ("Failed to unpair " + addr));
    return;
  }
  req->send(400, "text/plain", "Invalid BLE action");
}

static void handleGetDevices(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  String usbMode = settings::getUsbMode();
  String usbIfaces = (usbMode == "BOOT")
                         ? "HID Boot Keyboard (1 interface)"
                         : (attackmode::storageEnabled() ? "HID Composite + USB Storage" : "HID Composite (Keyboard + Mouse)");
  String json = "{";
  json += "\"usb\":{";
  json += "\"mode\":\"" + jsonEsc(usbMode) + "\",";
  json += "\"connected\":" + String(hid_backend::usbConnected() ? "true" : "false") + ",";
  json += "\"mounted\":" + String(hid_backend::usbMounted() ? "true" : "false") + ",";
  json += "\"suspended\":" + String(hid_backend::usbSuspended() ? "true" : "false") + ",";
  json += "\"hidReady\":" + String(hid_backend::usbReady() ? "true" : "false") + ",";
  json += "\"mouseAvailable\":" + String(hid_backend::mouseAvailable() ? "true" : "false") + ",";
  json += "\"storageActive\":" + String(attackmode::storageEnabled() ? "true" : "false") + ",";
  json += "\"vidPid\":\"303A:1001\",";
  json += "\"interfaces\":\"" + usbIfaces + "\"";
  json += "},";
  json += "\"ble\":{";
  json += "\"enabled\":" + String(ble_hid::enabled() ? "true" : "false") + ",";
  json += "\"initialized\":" + String(ble_hid::initialized() ? "true" : "false") + ",";
  json += "\"connected\":" + String(ble_hid::connected() ? "true" : "false") + ",";
  json += "\"connectedCount\":" + String(ble_hid::connectedCount()) + ",";
  json += "\"state\":\"" + jsonEsc(ble_hid::stateString()) + "\",";
  json += "\"name\":\"" + jsonEsc(settings::getBleName()) + "\",";
  json += "\"swiftPair\":" + String(settings::getBleSwiftPair() ? "true" : "false") + ",";
  json += "\"appearance\":\"" + jsonEsc(settings::getBleAppearance()) + "\",";
  json += "\"power\":\"" + jsonEsc(settings::getBlePower()) + "\",";
  json += "\"peers\":" + ble_hid::peersJson() + ",";
  json += "\"bonded\":" + ble_hid::bondedJson();
  json += "}";
  json += "}";
  req->send(200, "application/json", json);
}

static void handleSendLine(AsyncWebServerRequest *req) {
  if (!checkAuth(req)) { sendAuthRequired(req); return; }
  if (!req->hasParam("line", true)) {
    req->send(400, "text/plain", "Missing line");
    return;
  }
  String line = req->getParam("line", true)->value();
  if (!line.length()) {
    req->send(400, "text/plain", "Empty line");
    return;
  }
  if (!com::executeNow(line)) {
    req->send(400, "text/plain", "Command parse failed");
    return;
  }
  req->send(200, "text/plain", "OK");
}

static void wsOut(const char *s) {
  if (activeWsClient) activeWsClient->text(s);
}

static void onWsEvent(AsyncWebSocket *serverPtr, AsyncWebSocketClient *client,
                      AwsEventType type, void *arg, uint8_t *data, size_t len) {
  (void)serverPtr;
  if (type != WS_EVT_DATA) return;
  AwsFrameInfo *info = reinterpret_cast<AwsFrameInfo *>(arg);
  if (!info || info->opcode != WS_TEXT || !info->final || info->index != 0) return;
  String cmd;
  cmd.reserve(len + 1);
  for (size_t i = 0; i < len; ++i) cmd += static_cast<char>(data[i]);
  if (cmd.startsWith("@M ")) {
    if (settings::getWebPassword().length()) return;
    String rest = cmd.substring(3);
    rest.trim();
    int sp1 = rest.indexOf(' ');
    String act = (sp1 < 0) ? rest : rest.substring(0, sp1);
    String args = (sp1 < 0) ? String("") : rest.substring(sp1 + 1);
    args.trim();
    int sp2 = args.indexOf(' ');
    String t1 = (sp2 < 0) ? args : args.substring(0, sp2);
    String t2 = (sp2 < 0) ? String("") : args.substring(sp2 + 1);
    t2.trim();
    int8_t wheel = act.equalsIgnoreCase("scroll") ? static_cast<int8_t>(constrain(t1.toInt(), -127L, 127L)) : 0;
    applyMouseOp(act, static_cast<int16_t>(t1.toInt()), static_cast<int16_t>(t2.toInt()),
                 wheel, t1);
    return;
  }
  activeWsClient = client;
  cli::parse(cmd.c_str(), wsOut, true);
  activeWsClient = nullptr;
}

static void handleStatic(AsyncWebServerRequest *req) {
  String path = req->url();

  // Captive portal detection probes (Android, iOS, Windows)
  if (path == "/generate_204" || path == "/gen_204" ||
      path == "/hotspot-detect.html" || path == "/canonical.html" ||
      path == "/connecttest.txt" || path == "/ncsi.txt" ||
      path == "/success.txt" || path == "/mobile/status.php") {
    req->redirect("http://192.168.4.1/");
    return;
  }

  // Redirect foreign host queries to local AP IP
  String host = req->host();
  int colon = host.indexOf(':');
  if (colon >= 0) host = host.substring(0, colon);
  if (host != "192.168.4.1" && host != "evilduck.local" && !SPIFFS.exists(path)) {
    req->redirect("http://192.168.4.1/");
    return;
  }

  if (path == "/" || path == "/index.html" || path == "/index.htm") {
    req->send_P(200, "text/html", INDEX_HTML);
    return;
  }
  if (path == "/settings.html") {
    req->send_P(200, "text/html", SETTINGS_HTML);
    return;
  }
  if (path == "/terminal.html") {
    req->send_P(200, "text/html", TERMINAL_HTML);
    return;
  }
  if (path == "/devices.html") {
    req->send_P(200, "text/html", DEVICES_HTML);
    return;
  }
  if (path == "/error404.html") {
    req->send_P(404, "text/html", ERROR404_HTML);
    return;
  }
  if (path == "/style.css") {
    req->send_P(200, "text/css", STYLE_CSS);
    return;
  }
  if (path == "/index.js") {
    req->send_P(200, "application/javascript", INDEX_JS);
    return;
  }
  if (path == "/script.js") {
    req->send_P(200, "application/javascript", INDEX_JS);
    return;
  }
  if (path == "/settings.js") {
    req->send_P(200, "application/javascript", SETTINGS_JS);
    return;
  }
  if (path == "/terminal.js") {
    req->send_P(200, "application/javascript", TERMINAL_JS);
    return;
  }
  if (path == "/devices.js") {
    req->send_P(200, "application/javascript", DEVICES_JS);
    return;
  }
  if (SPIFFS.exists(path)) {
    req->send(SPIFFS, path, getContentType(path));
  } else {
    req->send_P(404, "text/html", ERROR404_HTML);
  }
}

namespace webserver {

void begin() {
  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
  int hidden = settings::getHiddenAp() ? 1 : 0;
  WiFi.softAP(settings::getSSID().c_str(),
              settings::getPassword().c_str(),
              settings::getChannel(),
              hidden,
              4);
  WiFi.setTxPower((wifi_power_t)settings::getWifiPower());

  dnsServer.start(53, "*", IPAddress(192, 168, 4, 1));
  debug::info("AP SSID: " + settings::getSSID());
  debug::info("AP IP: " + WiFi.softAPIP().toString());
  debug::info("Captive Portal DNS started");

  server.on("/list", HTTP_GET, handleListScripts);
  server.on("/library", HTTP_GET, handleLibrary);
  server.on("/exec/log", HTTP_GET, handleExecLog);
  server.on("/storage", HTTP_GET, handleStorageInfo);
  server.on("/script", HTTP_GET, handleGetScript);
  server.on("/script/load", HTTP_POST, handleLoadScriptPost);
  server.on("/script", HTTP_POST, handleSaveScript);
  server.on("/delete", HTTP_GET, handleDeleteScript);
  server.on("/run", HTTP_GET, handleRunScript);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/usbmode", HTTP_ANY, handleSetUsbMode);
  server.on("/led", HTTP_POST, handleSetLed);
  server.on("/settings", HTTP_GET, handleGetSettings);
  server.on("/settings", HTTP_POST, handleSaveSettings);
  server.on("/send", HTTP_POST, handleSendLine);
  server.on("/mouse", HTTP_POST, handleMouse);
  server.on("/ble", HTTP_POST, handleBle);
  server.on("/devices", HTTP_GET, handleGetDevices);
  server.on("/upload", HTTP_POST,
            [](AsyncWebServerRequest *request) { /* handled in onUpload */ },
            onUpload);
  server.on("/update", HTTP_POST,
            [](AsyncWebServerRequest *request) {
              if (fwUpdateOk) {
                request->send(200, "text/plain", "OK");
                delay(100);
                ESP.restart();
              } else {
                request->send(500, "text/plain", "FAIL");
              }
            },
            onFirmwareUpload);

  ws.onEvent(onWsEvent);
  server.addHandler(&ws);
  server.onNotFound(handleStatic);

  server.begin();
  debug::info("Webserver started");
}

}
