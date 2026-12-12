#pragma once
// Minimal LG webOS TV client over wss://<tv>:3001 (SSAP). Only what the limiter needs:
// register/pair, foreground app + media state subscriptions, toast, EXIT button, launch Home.
#include <Arduino.h>
#include <WebSocketsClient.h>
#include <functional>
#include <vector>

struct AppInfo { String id, title; };

class WebosTv {
 public:
  enum class State { Idle, Connecting, Pairing, Ready };

  void begin(const char* ip, const char* clientKey, std::function<void(const String&)> onKey);
  void setIp(const char* ip);
  void loop();

  bool ready() const { return state_ == State::Ready; }
  State state() const { return state_; }
  const char* stateName() const;
  const String& app() const { return app_; }
  const String& playState() const { return play_; }
  const String& error() const { return error_; }
  const std::vector<AppInfo>& apps() const { return apps_; }
  String titleOf(const String& id) const;   // friendly name from the TV's app list, else the id
  String appTitle() const { return titleOf(app_); }

  void toast(const String& text);
  bool pressExit();          // false if the input socket is not connected
  void launchHome();
  void powerOff();           // ssap://system/turnOff; the TV goes to standby and the socket closes

 private:
  void onMain(WStype_t type, uint8_t* payload, size_t len);
  void handle(const String& json);
  void sendRegister(bool signedManifest);
  void sendSubscriptions();
  void openPointer(const String& socketPath);
  void parseApps(const String& json);
  void send(String s) { ws_.sendTXT(s); }  // library takes a non-const String&

  WebSocketsClient ws_, ptr_;
  State state_ = State::Idle;
  String ip_, key_, app_, play_, error_;
  std::vector<AppInfo> apps_;
  bool triedSigned_ = false, ptrOpen_ = false;
  std::function<void(const String&)> onKey_;
};
