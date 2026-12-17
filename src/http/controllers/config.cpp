#include "config.h"
#include "../http_server.h"
#include "config/config.h"
#include "config/push_snapshot.h"
#include "http/body_accumulator.h"
#include "http/json_response.h"
#include "../../logger/logger.h"
#include <AsyncJson.h>
#include <ArduinoJson.h>
#include <time.h>
#include <memory>
#include <new>

void configController(AsyncWebServerRequest* request) {
  AsyncJsonResponse* resp = new AsyncJsonResponse();
  JsonObject root = resp->getRoot();

  // Retain the complete, authenticated response for legacy clients. Each new
  // page only requests its own fields (not e.g. channel credentials in Settings).
  const auto* scope = request->getParam("scope");
  const bool settingsOnly = scope && scope->value() == "settings";
  const bool pushOnly = scope && scope->value() == "push";
  if (!pushOnly) {
    root["adminPhone"] = config.adminPhone;
    root["webUser"]    = config.webUser;
    // smtpPass and webPass are NEVER included (OWASP A02)
    root["remark"]     = config.remark;
    root["mobileAutoOperator"] = config.mobileAutoOperator;
    root["mobileOperator"]     = config.mobileOperator;
    root["mobileOperatorName"] = config.mobileOperatorName;

    root["simNotifyEnabled"] = config.simNotifyEnabled;
    root["dataTraffic"]      = config.dataTraffic;
    root["logFileEnabled"]   = config.logFileEnabled;
    root["atBridgeEnabled"]  = config.atBridgeEnabled;
    root["thinModeEnabled"]  = config.thinModeEnabled;

    root["rbEnabled"]   = rebootSchedule.enabled;
    root["rbMode"]      = (int)rebootSchedule.mode;
    root["rbHour"]      = (int)rebootSchedule.hour;
    root["rbMinute"]    = (int)rebootSchedule.minute;
    root["rbIntervalH"] = (int)rebootSchedule.intervalH;
  }
  if (!settingsOnly) {
    std::unique_ptr<PushConfiguration> cfg(new (std::nothrow) PushConfiguration{});
    if (!cfg || !ConfigStore::snapshotPush(*cfg)) {
      delete resp;
      return JsonResp::err(request, 503, "推送配置暂不可用");
    }
    if (pushOnly && !cfg->revision) {
      delete resp;
      return JsonResp::err(request, 507, "推送配置尚未迁移或无法读取。未覆盖原配置，请先备份再检查 NVS 空间");
    }
    root["pushStrategy"] = (int)cfg->strategy;
    root["pushCount"] = cfg->count;
    root["pushRevision"] = cfg->revision;
    JsonArray channels = root["pushChannels"].to<JsonArray>();
    for (int i = 0; i < cfg->count; i++) {
      const auto& source = cfg->channels[i];
      JsonObject ch = channels.add<JsonObject>();
      ch["index"] = i;
      ch["enabled"] = source.enabled;
      ch["type"] = (int)source.type;
      ch["name"] = source.name;
      ch["url"] = source.url;
      ch["key1"] = source.key1;
      ch["key2"] = source.key2;
      ch["customBody"] = source.customBody;
      ch["retryOnFail"] = source.retryOnFail;
      if (ConfigStore::isOfficialBark(source)) {
        ch["hasBarkDeviceKey"] = source.barkDeviceKey.length() > 0;
        ch["barkGroup"] = source.barkGroup;
        ch["barkTtl"] = source.barkTtl;
      }
    }
  }
  if (!settingsOnly && !pushOnly) {
    JsonArray wifiArr = root["wifiList"].to<JsonArray>();
    for (int i = 0; i < config.wifiCount; i++) {
      JsonObject we = wifiArr.add<JsonObject>();
      we["ssid"]     = config.wifiList[i].ssid;
      we["password"] = "";  // 安全起见，密码不回显
    }
  }
  resp->addHeader("Cache-Control", "no-store");
  resp->setLength();
  request->send(resp);
}

