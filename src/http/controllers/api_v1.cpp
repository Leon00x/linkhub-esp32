#include "mobile.h"
#include "api_v1.h"
#include "../body_accumulator.h"
#include "../../auth/api_key_store.h"
#include "../../logger/logger.h"
#include "../../ota/ota_manager.h"
#include "../../sim/sim.h"
#include "../../sms/sms.h"
#include "../../sms/sms_store.h"
#include "../../time/time_sync.h"
#include "../../wifi/wifi_manager.h"
#include <ArduinoJson.h>
#include <WiFi.h>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

constexpr size_t kPreviewBytes = 240;

String ptrToString(const char* s) { return s ? String(s) : String(); }

void sendError(AsyncWebServerRequest* req, int httpCode, const char* code,
               const String& message, bool bearerChallenge = false) {
  JsonDocument doc;
  doc["ok"] = false;
  JsonObject err = doc["error"].to<JsonObject>();
  err["code"] = code;
  err["message"] = message;
  String body;
  serializeJson(doc, body);
  if (bearerChallenge) {
    AsyncWebServerResponse* resp = req->beginResponse(httpCode, "application/json", body);
    resp->addHeader("WWW-Authenticate", "Bearer realm=\"LinkHub API\"");
    req->send(resp);
  } else {
    req->send(httpCode, "application/json", body);
  }
}

void sendData(AsyncWebServerRequest* req, int httpCode, JsonDocument& data) {
  String payload;
  serializeJson(data, payload);
  String body;
  body.reserve(payload.length() + 20);
  body = "{\"ok\":true,\"data\":";
  body += payload;
  body += "}";
  req->send(httpCode, "application/json", body);
}

String smsIdString(uint32_t id) {
  return id ? SmsStore::idString(id) : String("00000000");
}

const char* directionName(uint8_t d) {
  return d == SMS_DIR_OUT ? "outbound" : "inbound";
}

const char* statusName(const StoredSms& m) {
  if (m.direction == SMS_DIR_IN) return "received";
  return m.status == SMS_STATUS_ACCEPTED ? "accepted" : "failed";
}

void fillStorage(JsonObject o, const SmsStorageStats& s) {
  o["count"] = s.count;
  o["smsBytes"] = s.smsBytes;
  o["totalBytes"] = s.fsTotal;
  o["usedBytes"] = s.fsUsed;
  o["freeBytes"] = s.fsFree;
  o["reserveBytes"] = s.reserveBytes;
  o["reservePercent"] = 20;
  o["canStore"] = s.canStore;
}

void fillMessage(JsonObject o, const StoredSms& m, bool preview) {
  o["id"] = SmsStore::idString(m.id);
  o["direction"] = directionName(m.direction);
  o["address"] = m.address;
  o["body"] = m.body;
  o["bodyLength"] = m.fullBodyLen;
  o["truncated"] = (m.body.length() < m.fullBodyLen) ||
                   ((m.flags & SMS_FLAG_TRUNCATED) != 0);
  o["timestamp"] = m.timestamp;
  o["storedAt"] = m.storedAt;
  o["status"] = statusName(m);
  JsonObject flags = o["flags"].to<JsonObject>();
  flags["storedTruncated"] = (m.flags & SMS_FLAG_TRUNCATED) != 0;
  flags["blocked"] = (m.flags & SMS_FLAG_BLOCKED) != 0;
  flags["adminCommand"] = (m.flags & SMS_FLAG_ADMIN) != 0;
  if (!preview && m.body.length() < m.fullBodyLen) {
    o["truncated"] = true;
  }
}

uint8_t authorize(AsyncWebServerRequest* req, uint8_t needed) {
  const AsyncWebHeader* hdr = req->getHeader("Authorization");
  if (!hdr) {
    sendError(req, 401, "UNAUTHORIZED", "缺少 Bearer API Key", true);
    return 0;
  }
  String value = hdr->value();
  if (!value.startsWith("Bearer ")) {
    sendError(req, 401, "UNAUTHORIZED", "Authorization 必须使用 Bearer 方案", true);
    return 0;
  }
  String key = value.substring(7);
  key.trim();
  uint8_t scopes = ApiKeyStore::authenticate(key);
  if (scopes == 0) {
    sendError(req, 401, "UNAUTHORIZED", "API Key 无效或已撤销", true);
    return 0;
  }
  if ((scopes & needed) == 0) {
    sendError(req, 403, "FORBIDDEN", "API Key 缺少所需权限");
    return 0;
  }
  return scopes;
}

