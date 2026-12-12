#include "webos_tv.h"
#include <ArduinoJson.h>
#include "event_log.h"
#include "webos_manifest.h"

static const uint16_t kPort = 3001;  // this TV only accepts TLS; ws://:3000 is reset

const char* WebosTv::stateName() const {
  switch (state_) {
    case State::Idle: return "disconnected";
    case State::Connecting: return "connecting";
    case State::Pairing: return "waiting for pairing";
    default: return "connected";
  }
}

void WebosTv::begin(const char* ip, const char* clientKey, std::function<void(const String&)> onKey) {
  ip_ = ip;
  key_ = clientKey;
  onKey_ = onKey;
  ws_.onEvent([this](WStype_t t, uint8_t* p, size_t n) { onMain(t, p, n); });
  ws_.setReconnectInterval(5000);
  ws_.enableHeartbeat(10000, 3000, 2);
  ptr_.setReconnectInterval(5000);
  ptr_.onEvent([this](WStype_t t, uint8_t*, size_t) {
    if (t == WStype_CONNECTED) ptrOpen_ = true;
    if (t == WStype_DISCONNECTED) ptrOpen_ = false;
  });
  if (ip_.length()) {
    state_ = State::Connecting;
    ws_.beginSSL(ip_.c_str(), kPort, "/");  // no CA given: the TV's self-signed certificate is accepted
  }                                          // empty IP: stay idle until the scan finds one (setIp)
}

void WebosTv::setIp(const char* ip) {
  if (ip_ == ip) return;
  ip_ = ip;
  ws_.disconnect();
  ptr_.disconnect();
  ptrOpen_ = false;
  state_ = ip_.length() ? State::Connecting : State::Idle;
  app_ = play_ = "";
  if (ip_.length()) ws_.beginSSL(ip_.c_str(), kPort, "/");
}

void WebosTv::loop() {
  ws_.loop();
  if (state_ == State::Ready) ptr_.loop();
}

void WebosTv::onMain(WStype_t type, uint8_t* payload, size_t len) {
  switch (type) {
    case WStype_CONNECTED:
      evlog::add("TV socket open, registering");
      triedSigned_ = true;
      sendRegister(true);
      break;
    case WStype_DISCONNECTED:
      if (state_ != State::Idle) evlog::add("TV connection lost");
      state_ = State::Connecting;
      app_ = play_ = "";
      ptr_.disconnect();
      ptrOpen_ = false;
      break;
    case WStype_TEXT:
      handle(String((const char*)payload).substring(0, len));
      break;
    default:
      break;
  }
}

void WebosTv::sendRegister(bool signedManifest) {
  JsonDocument doc;
  deserializeJson(doc, signedManifest ? kManifestSigned : kManifestUnsigned);
  if (key_.length()) doc["client-key"] = key_;
  JsonDocument msg;
  msg["type"] = "register";
  msg["id"] = "register_0";
  msg["payload"] = doc;
  String out;
  serializeJson(msg, out);
  send(out);
}