// ── configExportController ────────────────────────────────────
// 将 Config struct 直接序列化为嵌套 JSON，触发浏览器文件下载。
// 字段映射统一由 ConfigStore::toJson()（config.cpp）维护，新增字段无需改此处。
void configExportController(AsyncWebServerRequest* request) {
  JsonDocument doc;
  ConfigStore::toJson(doc);

  String body;
  serializeJsonPretty(doc, body);

  char filename[32] = "sms_config.json";
  time_t now = time(nullptr);
  if (now > 100000) {
    struct tm t;
    localtime_r(&now, &t);
    snprintf(filename, sizeof(filename), "sms_config_%04d%02d%02d.json", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
  }

  char disposition[80];
  snprintf(disposition, sizeof(disposition), "attachment; filename=\"%s\"", filename);

  AsyncResponseStream* resp = request->beginResponseStream("application/octet-stream");
  resp->addHeader("Content-Disposition", disposition);
  resp->addHeader("X-Content-Type-Options", "nosniff");
  resp->print(body);
  request->send(resp);

  LOG("HCFG", "配置已导出（struct格式），大小: %d 字节", body.length());
}

namespace {
// Backup files never contain official Bark keys. An exact-match push list can
// be left in place when importing other settings; edit changed official Bark
// channels through the Push page instead.
bool samePushItem(JsonObjectConst row, const PushChannel& actual) {
  return (row["type"] | (int)actual.type) == (int)actual.type &&
      (row["enabled"] | actual.enabled) == actual.enabled &&
      (row["name"] | actual.name) == actual.name &&
      (row["url"] | actual.url) == actual.url &&
      (row["key1"] | actual.key1) == actual.key1 &&
      (row["key2"] | actual.key2) == actual.key2 &&
      (row["customBody"] | row["customFormat"] | actual.customBody) == actual.customBody &&
      (row["retryOnFail"] | actual.retryOnFail) == actual.retryOnFail;
}

bool importNonSecretPush(JsonDocument& doc) {
  auto incoming = doc["pushChannels"].as<JsonArrayConst>();
  const bool explicitStrategy = doc["general"]["pushStrategy"].is<int>();
  if (incoming.isNull() && !explicitStrategy) return true;
  std::unique_ptr<PushConfiguration> push(new (std::nothrow) PushConfiguration{});
  if (!push || !ConfigStore::snapshotPush(*push) || !push->revision) return false;
  auto strategy = doc["general"]["pushStrategy"] | (int)push->strategy;
  if (strategy < 0 || strategy > 1) return false;
  bool officialPresent = false;
  for (int j = 0; j < push->count; ++j)
    officialPresent |= ConfigStore::isOfficialBark(push->channels[j]);
  if (!incoming.isNull()) {
    if (!incoming.size() || incoming.size() > MAX_PUSH_CHANNELS) return false;
    bool exact = incoming.size() == static_cast<size_t>(push->count);
    int i = 0;
    for (auto v : incoming) {
      if (!v.is<JsonObjectConst>()) return false;
      auto row = v.as<JsonObjectConst>();
      const auto& old = push->channels[i];
      const int type = row["type"] | (int)old.type;
      String url = row["url"] | old.url;
      url.trim();
      officialPresent |= PushSnapshotFormat::official(type, url.c_str());
      exact &= samePushItem(row, old);
      ++i;
    }
    if (officialPresent && !exact) return false;
    if (!exact) {
      i = 0;
      for (JsonObjectConst row : incoming) {
        auto& dst = push->channels[i++];
        dst.enabled = row["enabled"] | dst.enabled;
        dst.type = static_cast<PushType>(row["type"] | (int)dst.type);
        dst.name = row["name"] | dst.name;
        dst.url = row["url"] | dst.url;
        dst.key1 = row["key1"] | dst.key1;
        dst.key2 = row["key2"] | dst.key2;
        dst.customBody = row["customBody"] | row["customFormat"] | dst.customBody;
        dst.retryOnFail = row["retryOnFail"] | dst.retryOnFail;
      }
      push->count = i;
    } else if (strategy == (int)push->strategy) {
      return true;
    }
  } else if (strategy == (int)push->strategy) {
    return true;
  }
  push->strategy = static_cast<PushStrategy>(strategy);
  return ConfigStore::savePush(*push);
}
} // namespace

// ── configImportController ────────────────────────────────────
// 将 JSON 映射到 Config struct，再通过 ConfigStore::save() 统一写入 NVS。
// 同时兼容旧 namespace-grouped 格式（sms_config/reboot_cfg 顶层键）。
void configImportController(AsyncWebServerRequest* request, uint8_t* data,
                            size_t len, size_t index, size_t total) {
  const char* importBuf = nullptr;
  if (!httpAccumulateBody(request, data, len, index, total, HTTP_JSON_BODY_MAX_BYTES, &importBuf)) return;
  if (importBuf == nullptr) return;

  JsonDocument doc;
  if (deserializeJson(doc, importBuf) != DeserializationError::Ok || !doc.is<JsonObject>()) {
    httpReleaseAccumulatedBody(request);
    JsonResp::err(request, 400, "JSON解析失败，请确认文件格式正确");
    return;
  }
  httpReleaseAccumulatedBody(request);

  // Convert legacy push fields into the same safe import path before other settings are changed.
  if (doc["sms_config"].is<JsonObject>()) {
    JsonObject old = doc["sms_config"].as<JsonObject>();
    for (int i = 0; i < MAX_PUSH_CHANNELS; ++i) {
      const String id = "push" + String(i);
      if (!old[id + "en"].is<bool>() && !old[id + "type"].is<int>() &&
          !old[id + "url"].is<const char*>()) continue;
      auto list = doc["pushChannels"].is<JsonArray>()
          ? doc["pushChannels"].as<JsonArray>() : doc["pushChannels"].to<JsonArray>();
      while ((int)list.size() <= i) list.add<JsonObject>();
      auto row = list[i].as<JsonObject>();
      for (auto item : { "en", "type", "url", "name", "k1", "k2", "body", "retry" }) {
        JsonVariant v = old[id + item];
        if (v.isNull()) continue;
        String dest = item;
        if (dest == "en") dest = "enabled";
        else if (dest == "k1") dest = "key1";
        else if (dest == "k2") dest = "key2";
        else if (dest == "body") dest = "customBody";
        else if (dest == "retry") dest = "retryOnFail";
        row[dest].set(v);
      }
    }
    if (old["pushStrategy"].is<int>()) doc["general"]["pushStrategy"] = old["pushStrategy"].as<int>();
  }
  if (!importNonSecretPush(doc))
    return JsonResp::err(request, 409, "推送配置未导入；官方 Bark 通道的调整请在推送页完成");

  // 旧 namespace-grouped 格式识别
  if (doc["sms_config"].is<JsonObject>() || doc["reboot_cfg"].is<JsonObject>()) {
    // 旧格式：按原 NVS 路径通过 ConfigStore::save/ConfigStore::saveReboot 完成写入
    // 此分支仅做基本映射以保持向后兼容，不引入新废弃键
    if (doc["sms_config"].is<JsonObject>()) {
      JsonObject s = doc["sms_config"].as<JsonObject>();
      config.adminPhone       = s["adminPhone"]    | config.adminPhone;
      config.webUser          = s["webUser"]       | config.webUser;
      config.webPass          = s["webPass"]       | config.webPass;
      config.simNotifyEnabled = s["simNotify"]     | config.simNotifyEnabled;
      config.dataTraffic       = s["dataTraffic"]   | config.dataTraffic;
      // 旧格式：wifiSsid/wifiPass → wifiList[0] 迁移
      if (s["wifiSsid"].is<const char*>()) {
        config.wifiList[0].ssid     = s["wifiSsid"].as<String>();
        config.wifiList[0].password = s["wifiPass"] | String("");
        config.wifiCount = 1;
      }
      int blCount = s["blCount"] | 0;
      if (blCount > MAX_BLACKLIST_ENTRIES) blCount = MAX_BLACKLIST_ENTRIES;
      config.blacklistCount = 0;
      for (int i = 0; i < blCount; i++) {
        String key = "bl" + String(i);
        if (s[key].is<const char*>()) {
          config.blacklist[config.blacklistCount++] = s[key].as<String>();
        }
      }
    }
    if (doc["reboot_cfg"].is<JsonObject>()) {
      JsonObject r = doc["reboot_cfg"].as<JsonObject>();
      rebootSchedule.enabled   = r["rb_enabled"]  | rebootSchedule.enabled;
      rebootSchedule.mode      = r["rb_mode"]      | rebootSchedule.mode;
      rebootSchedule.hour      = r["rb_hour"]      | rebootSchedule.hour;
      rebootSchedule.minute    = r["rb_minute"]    | rebootSchedule.minute;
      rebootSchedule.intervalH = r["rb_interval"]  | rebootSchedule.intervalH;
    }
    ConfigStore::save();
    HttpServer::refreshAuthCredentials();
    ConfigStore::saveReboot(rebootSchedule);
    JsonResp::okWithReboot(request, "配置导入成功，设备将在2秒后自动重启");
    return;
  }

  // 新格式：至少一个可识别节名
  bool hasRecognized = doc["general"].is<JsonObject>()
                    || doc["wifi"].is<JsonObject>()
                    || doc["wifiList"].is<JsonArray>()
                    || doc["pushChannels"].is<JsonArray>()
                    || doc["blacklist"].is<JsonArray>()
                    || doc["reboot"].is<JsonObject>();
  if (!hasRecognized) {
    JsonResp::err(request, 400, "配置格式不兼容，未找到可识别的配置节");
    return;
  }

  // 向后兼容：旧 wifi 单对象 → wifiList（转换后交给 ConfigStore::fromJson 统一处理）
  if (!doc["wifiList"].is<JsonArray>() && doc["wifi"].is<JsonObject>()) {
    JsonObject w = doc["wifi"].as<JsonObject>();
    String ssid  = w["ssid"] | String("");
    if (ssid.length() > 0) {
      JsonArray wArr = doc["wifiList"].to<JsonArray>();
      JsonObject we  = wArr.add<JsonObject>();
      we["ssid"] = ssid;
      we["pass"] = w["pass"] | String("");
    }
  }

  // 数组长度校验（超出限制立即返回 4xx，不调用 ConfigStore::fromJson）
  if (doc["wifiList"].is<JsonArray>() && (int)doc["wifiList"].as<JsonArray>().size() > MAX_WIFI_ENTRIES) {
    JsonResp::err(request, 400, "wifiList 超过最大限制（5条）");
    return;
  }
  if (doc["pushChannels"].is<JsonArray>() && (int)doc["pushChannels"].as<JsonArray>().size() > MAX_PUSH_CHANNELS) {
    JsonResp::err(request, 400, "pushChannels 超过最大限制（10条）");
    return;
  }

  // 字段映射统一由 ConfigStore::fromJson()（config.cpp）维护，新增字段无需改此处
  ConfigStore::fromJson(doc);
  ConfigStore::save();
  HttpServer::refreshAuthCredentials();
  ConfigStore::saveReboot(rebootSchedule);

  JsonResp::okWithReboot(request, "配置导入成功，设备将在2秒后自动重启");
}