const char* simStateName(SimState st) {
  switch (st) {
    case SIM_NOT_INSERTED: return "not_inserted";
    case SIM_NOT_READY:    return "not_ready";
    case SIM_INITIALIZING: return "initializing";
    case SIM_READY:        return "ready";
    case SIM_INIT_FAILED:  return "init_failed";
    default:               return "unknown";
  }
}

const char* wifiModeName() {
  switch (WifiManager::mode()) {
    case WIFI_MODE_STA_CONNECTED: return "sta";
    case WIFI_MODE_AP_ACTIVE:     return "ap";
    case WIFI_MODE_RECONNECTING:  return "reconnecting";
    default:                      return "initializing";
  }
}

bool parseIntStrict(const String& text, int& out) {
  if (text.length() == 0 || text.length() > 4) return false;
  int v = 0;
  for (unsigned int i = 0; i < text.length(); ++i) {
    char c = text.charAt(i);
    if (c < '0' || c > '9') return false;
    v = v * 10 + (c - '0');
  }
  out = v;
  return true;
}

bool parseDirection(AsyncWebServerRequest* req, int& dir) {
  dir = -1;
  if (!req->hasParam("direction")) return true;
  String d = req->getParam("direction")->value();
  if (d == "all") return true;
  if (d == "inbound") { dir = SMS_DIR_IN; return true; }
  if (d == "outbound") { dir = SMS_DIR_OUT; return true; }
  return false;
}

void handleSmsList(AsyncWebServerRequest* req) {
  int dir = -1;
  if (!parseDirection(req, dir)) {
    sendError(req, 400, "INVALID_REQUEST", "direction 仅支持 all、inbound、outbound");
    return;
  }
  int limit = 20;
  if (req->hasParam("limit")) {
    if (!parseIntStrict(req->getParam("limit")->value(), limit) || limit < 1 || limit > 50) {
      sendError(req, 400, "INVALID_REQUEST", "limit 必须是 1 到 50 的整数");
      return;
    }
  }

  bool hasCursor = req->hasParam("cursor") || req->hasParam("before");
  bool hasAfter = req->hasParam("after");
  if ((req->hasParam("cursor") && req->hasParam("before")) || (hasCursor && hasAfter)) {
    sendError(req, 400, "INVALID_REQUEST", "cursor/before 与 after 不能同时使用");
    return;
  }

  uint32_t cursorId = 0;
  uint32_t afterId = 0;
  if (hasCursor) {
    String c = req->hasParam("cursor") ? req->getParam("cursor")->value()
                                       : req->getParam("before")->value();
    if (!SmsStore::parseId(c, cursorId)) {
      sendError(req, 400, "INVALID_REQUEST", "cursor 不是有效的短信 ID");
      return;
    }
  }
  if (hasAfter) {
    String afterText = req->getParam("after")->value();
    if (afterText == "00000000") {
      afterId = 0;
    } else if (!SmsStore::parseId(afterText, afterId)) {
      sendError(req, 400, "INVALID_REQUEST", "after 不是有效的短信 ID");
      return;
    }
  }

  std::vector<uint32_t> ids;
  SmsStore::listIds(ids, hasAfter);
  JsonDocument data;
  JsonObject root = data.to<JsonObject>();
  root["order"] = hasAfter ? "asc" : "desc";
  root["limit"] = limit;
  JsonArray messages = root["messages"].to<JsonArray>();
  bool hasMore = false;
  uint32_t firstReturned = 0;
  uint32_t lastReturned = 0;

  for (uint32_t id : ids) {
    if (hasAfter) {
      if (id <= afterId) continue;
    } else if (hasCursor && id >= cursorId) {
      continue;
    }
    StoredSms m;
    if (!SmsStore::get(id, m, kPreviewBytes)) continue;
    if (dir >= 0 && (int)m.direction != dir) continue;
    if ((int)messages.size() >= limit) {
      hasMore = true;
      break;
    }
    JsonObject item = messages.add<JsonObject>();
    fillMessage(item, m, true);
    if (!firstReturned) firstReturned = id;
    lastReturned = id;
  }

  root["hasMore"] = hasMore;
  if (hasAfter) {
    root["nextAfter"] = smsIdString(lastReturned ? lastReturned : afterId);
    root["prevCursor"] = nullptr;
  } else if (hasMore && lastReturned) {
    root["nextCursor"] = SmsStore::idString(lastReturned);
  } else {
    root["nextCursor"] = nullptr;
  }
  if (!hasAfter) {
    if (hasCursor && firstReturned) root["prevCursor"] = SmsStore::idString(firstReturned);
    else root["prevCursor"] = nullptr;
  }
  uint32_t latest = SmsStore::latestId();
  root["latestId"] = smsIdString(latest);
  if (!hasAfter) root["nextAfter"] = smsIdString(latest);
  JsonObject storage = root["storage"].to<JsonObject>();
  fillStorage(storage, SmsStore::stats());
  sendData(req, 200, data);
}

