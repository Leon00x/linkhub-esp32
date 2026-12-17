#include "save.h"
#include "../http_server.h"
#include "../json_response.h"
#include "config/config.h"
#include "config/push_snapshot_codec.h"
#include <memory>
#include <new>
#include "wifi/wifi_manager.h"
#include "../../logger/logger.h"
#include <ArduinoJson.h>
#include <WiFi.h>

namespace {
const String& field(AsyncWebServerRequest* req, const String& name) {
  static const String empty;
  const auto* param = req->getParam(name, true);
  return param ? param->value() : empty;
}

bool decimal(const String& value, uint32_t& out) {
  if (!value.length() || value.length() > 10) return false;
  uint64_t n = 0;
  for (unsigned i = 0; i < value.length(); ++i) {
    const char c = value[i];
    if (c < '0' || c > '9') return false;
    n = n * 10 + (c - '0');
  }
  if (n > UINT32_MAX) return false;
  out = static_cast<uint32_t>(n);
  return true;
}

void savePushForm(AsyncWebServerRequest* req) {
  uint32_t revision = 0, count = 0, strategy = 0;
  if (!decimal(field(req, "pushRevision"), revision) || !revision ||
      !decimal(field(req, "pushCount"), count) || !count || count > MAX_PUSH_CHANNELS ||
      !decimal(field(req, "pushStrategy"), strategy) || strategy > 1) {
    return JsonResp::err(req, 409, "请刷新推送配置后重试");
  }
  std::unique_ptr<PushConfiguration> previous(new (std::nothrow) PushConfiguration{});
  std::unique_ptr<PushConfiguration> next(new (std::nothrow) PushConfiguration{});
  if (!previous || !next || !ConfigStore::snapshotPush(*previous))
    return JsonResp::err(req, 503, "推送配置暂不可用");
  if (previous->revision != revision) return JsonResp::err(req, 409, "推送配置已变更，请重新加载");
  next->revision = revision;
  next->count = count;
  next->strategy = static_cast<PushStrategy>(strategy);
  uint16_t used = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const String prefix = "push" + String(i);
    auto& ch = next->channels[i];
    uint32_t type = 0;
    if (!decimal(field(req, prefix + "type"), type) || type < PUSH_TYPE_POST_JSON || type > PUSH_TYPE_SMS)
      return JsonResp::err(req, 400, "通道类型无效");
    ch.type = static_cast<PushType>(type);
    ch.enabled = req->hasParam(prefix + "en", true);
    ch.retryOnFail = req->hasParam(prefix + "retry", true);
    ch.name = field(req, prefix + "name");
    ch.url = field(req, prefix + "url");
    ch.key1 = field(req, prefix + "key1");
    ch.key2 = field(req, prefix + "key2");
    ch.customBody = field(req, prefix + "body");
    ch.name.trim();
    ch.url.trim();
    ch.key1.trim();
    ch.key2.trim();
    if (!ch.name.length()) ch.name = "通道" + String(i + 1);

    uint32_t oldIndex = 0;
    const bool hasOrigin = req->hasParam(prefix + "oldIndex", true);
    if (hasOrigin && (!decimal(field(req, prefix + "oldIndex"), oldIndex) ||
        oldIndex >= MAX_PUSH_CHANNELS ||
        !PushSnapshotFormat::claimOrigin(static_cast<int>(oldIndex), previous->count, used))) {
      return JsonResp::err(req, 409, "推送通道引用过期或重复，请重新加载");
    }
    const bool hasKeyInput = req->hasParam(prefix + "barkDeviceKey", true);
    const bool hasClear = req->hasParam(prefix + "barkClearKey", true);
    if (ConfigStore::isOfficialBark(ch)) {
      String key = field(req, prefix + "barkDeviceKey");
      key.trim();
      const bool canRetain = PushSnapshotFormat::canRetainOfficial(ch, hasOrigin, previous->channels[oldIndex]);
      if (hasClear && (field(req, prefix + "barkClearKey") != "1" || !canRetain || key.length()))
        return JsonResp::err(req, 400, "无法同时清除和替换 Bark Device Key");
      if (key.length() && !ConfigStore::validBarkKey(key))
        return JsonResp::err(req, 400, "Bark Device Key 格式无效");
      if (key.length()) ch.barkDeviceKey = key;
      else if (!hasClear && canRetain) ch.barkDeviceKey = previous->channels[oldIndex].barkDeviceKey;
      if (ch.enabled && !ch.barkDeviceKey.length())
        return JsonResp::err(req, 422, "请为每个启用的官方 Bark 通道设置自己的 Device Key");
      ch.barkGroup = req->hasParam(prefix + "barkGroup", true)
          ? field(req, prefix + "barkGroup") : (canRetain ? previous->channels[oldIndex].barkGroup : String());
      ch.barkGroup.trim();
      ch.barkTtl = canRetain ? previous->channels[oldIndex].barkTtl : 0;
      if (req->hasParam(prefix + "barkTtl", true)) {
        const auto& text = field(req, prefix + "barkTtl");
        if (!text.length()) ch.barkTtl = 0;
        else if (!decimal(text, ch.barkTtl) || ch.barkTtl > PushSnapshotFormat::MaxTtl)
          return JsonResp::err(req, 400, "Bark TTL 无效");
      }
      if (ch.barkGroup.length() > 32) return JsonResp::err(req, 400, "Bark 分组不能超过 32 字节");
    } else if (hasKeyInput || hasClear || req->hasParam(prefix + "barkGroup", true) ||
               req->hasParam(prefix + "barkTtl", true)) {
      return JsonResp::err(req, 400, "Device Key 只能用于官方 Bark 通道");
    }
    if (ch.enabled && !ConfigStore::isPushChannelValid(ch))
      return JsonResp::err(req, 422, "请补全已启用通道的配置");
  }

