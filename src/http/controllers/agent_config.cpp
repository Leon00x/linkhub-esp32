#include "agent_config.h"
#include "api_v1.h"
#include "mobile.h"
#include "wifi.h"
#include "config/config.h"
#include "config/push_snapshot.h"
#include <memory>
#include <new>
#include "logger/logger.h"
#include "auth/api_key_store.h"
#include "http/body_accumulator.h"
#include <ArduinoJson.h>
#include <cstring>
#include <initializer_list>

namespace {
constexpr size_t kMaxBody = 4096;

void sendJson(AsyncWebServerRequest* req, int status, const JsonDocument& doc) {
  String payload;
  serializeJson(doc, payload);
  auto* response = req->beginResponse(status, "application/json", payload);
  response->addHeader("Cache-Control", "no-store");
  req->send(response);
}

void error(AsyncWebServerRequest* req, int status, const char* code, const char* message) {
  JsonDocument doc;
  doc["ok"] = false;
  doc["error"]["code"] = code;
  doc["error"]["message"] = message;
  sendJson(req, status, doc);
}

void invalid(AsyncWebServerRequest* req) {
  error(req, 400, "INVALID_REQUEST", "请求包含不支持的字段或值");
}

uint8_t scopesFor(AsyncWebServerRequest* req) {
  auto* auth = req->getHeader("Authorization");
  uint8_t scopes = 0;
  if (auth) {
    const auto& value = auth->value();
    if (value.startsWith("Bearer ") && value.length() <= 100) {
      scopes = ApiKeyStore::authenticate(value.substring(7));
    }
  }
  return scopes;
}

bool authorize(AsyncWebServerRequest* req, uint8_t required) {
  uint8_t scopes = scopesFor(req);
  if (scopes == 0) {
    error(req, 401, "UNAUTHORIZED", "需要有效的 Bearer API Key");
    return false;
  }
  if (!(scopes & required)) {
    error(req, 403, "INSUFFICIENT_SCOPE", "需要明确授权相应配置权限");
    return false;
  }
  return true;
}

bool jsonMediaType(AsyncWebServerRequest* req) {
  String type = req->contentType();
  const int semicolon = type.indexOf(';');
  if (semicolon >= 0) type = type.substring(0, semicolon);
  type.trim();
  return type == "application/json";
}

void saved(AsyncWebServerRequest* req) {
  JsonDocument doc;
  doc["ok"] = true;
  sendJson(req, 200, doc);
}

bool only(JsonObjectConst object, std::initializer_list<const char*> keys) {
  if (object.isNull()) return false;
  for (auto item : object) {
    bool allowed = false;
    for (const char* name : keys) {
      if (strcmp(item.key().c_str(), name) == 0) { allowed = true; break; }
    }
    if (!allowed) return false;
  }
  return true;
}

bool optionalBool(JsonObjectConst obj, const char* key) {
  return !obj[key] || obj[key].is<bool>();
}

bool optionalText(JsonObjectConst obj, const char* key, size_t max) {
  return !obj[key] || (obj[key].is<const char*>() && obj[key].as<JsonString>().size() <= max &&
                       strlen(obj[key].as<const char*>()) == obj[key].as<JsonString>().size());
}

bool optionalInt(JsonObjectConst obj, const char* key, int min, int max) {
  return !obj[key] || (obj[key].is<int>() && obj[key].as<int>() >= min && obj[key].as<int>() <= max);
}

void generalGet(AsyncWebServerRequest* req) {
  JsonDocument doc;
  doc["ok"] = true;
  auto d = doc["data"].to<JsonObject>();
  d["remark"] = config.remark;
  d["simNotifyEnabled"] = config.simNotifyEnabled;
  d["dataTraffic"] = config.dataTraffic;
  d["logFileEnabled"] = config.logFileEnabled;
  d["thinModeEnabled"] = config.thinModeEnabled;
  sendJson(req, 200, doc);
}

void generalSet(AsyncWebServerRequest* req, JsonDocument& doc) {
  JsonObjectConst d = doc.as<JsonObjectConst>();
  if (!only(d, {"remark","simNotifyEnabled","dataTraffic","logFileEnabled","thinModeEnabled"}) ||
      !optionalText(d, "remark", 64) || !optionalBool(d, "simNotifyEnabled") ||
      !optionalBool(d, "dataTraffic") || !optionalBool(d, "logFileEnabled") ||
      !optionalBool(d, "thinModeEnabled")) return invalid(req);
  config.remark = d["remark"] | config.remark;
  config.simNotifyEnabled = d["simNotifyEnabled"] | config.simNotifyEnabled;
  config.dataTraffic = d["dataTraffic"] | config.dataTraffic;
  config.logFileEnabled = d["logFileEnabled"] | config.logFileEnabled;
  config.thinModeEnabled = d["thinModeEnabled"] | config.thinModeEnabled;
  ConfigStore::save();
  Logger::setStorageEnabled(config.logFileEnabled);
  saved(req);
}

void rebootGet(AsyncWebServerRequest* req) {
  JsonDocument doc;
  doc["ok"] = true;
  auto d = doc["data"].to<JsonObject>();
  d["enabled"] = rebootSchedule.enabled;
  d["mode"] = rebootSchedule.mode;
  d["hour"] = rebootSchedule.hour;
  d["minute"] = rebootSchedule.minute;
  d["intervalHours"] = rebootSchedule.intervalH;
  sendJson(req, 200, doc);
}

void rebootSet(AsyncWebServerRequest* req, JsonDocument& doc) {
  JsonObjectConst d = doc.as<JsonObjectConst>();
  if (!only(d, {"enabled","mode","hour","minute","intervalHours"}) ||
      !optionalBool(d, "enabled") || !optionalInt(d, "mode", 0, 1) ||
      !optionalInt(d, "hour", 0, 23) || !optionalInt(d, "minute", 0, 59) ||
      !optionalInt(d, "intervalHours", 1, 168)) return invalid(req);
  rebootSchedule.enabled = d["enabled"] | rebootSchedule.enabled;
  rebootSchedule.mode = d["mode"] | rebootSchedule.mode;
  rebootSchedule.hour = d["hour"] | rebootSchedule.hour;
  rebootSchedule.minute = d["minute"] | rebootSchedule.minute;
  rebootSchedule.intervalH = d["intervalHours"] | rebootSchedule.intervalH;
  ConfigStore::saveReboot(rebootSchedule);
  saved(req);
}

std::unique_ptr<PushConfiguration> readPush() {
  std::unique_ptr<PushConfiguration> cfg(new (std::nothrow) PushConfiguration{});
  if (!cfg || !ConfigStore::snapshotPush(*cfg)) return nullptr;
  return cfg;
}

bool checkPushRevision(AsyncWebServerRequest* req, JsonObjectConst data,
                       const std::unique_ptr<PushConfiguration>& cfg) {
  if (!cfg || !cfg->revision) {
    error(req, 503, "CONFIG_UNAVAILABLE", "推送配置暂不可用");
    return false;
  }
  if (!data["revision"].is<uint32_t>() || data["revision"].as<uint32_t>() != cfg->revision) {
    error(req, 409, "STALE_CONFIG", "推送配置已更新，请读取 revision 后重试");
    return false;
  }
  return true;
}

void persistPush(AsyncWebServerRequest* req, const PushConfiguration& cfg) {
  if (!ConfigStore::savePush(cfg))
    return error(req, 507, "PUSH_NOT_SAVED", "推送配置未保存；请检查存储或重新读取");
  saved(req);
}

void pushGet(AsyncWebServerRequest* req) {
  auto cfg = readPush();
  if (!cfg) return error(req, 503, "CONFIG_UNAVAILABLE", "推送配置暂不可用");
  JsonDocument doc;
  doc["ok"] = true;
  auto d = doc["data"].to<JsonObject>();
  d["strategy"] = static_cast<int>(cfg->strategy);
  d["revision"] = cfg->revision;
  auto channels = d["channels"].to<JsonArray>();
  for (int i = 0; i < cfg->count; ++i) {
    const auto& source = cfg->channels[i];
    auto ch = channels.add<JsonObject>();
    ch["index"] = i;
    ch["type"] = static_cast<int>(source.type);
    ch["name"] = source.name;
    ch["enabled"] = source.enabled;
    ch["retryOnFail"] = source.retryOnFail;
    if (ConfigStore::isOfficialBark(source)) {
      ch["hasBarkDeviceKey"] = source.barkDeviceKey.length() > 0;
      ch["barkGroup"] = source.barkGroup;
      ch["barkTtl"] = source.barkTtl;
    }
  }
  sendJson(req, 200, doc);
}

void pushSet(AsyncWebServerRequest* req, JsonDocument& doc) {
  JsonObjectConst d = doc.as<JsonObjectConst>();
  if (!only(d, {"revision","strategy","channels"}) || !optionalInt(d, "strategy", 0, 1) ||
      (d["channels"] && !d["channels"].is<JsonArrayConst>())) return invalid(req);
  auto cfg = readPush();
  if (!checkPushRevision(req, d, cfg)) return;
  bool seen[MAX_PUSH_CHANNELS] = {};
  for (JsonVariantConst v : d["channels"].as<JsonArrayConst>()) {
    auto ch = v.as<JsonObjectConst>();
    if (!only(ch, {"index","name","enabled","retryOnFail","barkGroup","barkTtl"}) ||
        !ch["index"].is<int>() || !optionalInt(ch, "index", 0, cfg->count - 1) ||
        !optionalText(ch, "name", 64) || !optionalBool(ch, "enabled") ||
        !optionalBool(ch, "retryOnFail") || !optionalText(ch, "barkGroup", 32) ||
        !optionalInt(ch, "barkTtl", 0, PushSnapshotFormat::MaxTtl)) return invalid(req);
    int i = ch["index"].as<int>();
    if (i >= MAX_PUSH_CHANNELS || seen[i]) return invalid(req);
    seen[i] = true;
    auto& updated = cfg->channels[i];
    if ((ch["barkGroup"] || ch["barkTtl"]) && !ConfigStore::isOfficialBark(updated)) return invalid(req);
    updated.name = ch["name"] | updated.name;
    updated.enabled = ch["enabled"] | updated.enabled;
    updated.retryOnFail = ch["retryOnFail"] | updated.retryOnFail;
    updated.barkGroup = ch["barkGroup"] | updated.barkGroup;
    updated.barkTtl = ch["barkTtl"] | updated.barkTtl;
    if (updated.enabled && !ConfigStore::isPushChannelValid(updated)) return invalid(req);
  }
  cfg->strategy = static_cast<PushStrategy>(d["strategy"] | static_cast<int>(cfg->strategy));
  persistPush(req, *cfg);
}

bool asciiToken(const char* s, bool colon) {
  if (!s || !*s) return false;
  for (const char* p = s; *p; ++p) {
    const char c = *p;
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_' || c == '-' || (colon && c == ':'))) return false;
  }
  return true;
}

bool telegramChatId(const char* s) {
  if (!s) return false;
  if (*s == '@') return asciiToken(s + 1, false);
  if (*s == '-') ++s;
  if (!*s) return false;
  while (*s) { if (*s < '0' || *s > '9') return false; ++s; }
  return true;
}

void barkCredentialSet(AsyncWebServerRequest* req, JsonDocument& doc) {
  auto d = doc.as<JsonObjectConst>();
  if (!only(d, {"index","revision","deviceKey"}) || !d["index"].is<int>() ||
      !d["deviceKey"].is<const char*>() || !optionalText(d, "deviceKey", 128) ||
      !ConfigStore::validBarkKey(d["deviceKey"].as<String>())) return invalid(req);
  auto cfg = readPush();
  if (!checkPushRevision(req, d, cfg)) return;
  const int index = d["index"].as<int>();
  if (index < 0 || index >= cfg->count || index >= MAX_PUSH_CHANNELS ||
      !ConfigStore::isOfficialBark(cfg->channels[index])) return invalid(req);
  cfg->channels[index].barkDeviceKey = d["deviceKey"].as<String>();
  persistPush(req, *cfg);
}

void telegramCredentialSet(AsyncWebServerRequest* req, JsonDocument& doc) {
  auto d = doc.as<JsonObjectConst>();
  if (!only(d, {"index", "revision", "chatId", "botToken"}) || !d["index"].is<int>() ||
      !optionalText(d, "chatId", 64) || !optionalText(d, "botToken", 128) ||
      (d["chatId"].isNull() && d["botToken"].isNull()) ||
      (!d["chatId"].isNull() && !telegramChatId(d["chatId"].as<const char*>())) ||
      (!d["botToken"].isNull() && !asciiToken(d["botToken"].as<const char*>(), true))) return invalid(req);
  auto cfg = readPush();
  if (!checkPushRevision(req, d, cfg)) return;
  int index = d["index"].as<int>();
  if (index < 0 || index >= cfg->count || index >= MAX_PUSH_CHANNELS) return invalid(req);
  auto& channel = cfg->channels[index];
  if (channel.type != PUSH_TYPE_TELEGRAM ||
      (channel.url.length() && channel.url != "https://api.telegram.org" &&
       channel.url != "https://api.telegram.org/")) return invalid(req);
  channel.key1 = d["chatId"] | channel.key1;
  channel.key2 = d["botToken"] | channel.key2;
  persistPush(req, *cfg);
}

void blacklistGet(AsyncWebServerRequest* req) {
  JsonDocument doc;
  doc["ok"] = true;
  auto d = doc["data"].to<JsonObject>();
  auto numbers = d["numbers"].to<JsonArray>();
  for (int i = 0; i < config.blacklistCount; ++i) numbers.add(config.blacklist[i]);
  sendJson(req, 200, doc);
}

void blacklistSet(AsyncWebServerRequest* req, JsonDocument& doc) {
  auto d = doc.as<JsonObjectConst>();
  auto numbers = d["numbers"].as<JsonArrayConst>();
  if (!only(d, {"numbers"}) || numbers.isNull() || numbers.size() > MAX_BLACKLIST_ENTRIES) return invalid(req);
  for (auto n : numbers) {
    if (!n.is<const char*>()) return invalid(req);
    auto s = n.as<JsonString>();
    if (!s.size() || s.size() > 32 || strlen(s.c_str()) != s.size()) return invalid(req);
  }
  config.blacklistCount = 0;
  for (auto n : numbers) config.blacklist[config.blacklistCount++] = n.as<String>();
  ConfigStore::save();
  saved(req);
}

void wifiSet(AsyncWebServerRequest* req, JsonDocument& doc) {
  auto d = doc.as<JsonObjectConst>();
  auto entries = d["wifiList"].as<JsonArrayConst>();
  if (!only(d, {"wifiList"}) || entries.isNull() || entries.size() > MAX_WIFI_ENTRIES) return invalid(req);
  for (auto v : entries) {
    auto row = v.as<JsonObjectConst>();
    if (!only(row, {"ssid", "password", "open"}) || !row["ssid"].is<const char*>() ||
        !optionalText(row, "ssid", 32) || !optionalText(row, "password", 64) ||
        !optionalBool(row, "open")) return invalid(req);
  }
  // Agent may stage a saved configuration, never force a live radio switch.
  doc["action"] = "save";
  wifiApplyConfiguration(req, doc);
}

void mobileSet(AsyncWebServerRequest* req, JsonDocument& doc) {
  auto d = doc.as<JsonObjectConst>();
  if (!only(d, {"mode","operator","name"}) || !d["mode"].is<const char*>() ||
      !optionalText(d, "mode", 6) || !optionalText(d, "operator", 6) || !optionalText(d, "name", 48)) {
    return invalid(req);
  }
  // Existing exact controlled operator fields; no passthrough to arbitrary AT.
  // mobilePostController owns parsing and release of the existing buffer.
  String normalized;
  serializeJson(doc, normalized);
  req->_tempObject = strdup(normalized.c_str());
  if (!req->_tempObject) return error(req, 500, "OUT_OF_MEMORY", "无法暂存请求");
  mobilePostController(req);
}

using Read = void(*)(AsyncWebServerRequest*);
using Write = void(*)(AsyncWebServerRequest*, JsonDocument&);

void route(AsyncWebServer& server, const char* path, Read read, Write write = nullptr,
           uint8_t writeScope = API_SCOPE_CONFIG_WRITE) {
  if (read) {
    server.on(AsyncURIMatcher::exact(path), HTTP_GET, [read](AsyncWebServerRequest* req) {
      if (authorize(req, API_SCOPE_CONFIG_READ)) read(req);
    });
  }
  if (write) {
    server.on(AsyncURIMatcher::exact(path), HTTP_POST, [write, writeScope](AsyncWebServerRequest* req) {
      if (!authorize(req, writeScope)) return;
      if (!jsonMediaType(req)) {
        return error(req, 415, "UNSUPPORTED_MEDIA", "仅接受 application/json");
      }
      if (req->contentLength() > kMaxBody) return error(req, 413, "BODY_TOO_LARGE", "请求体超过限制");
      JsonDocument doc;
      const char* body = static_cast<const char*>(req->_tempObject);
      const bool valid = body &&
          !deserializeJson(doc, body, DeserializationOption::NestingLimit(5)) &&
          doc.is<JsonObject>() && doc.size() != 0;
      httpReleaseAccumulatedBody(req);
      if (!valid) return invalid(req);
      write(req, doc);
    }, nullptr, [writeScope](AsyncWebServerRequest* req, uint8_t* bytes, size_t len, size_t index, size_t total) {
      // AsyncWebServer body callbacks precede middleware. No effects or early response here.
      if (total == 0 || total > kMaxBody || index > total || len > total - index ||
          !jsonMediaType(req)) return;
      if (index == 0 && (scopesFor(req) & writeScope)) req->_tempObject = calloc(total + 1, 1);
      if (req->_tempObject) memcpy(static_cast<char*>(req->_tempObject) + index, bytes, len);
    });
  }
}
} // namespace

void registerAgentConfigRoutes(AsyncWebServer& server) {
  route(server, "/api/v1/config/general", generalGet, generalSet);
  route(server, "/api/v1/config/reboot", rebootGet, rebootSet);
  route(server, "/api/v1/config/push", pushGet, pushSet);
  route(server, "/api/v1/config/push/bark", nullptr, barkCredentialSet, API_SCOPE_CONFIG_NOTIFY);
  route(server, "/api/v1/config/push/telegram", nullptr, telegramCredentialSet, API_SCOPE_CONFIG_NOTIFY);
  route(server, "/api/v1/config/blacklist", blacklistGet, blacklistSet);
  route(server, "/api/v1/config/wifi", wifiGetController, wifiSet);
  route(server, "/api/v1/config/wifi/trial", wifiTrialController);
  route(server, "/api/v1/config/mobile", mobileGetController, mobileSet);
}