void handleSmsGet(AsyncWebServerRequest* req, const char* prefix) {
  String url = req->url();
  size_t n = strlen(prefix);
  if (!url.startsWith(prefix)) {
    sendError(req, 404, "NOT_FOUND", "短信不存在");
    return;
  }
  String idText = url.substring(n);
  uint32_t id = 0;
  if (idText.indexOf('/') >= 0 || !SmsStore::parseId(idText, id)) {
    sendError(req, 400, "INVALID_REQUEST", "短信 ID 格式错误");
    return;
  }
  StoredSms m;
  if (!SmsStore::get(id, m, 0)) {
    sendError(req, 404, "NOT_FOUND", "短信不存在");
    return;
  }
  JsonDocument data;
  JsonObject obj = data.to<JsonObject>();
  fillMessage(obj, m, false);
  sendData(req, 200, data);
}

bool validPhone(const String& phone) {
  if (phone.length() < 3 || phone.length() > 24) return false;
  size_t start = phone[0] == '+' ? 1 : 0;
  int digits = 0;
  for (size_t i = start; i < phone.length(); ++i) {
    char c = phone[i];
    if (c < '0' || c > '9') return false;
    ++digits;
  }
  // pdulib 要求号码长度严格小于 MAX_NUMBER_LENGTH（20），即最多 19 位；
  // 超出会在编码阶段失败。
  // 提前在接口层拒绝，避免把参数错误记成一条发送失败短信。
  return digits >= 3 && digits <= 19;
}

void sendSmsResponse(AsyncWebServerRequest* req, const String& phone, const String& text,
                     int parts) {
  if (Sim::state() != SIM_READY) {
    sendError(req, 503, "MODEM_NOT_READY", "SIM 模组尚未就绪");
    return;
  }
  if (mobileOperatorBusy()) {
    sendError(req, 409, "SEND_BUSY", "正在扫描或切换运营商，请稍后发送");
    return;
  }
  SmsSendResult result = Sms::send(phone.c_str(), text.c_str());
  if (result.busy) {
    sendError(req, 409, "SEND_BUSY", "已有短信正在发送，请稍后重试");
    return;
  }
  if (!result.accepted) {
    String msg = result.persisted
        ? "模组未确认发送成功（超时可能仍已发出），失败记录已保存，请先查看已发送记录"
        : "模组未确认发送成功（超时可能仍已发出），且失败记录未能保存";
    sendError(req, 502, "SEND_FAILED", msg);
    return;
  }

  JsonDocument data;
  JsonObject obj = data.to<JsonObject>();
  obj["status"] = "accepted";
  obj["persisted"] = result.persisted;
  obj["to"] = phone;
  obj["parts"] = parts;
  obj["id"] = result.persisted ? SmsStore::idString(result.messageId) : String("");
  if (result.persisted) {
    obj["message"] = "短信已被模组接受";
  } else {
    obj["warning"] = "模组已接受短信，但历史写入失败（存储空间不足）";
  }
  sendData(req, 201, data);
}