  if (!ConfigStore::savePush(*next))
    return JsonResp::err(req, 507, "推送配置未保存；请检查存储空间或重新加载");
  JsonResp::ok(req, "推送配置已保存");
}
} // namespace

void saveController(AsyncWebServerRequest* request) {
  if (request->hasParam("pushCount", true)) return savePushForm(request);
  // ── 各字段仅在参数实际出现时才覆盖，否则保留当前值（partial-update 语义）──

  // webUser：参数存在且非空才更新，否则保留
  if (request->hasParam("webUser", true)) {
    String v = request->getParam("webUser", true)->value();
    config.webUser = (v.length() > 0) ? v : DEFAULT_WEB_USER;
  }
  // webPass：只有非空时才更新（空 = 不修改密码）
  if (request->hasParam("webPass", true)) {
    String v = request->getParam("webPass", true)->value();
    if (v.length() > 0) config.webPass = v;
  }

  if (request->hasParam("adminPhone", true)) config.adminPhone = request->getParam("adminPhone", true)->value();
  if (request->hasParam("remark", true)) {
    config.remark = request->getParam("remark", true)->value().substring(0, 64);
  }

  // 推送表单与系统设置表单已拆成独立页面，各自只覆盖自己负责的字段。
  // 设置页通过 formSection=settings 明确提交功能开关；推送页只有 pushCount，
  // 不再误清空 SIM 通知、日志、瘦模式、AT 透传等开关。
  bool hasSettingsForm = request->hasParam("formSection", true) &&
                         request->getParam("formSection", true)->value() == "settings";
  if (hasSettingsForm) {
    config.simNotifyEnabled = request->hasParam("simNotifyEnabled", true);
    config.dataTraffic       = request->hasParam("dataTraffic",      true);
    config.logFileEnabled    = request->hasParam("logFileEnabled",   true);
    config.atBridgeEnabled   = request->hasParam("atBridgeEnabled",  true);
    config.thinModeEnabled   = request->hasParam("thinModeEnabled",  true);
  }

  ConfigStore::save();
  Logger::setStorageEnabled(config.logFileEnabled);
  HttpServer::refreshAuthCredentials();

  LOG("HSAVE", "配置已保存，发送成功响应");

  JsonResp::ok(request, "配置保存成功");

  if (ConfigStore::isValid()) {
    LOG("HSAVE", "配置已更新，设备地址: %s", WifiManager::deviceUrl().c_str());
  }
}

void saveRebootController(AsyncWebServerRequest* request) {
  rebootSchedule.enabled = request->hasParam("rbEnabled", true);
  if (request->hasParam("rbMode", true))
    rebootSchedule.mode = (uint8_t)request->getParam("rbMode", true)->value().toInt();
  if (request->hasParam("rbHour", true))
    rebootSchedule.hour = (uint8_t)constrain(request->getParam("rbHour", true)->value().toInt(), 0, 23);
  if (request->hasParam("rbMinute", true))
    rebootSchedule.minute = (uint8_t)constrain(request->getParam("rbMinute", true)->value().toInt(), 0, 59);
  if (request->hasParam("rbIntervalH", true))
    rebootSchedule.intervalH = (uint16_t)constrain(request->getParam("rbIntervalH", true)->value().toInt(), 1, 168);

  ConfigStore::saveReboot(rebootSchedule);

  LOG("HSAVE", "定时重启配置已保存");

  JsonResp::ok(request, "定时重启配置保存成功");
}
