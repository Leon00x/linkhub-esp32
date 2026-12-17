#include "wifi.h"
#include "config/config.h"
#include "http/body_accumulator.h"
#include "http/json_response.h"
#include "../../logger/logger.h"
#include "wifi/wifi_manager.h"
#include <ArduinoJson.h>
#include <WiFi.h>

static const char* wifiModeLabel() {
  switch (WifiManager::mode()) {
    case WIFI_MODE_STA_CONNECTED: return "sta";
    case WIFI_MODE_AP_ACTIVE:     return "ap";
    case WIFI_MODE_RECONNECTING:  return "reconnecting";
    default:                      return "initializing";
  }
}

void wifiGetController(AsyncWebServerRequest* request) {
  JsonDocument doc;
  doc["ok"] = true;
  JsonArray arr = doc["wifiList"].to<JsonArray>();
  WifiEntry saved[MAX_WIFI_ENTRIES];
  const int savedCount = WifiManager::savedSnapshot(saved);
  for (int i = 0; i < savedCount; i++) {
    JsonObject entry = arr.add<JsonObject>();
    entry["ssid"]        = saved[i].ssid;
    entry["password"]    = "";  // 安全起见，不回显密码
    entry["hasPassword"] = saved[i].password.length() > 0;
  }
  doc["connected"]   = WiFi.isConnected();
  doc["currentSsid"] = WiFi.isConnected() ? WiFi.SSID() : "";
  doc["rssi"]        = WiFi.isConnected() ? WiFi.RSSI() : 0;
  doc["ip"]          = WifiManager::ip();
  doc["mode"]        = wifiModeLabel();
  String body;
  serializeJson(doc, body);
  request->send(200, "application/json", body);
}

void wifiTrialController(AsyncWebServerRequest* request) {
  JsonDocument doc;
  WifiManager::trialStatus(doc);
  String body;
  serializeJson(doc, body);
  request->send(200, "application/json", body);
}

void wifiScanController(AsyncWebServerRequest* request) {
  bool start = request->hasParam("start") &&
               request->getParam("start")->value() == "1";
  if (start) {
    WifiNearbyScanState state = WifiManager::nearbyScanState();
    if (state == WIFI_NEARBY_RUNNING || state == WIFI_NEARBY_STARTING) {
      request->send(202, "application/json",
                    "{\"ok\":true,\"state\":\"running\"}");
      return;
    }
    String error;
    if (!WifiManager::startNearbyScan(error)) {
      JsonResp::err(request, 503, error);
      return;
    }
    request->send(202, "application/json",
                  "{\"ok\":true,\"state\":\"running\"}");
    return;
  }

  WifiNearbyScanState state = WifiManager::nearbyScanState();
  if (state == WIFI_NEARBY_RUNNING || state == WIFI_NEARBY_STARTING) {
    request->send(200, "application/json",
                  "{\"ok\":true,\"state\":\"running\"}");
    return;
  }
  if (state == WIFI_NEARBY_DONE) {
    String body;
    String networks = WifiManager::nearbyScanNetworksJson();
    body.reserve(networks.length() + 72);
    body = "{\"ok\":true,\"state\":\"done\",\"networks\":";
    body += networks;
    body += ",\"count\":";
    body += String(WifiManager::nearbyScanCount());
    body += "}";
    request->send(200, "application/json", body);
    return;
  }
  if (state == WIFI_NEARBY_ERROR) {
    JsonDocument doc;
    doc["ok"] = true;
    doc["state"] = "error";
    doc["error"] = WifiManager::nearbyScanError();
    String body;
    serializeJson(doc, body);
    request->send(200, "application/json", body);
    return;
  }
  request->send(200, "application/json",
                "{\"ok\":true,\"state\":\"idle\",\"networks\":[],\"count\":0}");
}

void wifiPostController(AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index, size_t total) {
  const char* body = nullptr;
  if (!httpAccumulateBody(request, data, len, index, total, HTTP_JSON_BODY_MAX_BYTES, &body)) return;
  if (body == nullptr) return;

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);
  httpReleaseAccumulatedBody(request);
  if (err) {
    JsonResp::err(request, 400, "请求体不是有效 JSON");
    return;
  }
  wifiApplyConfiguration(request, doc);
}