void handleSmsSend(AsyncWebServerRequest* req) {
  const char* body = static_cast<const char*>(req->_tempObject);
  if (!body) {
    sendError(req, 400, "INVALID_REQUEST", "缺少 JSON 请求体");
    return;
  }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);
  if (err || !doc.is<JsonObject>()) {
    httpReleaseAccumulatedBody(req);
    sendError(req, 400, "INVALID_REQUEST", "请求体不是有效 JSON 对象");
    return;
  }
  if (!doc["to"].is<const char*>() || !doc["text"].is<const char*>()) {
    httpReleaseAccumulatedBody(req);
    sendError(req, 400, "INVALID_REQUEST", "必须提供字符串字段 to 和 text");
    return;
  }
  String phone = ptrToString(doc["to"].as<const char*>());
  String text = ptrToString(doc["text"].as<const char*>());
  httpReleaseAccumulatedBody(req);
  phone.trim();

  if (!validPhone(phone)) {
    sendError(req, 400, "INVALID_NUMBER", "目标号码格式错误（仅支持数字和可选 + 前缀）");
    return;
  }
  String nonEmpty = text;
  nonEmpty.trim();
  if (nonEmpty.length() == 0) {
    sendError(req, 422, "EMPTY_MESSAGE", "短信正文不能为空");
    return;
  }
  if (text.length() > 3072) {
    sendError(req, 422, "MESSAGE_TOO_LONG", "短信正文超过 3072 字节上限");
    return;
  }
  int parts = Sms::countParts(text.c_str());
  if (parts < 1 || parts > MAX_CONCAT_PARTS) {
    sendError(req, 422, "MESSAGE_TOO_LONG", "按当前编码最多拆分为 10 段");
    return;
  }
  sendSmsResponse(req, phone, text, parts);
}

void fillScopes(JsonArray arr, uint8_t scopes) {
  if (scopes & API_SCOPE_DEVICE_READ) arr.add("device.read");
  if (scopes & API_SCOPE_SMS_READ) arr.add("sms.read");
  if (scopes & API_SCOPE_SMS_SEND) arr.add("sms.send");
  if (scopes & API_SCOPE_CONFIG_READ) arr.add("config.read");
  if (scopes & API_SCOPE_CONFIG_WRITE) arr.add("config.write");
  if (scopes & API_SCOPE_CONFIG_NOTIFY) arr.add("config.notify");
}

void fillKeyInfo(JsonObject o, const ApiKeyInfo& k) {
  o["id"] = SmsStore::idString(k.id);
  o["name"] = k.name;
  o["prefix"] = k.prefix;
  o["createdAt"] = k.createdAt;
  fillScopes(o["scopes"].to<JsonArray>(), k.scopes);
}

uint8_t parseScopes(JsonDocument& doc, bool& valid) {
  valid = false;
  if (!doc["scopes"].is<JsonArray>()) return 0;
  uint8_t mask = 0;
  for (JsonVariant v : doc["scopes"].as<JsonArray>()) {
    if (!v.is<const char*>()) return 0;
    const char* s = v.as<const char*>();
    if (strcmp(s, "device.read") == 0) mask |= API_SCOPE_DEVICE_READ;
    else if (strcmp(s, "sms.read") == 0) mask |= API_SCOPE_SMS_READ;
    else if (strcmp(s, "sms.send") == 0) mask |= API_SCOPE_SMS_SEND;
    else if (strcmp(s, "config.read") == 0) mask |= API_SCOPE_CONFIG_READ;
    else if (strcmp(s, "config.write") == 0) mask |= API_SCOPE_CONFIG_WRITE;
    else if (strcmp(s, "config.notify") == 0) mask |= API_SCOPE_CONFIG_NOTIFY;
    else return 0;
  }
  valid = mask != 0;
  return mask;
}

}  // namespace

void apiReadBody(AsyncWebServerRequest* request, uint8_t* data, size_t len,
                 size_t index, size_t total, size_t maxBytes) {
  size_t expected = total > 0 ? total : index + len;
  if (expected > maxBytes || index + len > maxBytes) {
    bool shouldSend = (index == 0 || request->_tempObject != nullptr);
    httpReleaseAccumulatedBody(request);
    if (shouldSend) {
      sendError(request, 413, "BODY_TOO_LARGE", "请求体超过大小限制");
    }
    return;
  }
  if (index == 0) {
    httpReleaseAccumulatedBody(request);
    request->_tempObject = calloc(expected + 1, 1);
    if (!request->_tempObject) {
      sendError(request, 500, "INTERNAL_ERROR", "内存不足");
      return;
    }
  }
  if (!request->_tempObject) return;
  memcpy(static_cast<uint8_t*>(request->_tempObject) + index, data, len);
  if (index + len >= expected) {
    static_cast<char*>(request->_tempObject)[index + len] = '\0';
  }
}