void WebosTv::sendSubscriptions() {
  send(R"({"type":"subscribe","id":"app","uri":"ssap://com.webos.applicationManager/getForegroundAppInfo"})");
  send(R"({"type":"subscribe","id":"media","uri":"ssap://com.webos.media/getForegroundAppInfo"})");
  send(R"({"type":"request","id":"ptr","uri":"ssap://com.webos.service.networkinput/getPointerInputSocket"})");
  send(R"({"type":"request","id":"apps","uri":"ssap://com.webos.applicationManager/listLaunchPoints"})");
}

bool WebosTv::isTracked(const char* csv) const {
  if (!ready() || !app_.length()) return false;
  String list = String(",") + csv + ",";
  list.replace(" ", "");
  return list.indexOf(String(",") + app_ + ",") >= 0;
}

String WebosTv::appTitle() const {
  for (const auto& a : apps_) if (a.id == app_) return a.title;
  return app_;
}

void WebosTv::parseApps(const String& json) {
  JsonDocument filter;  // keep only id + title of each launch point: the full list carries icon data
  filter["payload"]["launchPoints"][0]["id"] = true;
  filter["payload"]["launchPoints"][0]["title"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, json, DeserializationOption::Filter(filter))) {
    evlog::add("App list could not be read");
    return;
  }
  std::vector<AppInfo> list;
  for (JsonObject o : doc["payload"]["launchPoints"].as<JsonArray>()) {
    String id = o["id"] | "";
    if (!id.length()) continue;
    bool dup = false;
    for (auto& a : list) dup |= a.id == id;
    if (!dup) list.push_back({id, String(o["title"] | id.c_str())});
  }
  apps_.swap(list);
  evlog::add(String("Loaded ") + (int)apps_.size() + " apps from the TV");
}

void WebosTv::handle(const String& json) {
  if (json.indexOf("\"id\":\"apps\"") >= 0 && json.indexOf("\"id\":\"apps\"") < 60) {  // large: filtered parse
    parseApps(json);
    return;
  }
  JsonDocument doc;
  if (deserializeJson(doc, json)) return;
  const String type = doc["type"] | "";
  const String id = doc["id"] | "";
  JsonObject payload = doc["payload"];

  if (id.startsWith("register")) {
    if (type == "response" && String(payload["pairingType"] | "") == "PROMPT") {
      state_ = State::Pairing;
      evlog::add("Pairing: press Yes on the TV");
    } else if (type == "registered") {
      String k = payload["client-key"] | "";
      if (k.length() && k != key_) {
        key_ = k;
        if (onKey_) onKey_(key_);
        evlog::add("Pairing OK, key saved");
      }
      state_ = State::Ready;
      error_ = "";
      evlog::add("TV connected");
      sendSubscriptions();
    } else if (type == "error") {
      if (triedSigned_) {  // newer firmware rejects the signed manifest: retry unsigned on the same socket
        triedSigned_ = false;
        sendRegister(false);
        return;
      }
      error_ = String("Pairing failed: ") + (doc["error"] | "?");
      evlog::add(error_);
      if (key_.length()) {  // stored key no longer valid: forget it so the next attempt prompts again
        key_ = "";
        if (onKey_) onKey_("");
      }
      ws_.disconnect();
    }
    return;
  }
  if (id == "app") {
    app_ = payload["appId"] | "";
  } else if (id == "media") {
    play_ = "";  // play state of the foreground app's media session, if any
    for (JsonObject m : payload["foregroundAppInfo"].as<JsonArray>()) {
      String a = m["appId"] | "";
      if (a.length() && a == app_) play_ = String(m["playState"] | "");
    }
  } else if (id == "ptr") {
    String path = payload["socketPath"] | "";
    if (path.length()) openPointer(path);
  }
}

void WebosTv::openPointer(const String& socketPath) {
  // "wss://<ip>:3001/resources/<id>/netinput_pointer.sock" -> path part
  int scheme = socketPath.indexOf("://");
  int slash = socketPath.indexOf('/', scheme < 0 ? 0 : scheme + 3);
  if (slash < 0) return;
  ptr_.beginSSL(ip_.c_str(), kPort, socketPath.substring(slash).c_str());
}

void WebosTv::toast(const String& text) {
  if (!ready()) return;
  JsonDocument d;
  d["type"] = "request";
  d["id"] = "toast";
  d["uri"] = "ssap://system.notifications/createToast";
  d["payload"]["message"] = text;
  String out;
  serializeJson(d, out);
  send(out);
}

bool WebosTv::pressExit() {
  if (!ready() || !ptrOpen_) return false;
  ptr_.sendTXT("type:button\nname:EXIT\n\n");
  return true;
}

void WebosTv::powerOff() {
  if (!ready()) return;
  send(R"({"type":"request","id":"off","uri":"ssap://system/turnOff"})");
}

void WebosTv::launchHome() {
  if (!ready()) return;
  send(R"({"type":"request","id":"home","uri":"ssap://system.launcher/launch","payload":{"id":"com.webos.app.home"}})");
}