void wifiApplyConfiguration(AsyncWebServerRequest* request, JsonDocument& doc) {
  if (!doc["wifiList"].is<JsonArray>()) {
    JsonResp::err(request, 400, "缺少wifiList数组");
    return;
  }

  JsonArray arr = doc["wifiList"].as<JsonArray>();
  if (arr.size() < 1) {
    JsonResp::err(request, 400, "请至少配置一条 WiFi");
    return;
  }
  if ((int)arr.size() > MAX_WIFI_ENTRIES) {
    JsonResp::err(request, 400, "wifiList超过最大限制（5条）");
    return;
  }

  // 按 SSID 匹配旧密码，避免列表顺序调整后把密码对应到错误网络。
  WifiEntry oldList[MAX_WIFI_ENTRIES];
  const int oldCount = WifiManager::savedSnapshot(oldList);

  WifiEntry nextList[MAX_WIFI_ENTRIES];
  int count = 0;
  int target = -1;
  const String verb = doc["action"] | String("");
  WifiTrialAction action;
  if (verb == "save") action = WifiTrialAction::SaveOnly;
  else if (verb == "verify") action = WifiTrialAction::VerifyOnly;
  else if (verb == "switch") action = WifiTrialAction::SwitchAndSave;
  else {
    JsonResp::err(request, 400, "请选择保存、验证或切换；不会默认切换网络");
    return;
  }
  const String requested = doc["targetSsid"] | String("");
  for (JsonVariant v : arr) {
    if (!v.is<JsonObject>()) {
      JsonResp::err(request, 400, "wifiList 中包含无效条目");
      return;
    }
    JsonObject entry = v.as<JsonObject>();
    String ssid = entry["ssid"] | String("");
    if (ssid.length() == 0) {
      JsonResp::err(request, 400, "WiFi SSID 不能为空");
      return;
    }
    if (ssid.length() > 32) {
      JsonResp::err(request, 400, "WiFi SSID 最长 32 字节");
      return;
    }
    for (int i = 0; i < count; i++) {
      if (nextList[i].ssid == ssid) {
        JsonResp::err(request, 400, "WiFi 列表中存在重复 SSID");
        return;
      }
    }

    String pw = entry["password"] | String("");
    bool openNetwork = entry["open"] | false;
    int oldIdx = -1;
    for (int i = 0; i < oldCount; i++) {
      if (oldList[i].ssid == ssid) {
        oldIdx = i;
        break;
      }
    }
    if (pw.length() == 0) {
      if (oldIdx >= 0) {
        pw = oldList[oldIdx].password;
      } else if (!openNetwork) {
        JsonResp::err(request, 400, "WiFi「" + ssid + "」需要填写密码");
        return;
      }
    }
    if (pw.length() > 64) {
      JsonResp::err(request, 400, "WiFi 密码最长 64 字节");
      return;
    }
    if (requested.length() && ssid == requested) target = count;
    else if (action == WifiTrialAction::SwitchAndSave &&
             (oldIdx < 0 || oldList[oldIdx].password != pw)) {
      JsonResp::err(request, 400, "请一次只修改并试连一个网络");
      return;
    }
    nextList[count].ssid = ssid;
    nextList[count].password = pw;
    count++;
  }

  if (action != WifiTrialAction::SaveOnly && target < 0) {
    JsonResp::err(request, 400, "待试连网络不在列表中");
    return;
  }
  String error;
  uint32_t id = 0;
  if (!WifiManager::startTrial(nextList, count, target, action, id, error)) {
    JsonResp::err(request, 409, error);
    return;
  }
  JsonDocument accepted;
  accepted["ok"] = true;
  accepted["trialId"] = id;
  accepted["state"] = "testing";
  String response;
  serializeJson(accepted, response);
  request->send(202, "application/json", response);
}