void apiV1StatusController(AsyncWebServerRequest* request) {
  if (!authorize(request, API_SCOPE_DEVICE_READ)) return;
  JsonDocument data;
  JsonObject root = data.to<JsonObject>();
  root["apiVersion"] = "v1";
  root["firmware"] = Ota::version();
  root["deviceId"] = WifiManager::deviceId();
  root["deviceName"] = WifiManager::deviceName();
  root["uptimeSeconds"] = millis() / 1000;
  root["timeSynced"] = TimeSync::isSynced();

  JsonObject wifi = root["wifi"].to<JsonObject>();
  wifi["connected"] = WiFi.isConnected();
  wifi["mode"] = wifiModeName();
  wifi["ip"] = WifiManager::ip();

  SimState st = Sim::state();
  JsonObject sim = root["sim"].to<JsonObject>();
  sim["state"] = simStateName(st);
  sim["ready"] = st == SIM_READY;
  sim["carrier"] = Sim::carrier();
  sim["signal"] = Sim::signal();

  JsonObject cap = root["capabilities"].to<JsonObject>();
  cap["smsReceive"] = true;
  cap["smsSend"] = true;
  cap["smsHistory"] = true;
  cap["callNotify"] = false;
  cap["voiceCall"] = false;

  JsonObject storage = root["storage"].to<JsonObject>();
  fillStorage(storage, SmsStore::stats());
  sendData(request, 200, data);
}

void apiV1SmsListController(AsyncWebServerRequest* request) {
  if (!authorize(request, API_SCOPE_SMS_READ)) return;
  handleSmsList(request);
}

void apiV1SmsGetController(AsyncWebServerRequest* request) {
  if (!authorize(request, API_SCOPE_SMS_READ)) return;
  handleSmsGet(request, "/api/v1/sms/");
}

void apiV1SmsSendController(AsyncWebServerRequest* request) {
  if (!authorize(request, API_SCOPE_SMS_SEND)) {
    // 请求体在鉴权前已由 upload 回调缓存；鉴权失败时必须释放。
    httpReleaseAccumulatedBody(request);
    return;
  }
  handleSmsSend(request);
}

void webSmsListController(AsyncWebServerRequest* request) {
  handleSmsList(request);
}

void webSmsGetController(AsyncWebServerRequest* request) {
  handleSmsGet(request, "/api/sms/");
}

void webSmsSendController(AsyncWebServerRequest* request) {
  handleSmsSend(request);
}

void apiKeysGetController(AsyncWebServerRequest* request) {
  JsonDocument out;
  out["ok"] = true;
  out["maxKeys"] = API_KEY_MAX;
  JsonArray arr = out["keys"].to<JsonArray>();
  ApiKeyInfo keys[API_KEY_MAX];
  int n = ApiKeyStore::list(keys);
  for (int i = 0; i < n; ++i) {
    fillKeyInfo(arr.add<JsonObject>(), keys[i]);
  }
  String body;
  serializeJson(out, body);
  request->send(200, "application/json", body);
}

