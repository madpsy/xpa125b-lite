#include "web.h"

#include <ArduinoJson.h>
#include <ESPAsyncWebServer.h>
#include <AsyncJson.h>
#include <Updater.h>

#include "app.h"
#include "settings.h"
#include "web_index.h"

namespace web {
namespace {

AsyncWebServer server(80);
AsyncWebSocket ws("/ws");
String last_state;
uint32_t last_push_ms = 0;
constexpr uint32_t PUSH_MS = 200;     // the state, while it changes
constexpr uint32_t PUSH_SOON_MS = 50;  // the state after an event (no faster, however fast the keying)
constexpr uint32_t UPDATE_STALL_MS = 20000;
bool push_soon = false;
AsyncWebServerRequest *update_owner = nullptr;  // the upload writing the update (compared, never dereferenced)
uint32_t update_last_ms = 0;
String update_refused;
String update_error;

// Changes need the admin password when one is set (HTTP basic auth, user "admin").
bool allowed(AsyncWebServerRequest *req) {
  const String &pw = settings::cur.admin_password;
  if (pw.length() == 0 || req->authenticate("admin", pw.c_str())) return true;
  req->requestAuthentication(AsyncAuthType::AUTH_BASIC, "xpa125b");
  return false;
}

void sendJson(AsyncWebServerRequest *req, int code, const JsonDocument &doc) {
  String out;
  serializeJson(doc, out);
  AsyncWebServerResponse *r = req->beginResponse(code, "application/json", out);
  r->addHeader("Cache-Control", "no-store");
  req->send(r);
}

void sendError(AsyncWebServerRequest *req, int code, const String &msg) {
  JsonDocument doc;
  doc["error"] = msg;
  sendJson(req, code, doc);
}

void sendOk(AsyncWebServerRequest *req) {
  JsonDocument doc;
  doc["ok"] = true;
  sendJson(req, 200, doc);
}

String stateMessage() {
  JsonDocument doc;
  doc["type"] = "state";
  app::statusJson(doc["state"].to<JsonObject>());
  String out;
  serializeJson(doc, out);
  return out;
}

void onWs(AsyncWebSocket *, AsyncWebSocketClient *client, AwsEventType type, void *, uint8_t *, size_t) {
  if (type != WS_EVT_CONNECT) return;
  JsonDocument doc;
  doc["type"] = "hello";
  app::statusJson(doc["state"].to<JsonObject>());
  app::historyJson(doc["history"].to<JsonArray>());
  String out;
  serializeJson(doc, out);
  client->text(out);
}

void control(AsyncWebServerRequest *req, JsonVariant &json) {
  if (!allowed(req)) return;
  JsonObjectConst in = json.as<JsonObjectConst>();
  String err;
  if (!in["mode"].isNull()) {
    Mode m;
    if (!parseMode(in["mode"].as<const char *>(), m)) return sendError(req, 400, "unknown mode");
    if (!app::setMode(m, err)) return sendError(req, 400, err);
  }
  if (in["hybrid"].is<bool>() && !app::setHybrid(in["hybrid"].as<bool>(), err)) return sendError(req, 400, err);
  if (in["manual_band"].is<int>() && !app::setManualBand(in["manual_band"].as<int>(), err)) return sendError(req, 400, err);
  if (in["clear_lockout"] == true) app::clearLockout();
  if (in["reset_stats"] == true) app::resetStats();
  last_state = "";  // push the new state at once
  sendOk(req);
}

void putSettings(AsyncWebServerRequest *req, JsonVariant &json) {
  if (!allowed(req)) return;
  if (!json.is<JsonObject>()) return sendError(req, 400, "expected a JSON object");
  const Settings before = settings::cur;
  Settings next = before;
  String err;
  if (!settings::fromJson(json.as<JsonObjectConst>(), next, err)) return sendError(req, 400, err);
  settings::cur = next;
  if (!settings::save()) {
    settings::cur = before;
    return sendError(req, 500, "the settings could not be saved");
  }
  app::settingsChanged(before);
  JsonDocument doc;
  doc["ok"] = true;
  doc["restart"] = next.wifi_ssid != before.wifi_ssid || next.wifi_password != before.wifi_password ||
                   next.hostname != before.hostname;
  settings::toJson(doc["settings"].to<JsonObject>());
  last_state = "";
  sendJson(req, 200, doc);
}

bool uploadAllowed(AsyncWebServerRequest *req) {
  const String &pw = settings::cur.admin_password;
  return pw.length() == 0 || req->authenticate("admin", pw.c_str());
}

// The update ends (abandoned, failed): flash writing stops and keying is allowed again.
void abandonUpdate() {
  if (Update.isRunning()) Update.end(false);
  update_owner = nullptr;
  app::endUpdate();
}

void onUpload(AsyncWebServerRequest *req, const String &, size_t index, uint8_t *data, size_t len, bool final) {
  if (index == 0) {
    // Not allowed, another upload under way, or the amp keyed (not cut off mid-over): ignored (the done handler answers).
    if (!uploadAllowed(req) || update_owner != nullptr || Update.isRunning()) return;
    if (ptt::output()) {
      update_refused = "the amp is keyed: try again once it lets go";
      return;
    }
    update_owner = req;
    update_error = "";
    update_last_ms = millis();
    req->onDisconnect([req]() {
      if (update_owner == req) abandonUpdate();  // the uploader went away part way
    });
    app::beginUpdate();
    Update.runAsync(true);
    const uint32_t space = (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000;
    if (!Update.begin(space, U_FLASH)) update_error = Update.getErrorString();
  }
  if (req != update_owner || update_error.length()) return;
  update_last_ms = millis();
  if (len && Update.write(data, len) != len) update_error = Update.getErrorString();
  if (final && update_error.length() == 0 && !Update.end(true)) update_error = Update.getErrorString();
}

void onUploadDone(AsyncWebServerRequest *req) {
  if (!uploadAllowed(req)) {
    req->requestAuthentication(AsyncAuthType::AUTH_BASIC, "xpa125b");
    return;
  }
  if (req != update_owner) {
    const String why = update_refused.length() ? update_refused : String("another update is in progress, or no firmware was sent");
    update_refused = "";
    return sendError(req, 409, why);
  }
  if (update_error.length() || !Update.isFinished()) {
    const String err = update_error.length() ? update_error : String("the upload ended early");
    abandonUpdate();
    return sendError(req, 500, err);
  }
  update_owner = nullptr;
  JsonDocument doc;
  doc["ok"] = true;
  doc["restart"] = true;
  sendJson(req, 200, doc);
  app::restartSoon();
}

}  // namespace

void begin() {
  ws.onEvent(onWs);
  server.addHandler(&ws);

  server.on("/", HTTP_GET, [](AsyncWebServerRequest *req) {
    AsyncWebServerResponse *r = req->beginResponse(200, "text/html", INDEX_HTML_GZ, INDEX_HTML_GZ_LEN);
    r->addHeader("Content-Encoding", "gzip");
    r->addHeader("Cache-Control", "no-cache");
    req->send(r);
  });

  server.on("/api/state", HTTP_GET, [](AsyncWebServerRequest *req) {
    JsonDocument doc;
    app::statusJson(doc.to<JsonObject>());
    sendJson(req, 200, doc);
  });

  server.on("/api/history", HTTP_GET, [](AsyncWebServerRequest *req) {
    JsonDocument doc;
    app::historyJson(doc.to<JsonArray>());
    sendJson(req, 200, doc);
  });

  server.on("/api/settings", HTTP_GET, [](AsyncWebServerRequest *req) {
    if (!allowed(req)) return;
    JsonDocument doc;
    settings::toJson(doc.to<JsonObject>());
    sendJson(req, 200, doc);
  });

  // A backup: the settings as a file (without the passwords; a restore keeps the ones the board has).
  server.on("/api/backup", HTTP_GET, [](AsyncWebServerRequest *req) {
    if (!allowed(req)) return;
    JsonDocument doc;
    settings::toJson(doc.to<JsonObject>());
    doc.remove("wifi_password_set");
    doc.remove("admin_password_set");
    String out;
    serializeJsonPretty(doc, out);
    AsyncWebServerResponse *r = req->beginResponse(200, "application/json", out);
    r->addHeader("Content-Disposition", "attachment; filename=\"xpa125b-settings.json\"");
    req->send(r);
  });

  AsyncCallbackJsonWebHandler *settings_h = new AsyncCallbackJsonWebHandler("/api/settings", putSettings);
  settings_h->setMethod(HTTP_POST);
  server.addHandler(settings_h);

  AsyncCallbackJsonWebHandler *control_h = new AsyncCallbackJsonWebHandler("/api/control", control);
  control_h->setMethod(HTTP_POST);
  server.addHandler(control_h);

  server.on("/api/reboot", HTTP_POST, [](AsyncWebServerRequest *req) {
    if (!allowed(req)) return;
    sendOk(req);
    app::restartSoon();
  });

  server.on("/api/factory-reset", HTTP_POST, [](AsyncWebServerRequest *req) {
    if (!allowed(req)) return;
    settings::erase();
    sendOk(req);
    app::restartSoon();
  });

  server.on("/api/update", HTTP_POST, onUploadDone, onUpload);

  server.onNotFound([](AsyncWebServerRequest *req) { sendError(req, 404, "not found"); });
  server.begin();
}

void loop() {
  ws.cleanupClients();
  const uint32_t now = millis();
  // An upload abandoned part way (the browser closed, the network dropped): the update is abandoned too, and keying
  // allowed again.
  if (update_owner && now - update_last_ms > UPDATE_STALL_MS) abandonUpdate();
  if (ws.count() == 0 || now - last_push_ms < (push_soon ? PUSH_SOON_MS : PUSH_MS)) return;
  last_push_ms = now;
  push_soon = false;
  if (!ws.availableForWriteAll()) return;
  String msg = stateMessage();
  if (msg != last_state) {
    ws.textAll(msg);
    last_state = msg;
  }
}

void event(const ptt::Event &e) {
  // (pages that can't keep up miss events rather than filling the memory; the history has them)
  if (ws.count() == 0 || !ws.availableForWriteAll()) return;
  JsonDocument doc;
  doc["type"] = "event";
  app::eventJson(e, doc["event"].to<JsonObject>());
  String out;
  serializeJson(doc, out);
  ws.textAll(out);
  last_state = "";  // the state (keyed, statistics) follows soon
  push_soon = true;
}

}  // namespace web