void apiKeysCreateController(AsyncWebServerRequest* request) {
  const char* body = static_cast<const char*>(request->_tempObject);
  if (!body) {
    sendError(request, 400, "INVALID_REQUEST", "缺少 JSON 请求体");
    return;
  }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);
  if (err || !doc.is<JsonObject>()) {
    httpReleaseAccumulatedBody(request);
    sendError(request, 400, "INVALID_REQUEST", "请求体不是有效 JSON 对象");
    return;
  }
  String name = doc["name"] | "";
  bool scopesValid = false;
  uint8_t scopes = parseScopes(doc, scopesValid);
  httpReleaseAccumulatedBody(request);
  name.trim();
  if (name.length() == 0 || name.length() > 32) {
    sendError(request, 400, "INVALID_REQUEST", "name 长度必须为 1 到 32 字节");
    return;
  }
  if (!scopesValid) {
    sendError(request, 400, "INVALID_REQUEST", "scopes 至少包含一个有效权限");
    return;
  }
  if (ApiKeyStore::count() >= API_KEY_MAX) {
    sendError(request, 409, "KEY_LIMIT", "最多保存 8 个有效 Key，请先撤销不用的 Key");
    return;
  }
  ApiKeyInfo info;
  String fullKey;
  if (!ApiKeyStore::create(name, scopes, info, fullKey)) {
    sendError(request, 500, "INTERNAL_ERROR", "API Key 创建失败");
    return;
  }
  JsonDocument out;
  out["ok"] = true;
  fillKeyInfo(out["key"].to<JsonObject>(), info);
  out["secret"] = fullKey;
  out["notice"] = "完整密钥仅显示一次，请立即妥善保存";
  String payload;
  serializeJson(out, payload);
  fullKey = "";
  request->send(201, "application/json", payload);
}

void apiKeysUpdateController(AsyncWebServerRequest* request) {
  String url = request->url();
  const String prefix = "/api/keys/";
  String idText = url.startsWith(prefix) ? url.substring(prefix.length()) : "";
  uint32_t id = 0;
  if (!SmsStore::parseId(idText, id)) {
    httpReleaseAccumulatedBody(request);
    sendError(request, 400, "INVALID_REQUEST", "id 格式错误");
    return;
  }
  const char* body = static_cast<const char*>(request->_tempObject);
  if (!body) {
    sendError(request, 400, "INVALID_REQUEST", "缺少 JSON 请求体");
    return;
  }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);
  if (err || !doc.is<JsonObject>()) {
    httpReleaseAccumulatedBody(request);
    sendError(request, 400, "INVALID_REQUEST", "请求体不是有效 JSON 对象");
    return;
  }
  String name = doc["name"] | "";
  bool scopesValid = false;
  uint8_t scopes = parseScopes(doc, scopesValid);
  httpReleaseAccumulatedBody(request);
  name.trim();
  if (name.length() == 0 || name.length() > 32) {
    sendError(request, 400, "INVALID_REQUEST", "name 长度必须为 1 到 32 字节");
    return;
  }
  if (!scopesValid) {
    sendError(request, 400, "INVALID_REQUEST", "scopes 至少包含一个有效权限");
    return;
  }
  ApiKeyInfo info;
  if (!ApiKeyStore::update(id, name, scopes, &info)) {
    sendError(request, 404, "NOT_FOUND", "API Key 不存在或保存失败");
    return;
  }
  JsonDocument out;
  out["ok"] = true;
  fillKeyInfo(out["key"].to<JsonObject>(), info);
  out["notice"] = "已更新名称与权限，原密钥保持不变";
  String payload;
  serializeJson(out, payload);
  request->send(200, "application/json", payload);
}

void apiKeysDeleteController(AsyncWebServerRequest* request) {
  String idText = request->hasParam("id") ? request->getParam("id")->value() : "";
  uint32_t id = 0;
  if (!SmsStore::parseId(idText, id)) {
    sendError(request, 400, "INVALID_REQUEST", "id 格式错误");
    return;
  }
  if (!ApiKeyStore::revoke(id)) {
    sendError(request, 404, "NOT_FOUND", "API Key 不存在");
    return;
  }
  request->send(200, "application/json", "{\"ok\":true}");
}

void apiAgentsInfoController(AsyncWebServerRequest* request) {
  String ip = WifiManager::ip();
  String base = "http://" + ip;
  JsonDocument out;
  out["ok"] = true;
  out["ip"] = ip;
  out["webUrl"] = base + "/";
  out["apiBase"] = base + "/api/v1";
  out["configApiBase"] = base + "/api/v1/config";
  out["skillBase"] = base + "/skills";
  out["skillUrl"] = base + "/skills/esp32-sms-forwarder/SKILL.md";
  out["healthUrl"] = base + "/api/health";
  out["wifiConnected"] = WiFi.isConnected();
  out["mode"] = wifiModeName();
  out["firmware"] = Ota::version();
  out["deviceName"] = WifiManager::deviceName();
  String payload;
  serializeJson(out, payload);
  request->send(200, "application/json", payload);
}
