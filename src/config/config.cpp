#include "config.h"
#include "push_snapshot_codec.h"
#include <freertos/semphr.h>
#include <memory>
#include <new>
#include "common/nvs_helper.h"
#include <Preferences.h>
#include <ArduinoJson.h>
#include "../logger/logger.h"
#include <time.h>

static constexpr char kNvsSmsConfig[] = "sms_config";
static constexpr char kNvsRebootCfg[] = "reboot_cfg";

static String trimStr(const String& s) {
  String r = s;
  r.trim();
  return r;
}

Config config;
RebootSchedule rebootSchedule;

namespace {
using namespace PushSnapshotFormat;
constexpr char kPushKey[] = "pushV2";
constexpr char kPushSeen[] = "pushV2Seen";
SemaphoreHandle_t pushMutex;
uint32_t pushVersion = 0;
struct PushLock {
  PushLock() { if (pushMutex) xSemaphoreTake(pushMutex, portMAX_DELAY); }
  ~PushLock() { if (pushMutex) xSemaphoreGive(pushMutex); }
};

bool copyChannel(const PushChannel& in, PushChannel& out) {
  out = in;
  return in.name.length() == out.name.length() && in.url.length() == out.url.length() &&
      in.key1.length() == out.key1.length() && in.key2.length() == out.key2.length() &&
      in.customBody.length() == out.customBody.length() &&
      in.barkDeviceKey.length() == out.barkDeviceKey.length() &&
      in.barkGroup.length() == out.barkGroup.length();
}

void publish(PushConfiguration& source) {
  for (int i = 0; i < MAX_PUSH_CHANNELS; ++i) config.pushChannels[i] = std::move(source.channels[i]);
  config.pushCount = source.count;
  config.pushStrategy = source.strategy;
  pushVersion = source.revision;
}

bool persist(Preferences& prefs, const PushConfiguration& cfg, uint32_t revision) {
  std::unique_ptr<uint8_t[]> payload(new (std::nothrow) uint8_t[MaxBytes]);
  if (!payload) return false;
  Writer output(payload.get(), MaxBytes);
  if (!encode(output, cfg, revision)) return false;
  const bool ok = prefs.putBytes(kPushKey, payload.get(), output.size) == output.size;
  memset(payload.get(), 0, output.size);
  return ok;
}

// Source stays available for rollback and is not read after a v2 commit.
void loadPush(Preferences& prefs) {
  std::unique_ptr<PushConfiguration> snapshot(new (std::nothrow) PushConfiguration{});
  if (!snapshot) {
    for (auto& ch : config.pushChannels) ch.enabled = false;
    return;
  }
  if (prefs.isKey(kPushKey) || prefs.getBool(kPushSeen, false)) {
    const size_t len = prefs.getBytesLength(kPushKey);
    std::unique_ptr<uint8_t[]> bytes(len && len <= MaxBytes ? new (std::nothrow) uint8_t[len] : nullptr);
    if (bytes && prefs.getBytes(kPushKey, bytes.get(), len) == len) {
      Reader input(bytes.get(), len);
      const bool valid = decode(input, *snapshot);
      memset(bytes.get(), 0, len);
      if (valid) {
        if (!prefs.getBool(kPushSeen, false)) prefs.putBool(kPushSeen, true);
        publish(*snapshot);
        return;
      }
    }
    // A present but unreadable record must not reactivate old destinations.
    for (auto& ch : config.pushChannels) ch.enabled = false;
    LOG("CFG", "推送配置无法读取，已暂停推送");
    return;
  }

  const String legacyKey = prefs.getString("barkDeviceKey", "");
  const String legacyGroup = prefs.getString("barkGroup", "");
  const uint32_t ttl = prefs.getUInt("barkTtl", 0);
  unsigned migrationCount = 0;
  for (int i = 0; i < config.pushCount; ++i) {
    auto& ch = config.pushChannels[i];
    if (inheritLegacy(ch, legacyKey, legacyGroup, ttl)) ++migrationCount;
    if (!copyChannel(ch, snapshot->channels[i])) return;
  }
  snapshot->count = config.pushCount;
  snapshot->strategy = config.pushStrategy;
  if (persist(prefs, *snapshot, 1)) {
    prefs.putBool(kPushSeen, true);
    pushVersion = 1;
    LOG("CFG", "独立 Bark 通道配置已迁移，旧配置保留用于回退（通道数 %u）", migrationCount);
  } else {
    // Preserve pre-upgrade service and data, but prohibit remapping while NVS is full.
    LOG("CFG", "无法提交推送配置迁移，保留旧通道且禁止更改");
  }
}
} // namespace

bool ConfigStore::snapshotPush(PushConfiguration& out) {
  PushLock lock;
  out.count = config.pushCount;
  out.strategy = config.pushStrategy;
  out.revision = pushVersion;
  for (int i = 0; i < out.count; ++i)
    if (!copyChannel(config.pushChannels[i], out.channels[i])) return false;
  return true;
}

bool ConfigStore::snapshotPushChannel(int index, PushChannel& out, uint32_t expectedRevision) {
  PushLock lock;
  return (!expectedRevision || expectedRevision == pushVersion) &&
      index >= 0 && index < config.pushCount && index < MAX_PUSH_CHANNELS &&
      copyChannel(config.pushChannels[index], out);
}

uint32_t ConfigStore::pushRevision() {
  PushLock lock;
  return pushVersion;
}

void ConfigStore::pushTotals(int& saved, int& enabled) {
  PushLock lock;
  saved = config.pushCount;
  enabled = 0;
  for (int i = 0; i < saved && i < MAX_PUSH_CHANNELS; ++i)
    if (config.pushChannels[i].enabled) ++enabled;
}

bool ConfigStore::isOfficialBark(const PushChannel& ch) {
  return official(static_cast<unsigned>(ch.type), ch.url.c_str());
}

bool ConfigStore::validBarkKey(const String& key) {
  return strlen(key.c_str()) == key.length() && token(key.c_str());
}

bool ConfigStore::savePush(const PushConfiguration& candidate) {
  PushLock lock;
  if (!candidate.revision || candidate.revision != pushVersion ||
      candidate.count < 1 || candidate.count > MAX_PUSH_CHANNELS) return false;
  // Avoid updating runtime if the NVS commit fails or publishing takes an allocation.
  std::unique_ptr<PushConfiguration> copy(new (std::nothrow) PushConfiguration{});
  if (!copy) return false;
  copy->strategy = candidate.strategy;
  copy->count = candidate.count;
  copy->revision = nextRevision(pushVersion);
  for (int i = 0; i < copy->count; ++i)
    if (!copyChannel(candidate.channels[i], copy->channels[i])) return false;
  NvsScope p(kNvsSmsConfig, false);
  if (!p.ok() || !persist(p.p(), *copy, copy->revision)) return false;
  publish(*copy);
  return true;
}


void ConfigStore::load() {
  if (!pushMutex) pushMutex = xSemaphoreCreateMutex();
  PushLock lock;
  pushVersion = 0;
  NvsScope p(kNvsSmsConfig, false);
  if (!p.ok()) {
    LOG("CFG", "NVS 打开失败");
    return;
  }
  auto& prefs = p.p();

  config.adminPhone = prefs.isKey("adminPhone") ? prefs.getString("adminPhone", "") : "";
  config.webUser    = prefs.isKey("webUser")    ? prefs.getString("webUser", DEFAULT_WEB_USER) : DEFAULT_WEB_USER;
  config.webPass    = prefs.isKey("webPass")    ? prefs.getString("webPass", DEFAULT_WEB_PASS) : DEFAULT_WEB_PASS;

  // 旧 NVS 没有选网字段。已有配置的板子迁移为当前实测可稳定收短信的
  // CelcomDigi(50219) 手动锁定，避免升级后悄悄切到自动选网导致漏收短信；
  // 全新设备则默认自动选网。
  if (prefs.isKey("mobAuto")) {
    config.mobileAutoOperator = prefs.getBool("mobAuto", true);
    config.mobileOperator     = prefs.getString("mobOp", "");
    config.mobileOperatorName = prefs.getString("mobOpName", "");
  } else if (prefs.isKey("webUser") || prefs.isKey("pushCount") ||
             prefs.isKey("wifiCount") || prefs.isKey("wifiSsid")) {
    config.mobileAutoOperator = false;
    config.mobileOperator     = "50219";
    config.mobileOperatorName = "CelcomDigi";
  } else {
    config.mobileAutoOperator = true;
    config.mobileOperator     = "";
    config.mobileOperatorName = "";
  }

  config.pushCount = prefs.isKey("pushCount") ? (int)prefs.getUChar("pushCount", 5) : 5;
  config.pushCount = constrain(config.pushCount, 1, MAX_PUSH_CHANNELS);

  for (int i = 0; i < MAX_PUSH_CHANNELS; i++) {
    String prefix = "push" + String(i);
    auto& ch = config.pushChannels[i];
    ch.enabled    = prefs.getBool((prefix + "en").c_str(), false);
    ch.type       = (PushType)prefs.getUChar((prefix + "type").c_str(), PUSH_TYPE_POST_JSON);
    ch.url        = prefs.isKey((prefix + "url").c_str())  ? prefs.getString((prefix + "url").c_str(),  "")                    : "";
    ch.name       = prefs.isKey((prefix + "name").c_str()) ? prefs.getString((prefix + "name").c_str(), "通道" + String(i + 1)) : "通道" + String(i + 1);
    ch.key1       = prefs.isKey((prefix + "k1").c_str())   ? prefs.getString((prefix + "k1").c_str(),   "")                    : "";
    ch.key2       = prefs.isKey((prefix + "k2").c_str())   ? prefs.getString((prefix + "k2").c_str(),   "")                    : "";
    ch.customBody = prefs.isKey((prefix + "body").c_str()) ? prefs.getString((prefix + "body").c_str(), "")                    : "";
    ch.retryOnFail = prefs.getBool((prefix + "retry").c_str(), false);
  }

  // Migrate legacy httpUrl into channel 0
  String oldHttpUrl = prefs.isKey("httpUrl") ? prefs.getString("httpUrl", "") : "";
  if (oldHttpUrl.length() > 0 && !config.pushChannels[0].enabled) {
    config.pushChannels[0].enabled = true;
    config.pushChannels[0].url     = oldHttpUrl;
    config.pushChannels[0].type    = prefs.getUChar("barkMode", 0) != 0 ? PUSH_TYPE_BARK : PUSH_TYPE_POST_JSON;
    config.pushChannels[0].name    = "迁移通道";
    LOG("CFG", "已迁移旧HTTP配置到推送通道1");
  }

  config.simNotifyEnabled = prefs.isKey("simNotify") ? prefs.getBool("simNotify", false) : false;
  config.dataTraffic      = prefs.getBool("dataTraffic", false);
  config.logFileEnabled   = prefs.isKey("logFile") ? prefs.getBool("logFile", false) : false;
  config.atBridgeEnabled  = prefs.isKey("atBridge") ? prefs.getBool("atBridge", false) : false;
  config.thinModeEnabled  = prefs.isKey("thinMode") ? prefs.getBool("thinMode", false) : false;

  if (prefs.isKey("wifiCount")) {
    config.wifiCount = constrain((int)prefs.getUChar("wifiCount", 0), 0, MAX_WIFI_ENTRIES);
    for (int i = 0; i < config.wifiCount; i++) {
      String ks = "wifi" + String(i) + "ssid";
      String kp = "wifi" + String(i) + "pass";
      config.wifiList[i].ssid     = prefs.isKey(ks.c_str()) ? prefs.getString(ks.c_str(), "") : "";
      config.wifiList[i].password = prefs.isKey(kp.c_str()) ? prefs.getString(kp.c_str(), "") : "";
    }
  } else {
    String legacySsid = prefs.isKey("wifiSsid") ? prefs.getString("wifiSsid", "") : "";
    String legacyPass = prefs.isKey("wifiPass") ? prefs.getString("wifiPass",  "") : "";
    if (legacySsid.length() > 0) {
      config.wifiList[0].ssid     = legacySsid;
      config.wifiList[0].password = legacyPass;
      config.wifiCount = 1;
      LOG("CFG", "已迁移旧单WiFi配置到wifiList[0]");
    } else {
      config.wifiCount = 0;
    }
  }

  config.pushStrategy = (PushStrategy)(prefs.isKey("pushStrategy") ? prefs.getUChar("pushStrategy", 0) : 0);
  if (config.pushStrategy != PUSH_STRATEGY_FAILOVER) config.pushStrategy = PUSH_STRATEGY_BROADCAST;
  loadPush(prefs);
  config.remark       = prefs.isKey("remark") ? prefs.getString("remark", "") : "";

  config.blacklistCount = constrain(prefs.getInt("blCount", 0), 0, MAX_BLACKLIST_ENTRIES);
  for (int i = 0; i < config.blacklistCount; i++) {
    config.blacklist[i] = prefs.getString(("bl" + String(i)).c_str(), "");
  }

  LOG("CFG", "配置已加载");
}

void ConfigStore::save() {
  if (config.webUser.length() == 0) {
    config.webUser = DEFAULT_WEB_USER;
  }
  if (config.webPass.length() == 0) {
    config.webPass = DEFAULT_WEB_PASS;
  }
  config.wifiCount      = constrain(config.wifiCount, 0, MAX_WIFI_ENTRIES);
  config.blacklistCount = constrain(config.blacklistCount, 0, MAX_BLACKLIST_ENTRIES);
  NvsScope p(kNvsSmsConfig, false);
  if (!p.ok()) {
    return;
  }
  auto& prefs = p.p();

  prefs.putString("adminPhone", trimStr(config.adminPhone));
  prefs.putString("webUser",    trimStr(config.webUser));
  prefs.putString("webPass",    trimStr(config.webPass));
  prefs.putBool("mobAuto", config.mobileAutoOperator);
  prefs.putString("mobOp", trimStr(config.mobileOperator));
  prefs.putString("mobOpName", trimStr(config.mobileOperatorName).substring(0, 48));

  // Push settings are committed by savePush(); leave rollback keys untouched.

  prefs.putBool("simNotify",   config.simNotifyEnabled);
  prefs.putBool("dataTraffic", config.dataTraffic);
  prefs.putBool("logFile",     config.logFileEnabled);
  prefs.putBool("atBridge",    config.atBridgeEnabled);
  prefs.putBool("thinMode",    config.thinModeEnabled);

  prefs.putUChar("wifiCount", (uint8_t)config.wifiCount);
  for (int i = 0; i < config.wifiCount; i++) {
    // SSID 和密码都可能合法地包含首尾空格，不能 trim。
    prefs.putString(("wifi" + String(i) + "ssid").c_str(), config.wifiList[i].ssid);
    prefs.putString(("wifi" + String(i) + "pass").c_str(), config.wifiList[i].password);
  }

  prefs.putString("remark", trimStr(config.remark).substring(0, 64));

  prefs.putInt("blCount", config.blacklistCount);
  for (int i = 0; i < config.blacklistCount; i++) {
    prefs.putString(("bl" + String(i)).c_str(), trimStr(config.blacklist[i]));
  }

  LOG("CFG", "配置已保存");
}

void ConfigStore::loadReboot(RebootSchedule& sched) {
  NvsScope p(kNvsRebootCfg, true);
  if (!p.ok()) {
    return;
  }
  sched.enabled   = p->getBool("rb_enabled", false);
  sched.mode      = p->getUChar("rb_mode", 0);
  sched.hour      = p->getUChar("rb_hour", 3);
  sched.minute    = p->getUChar("rb_minute", 0);
  sched.intervalH = p->getUShort("rb_interval", 24);
}

void ConfigStore::saveReboot(const RebootSchedule& sched) {
  RebootSchedule n = sched;
  if (n.mode > 1)    { n.mode = 0; }
  if (n.hour > 23)   { n.hour = 23; }
  if (n.minute > 59) { n.minute = 59; }
  n.intervalH = constrain((int)n.intervalH, 1, 168);

  NvsScope p(kNvsRebootCfg, false);
  if (!p.ok()) {
    return;
  }
  p->putBool("rb_enabled",    n.enabled);
  p->putUChar("rb_mode",      n.mode);
  p->putUChar("rb_hour",      n.hour);
  p->putUChar("rb_minute",    n.minute);
  p->putUShort("rb_interval", n.intervalH);
}

void ConfigStore::rebootTick() {
  if (!rebootSchedule.enabled) {
    return;
  }

  if (rebootSchedule.mode == 1) {
    if ((millis() / 3600000UL) >= rebootSchedule.intervalH) {
      LOG("CFG", "定时重启触发（间隔模式）");
      ESP.restart();
    }
    return;
  }

  time_t now = time(nullptr);
  if (now < 100000) {
    static unsigned long lastWarn = 0;
    if (millis() - lastWarn >= 60000) {
      lastWarn = millis();
      LOG("CFG", "定时重启：NTP未同步，跳过检查");
    }
    return;
  }

  static uint32_t lastRebootEpoch = 0;
  static bool lastRebootLoaded = false;
  if (!lastRebootLoaded) {
    lastRebootEpoch = Nvs::getUInt(kNvsRebootCfg, "rb_last_epoch", 0);
    lastRebootLoaded = true;
  }

  struct tm t;
  localtime_r(&now, &t);
  struct tm trigger = t;
  trigger.tm_hour = rebootSchedule.hour;
  trigger.tm_min  = rebootSchedule.minute;
  trigger.tm_sec  = 0;
  time_t triggerEpoch = mktime(&trigger);

  if (now >= triggerEpoch && now < triggerEpoch + 60 && lastRebootEpoch < (uint32_t)triggerEpoch) {
    Nvs::putUInt(kNvsRebootCfg, "rb_last_epoch", (uint32_t)now);
    LOG("CFG", "定时重启触发（每日模式）");
    ESP.restart();
  }
}

void ConfigStore::reset() {
  PushLock lock;
  pushVersion = 0;
  Nvs::clearNamespace(kNvsSmsConfig);
  Nvs::clearNamespace(kNvsRebootCfg);

  config = Config{};
  config.webUser   = DEFAULT_WEB_USER;
  config.webPass   = DEFAULT_WEB_PASS;
  config.mobileAutoOperator = true;
  config.mobileOperator     = "";
  config.mobileOperatorName = "";
  config.pushCount = 5;
  for (int i = 0; i < MAX_PUSH_CHANNELS; i++) {
    config.pushChannels[i].name = "通道" + String(i + 1);
    config.pushChannels[i].type = PUSH_TYPE_POST_JSON;
  }
  config.wifiCount = 1;
  config.wifiList[0] = WifiEntry{"", ""};

  rebootSchedule = RebootSchedule{};
  rebootSchedule.hour      = 3;
  rebootSchedule.intervalH = 24;

  LOG("CFG", "配置已重置为出厂默认值");
}

bool ConfigStore::isPushChannelValid(const PushChannel& ch) {
  if (!ch.enabled) {
    return false;
  }
  switch (ch.type) {
    case PUSH_TYPE_BARK:
      return ch.url.length() > 0 && (!isOfficialBark(ch) || ch.barkDeviceKey.length() > 0);
    case PUSH_TYPE_POST_JSON:
    case PUSH_TYPE_GET:
    case PUSH_TYPE_DINGTALK:
    case PUSH_TYPE_FEISHU:
    case PUSH_TYPE_CUSTOM:
    case PUSH_TYPE_WECHAT_WORK:
    case PUSH_TYPE_SMS:
      return ch.url.length() > 0;
    case PUSH_TYPE_PUSHPLUS:
    case PUSH_TYPE_SERVERCHAN:
      return ch.key1.length() > 0;
    case PUSH_TYPE_GOTIFY:
      return ch.url.length() > 0 && ch.key1.length() > 0;
    case PUSH_TYPE_TELEGRAM:
      return ch.key1.length() > 0 && ch.key2.length() > 0;
    default:
      return false;
  }
}

bool ConfigStore::isValid() {
  PushLock lock;
  for (int i = 0; i < config.pushCount; i++) {
    if (isPushChannelValid(config.pushChannels[i])) {
      return true;
    }
  }
  return false;
}

void ConfigStore::toJson(JsonDocument& doc) {
  PushLock lock;
  JsonObject general          = doc["general"].to<JsonObject>();
  general["adminPhone"]       = config.adminPhone;
  general["webUser"]          = config.webUser;
  general["webPass"]          = config.webPass;
  general["mobileAutoOperator"] = config.mobileAutoOperator;
  general["mobileOperator"]     = config.mobileOperator;
  general["mobileOperatorName"] = config.mobileOperatorName;
  general["simNotifyEnabled"] = config.simNotifyEnabled;
  general["dataTraffic"]      = config.dataTraffic;
  general["logFileEnabled"]   = config.logFileEnabled;
  general["atBridgeEnabled"]  = config.atBridgeEnabled;
  general["thinModeEnabled"]  = config.thinModeEnabled;
  general["pushStrategy"]     = (int)config.pushStrategy;
  general["remark"]           = config.remark;

  JsonArray wifiArr = doc["wifiList"].to<JsonArray>();
  for (int i = 0; i < config.wifiCount; i++) {
    JsonObject we = wifiArr.add<JsonObject>();
    we["ssid"] = config.wifiList[i].ssid;
    we["pass"] = config.wifiList[i].password;
  }

  JsonArray channels = doc["pushChannels"].to<JsonArray>();
  for (int i = 0; i < config.pushCount; i++) {
    JsonObject ch     = channels.add<JsonObject>();
    auto& src         = config.pushChannels[i];
    ch["enabled"]     = src.enabled;
    ch["type"]        = (int)src.type;
    ch["name"]        = src.name;
    ch["url"]         = src.url;
    ch["key1"]        = src.key1;
    ch["key2"]        = src.key2;
    ch["customBody"]  = src.customBody;
    ch["retryOnFail"] = src.retryOnFail;
  }

  JsonArray bl = doc["blacklist"].to<JsonArray>();
  for (int i = 0; i < config.blacklistCount; i++) {
    bl.add(config.blacklist[i]);
  }

  JsonObject reboot   = doc["reboot"].to<JsonObject>();
  reboot["enabled"]   = rebootSchedule.enabled;
  reboot["mode"]      = (int)rebootSchedule.mode;
  reboot["hour"]      = (int)rebootSchedule.hour;
  reboot["minute"]    = (int)rebootSchedule.minute;
  reboot["intervalH"] = (int)rebootSchedule.intervalH;
}

void ConfigStore::fromJson(JsonDocument& doc) {
  if (doc["general"].is<JsonObject>()) {
    JsonObject g            = doc["general"].as<JsonObject>();
    config.adminPhone       = g["adminPhone"]       | config.adminPhone;
    config.webUser          = g["webUser"]          | config.webUser;
    config.webPass          = g["webPass"]          | config.webPass;
    config.mobileAutoOperator = g["mobileAutoOperator"] | config.mobileAutoOperator;
    if (g["mobileOperator"].is<const char*>()) {
      config.mobileOperator = String(g["mobileOperator"].as<const char*>()).substring(0, 8);
    }
    if (g["mobileOperatorName"].is<const char*>()) {
      config.mobileOperatorName = String(g["mobileOperatorName"].as<const char*>()).substring(0, 48);
    }
    config.simNotifyEnabled = g["simNotifyEnabled"] | config.simNotifyEnabled;
    config.dataTraffic      = g["dataTraffic"]      | config.dataTraffic;
    config.logFileEnabled   = g["logFileEnabled"]   | config.logFileEnabled;
    config.atBridgeEnabled  = g["atBridgeEnabled"]  | config.atBridgeEnabled;
    config.thinModeEnabled  = g["thinModeEnabled"]  | config.thinModeEnabled;
    if (g["remark"].is<const char*>()) {
      config.remark = String(g["remark"].as<const char*>()).substring(0, 64);
    }
  }

  if (doc["wifiList"].is<JsonArray>()) {
    int wCount = 0;
    for (JsonVariant v : doc["wifiList"].as<JsonArray>()) {
      if (!v.is<JsonObject>() || wCount >= MAX_WIFI_ENTRIES) {
        continue;
      }
      JsonObject we = v.as<JsonObject>();
      String ssid = we["ssid"] | String("");
      if (ssid.length() == 0) {
        continue;
      }
      config.wifiList[wCount].ssid     = ssid;
      config.wifiList[wCount].password = we["pass"] | we["password"] | String("");
      wCount++;
    }
    config.wifiCount = wCount;
  }

  // Push import is validated and persisted atomically by the import controller.

  if (doc["blacklist"].is<JsonArray>()) {
    int count = 0;
    for (JsonVariant v : doc["blacklist"].as<JsonArray>()) {
      if (count >= MAX_BLACKLIST_ENTRIES) {
        break;
      }
      config.blacklist[count++] = v.as<String>();
    }
    config.blacklistCount = count;
  }

  if (doc["reboot"].is<JsonObject>()) {
    JsonObject r = doc["reboot"].as<JsonObject>();
    rebootSchedule.enabled   = r["enabled"]   | rebootSchedule.enabled;
    rebootSchedule.mode      = r["mode"]      | rebootSchedule.mode;
    rebootSchedule.hour      = r["hour"]      | rebootSchedule.hour;
    rebootSchedule.minute    = r["minute"]    | rebootSchedule.minute;
    rebootSchedule.intervalH = r["intervalH"] | rebootSchedule.intervalH;
  }
}

void ConfigStore::insertWifiFirst(const String& ssid, const String& pass) {
  String s = trimStr(ssid);
  String p = trimStr(pass);
  if (s.length() == 0) {
    return;
  }

  int dupIdx = -1;
  for (int i = 0; i < config.wifiCount; i++) {
    if (config.wifiList[i].ssid == s) {
      dupIdx = i;
      break;
    }
  }
  if (dupIdx >= 0) {
    for (int i = dupIdx; i < config.wifiCount - 1; i++) {
      config.wifiList[i] = config.wifiList[i + 1];
    }
    config.wifiCount--;
  }

  int newCount = min(config.wifiCount + 1, MAX_WIFI_ENTRIES);
  for (int i = newCount - 1; i > 0; i--) {
    config.wifiList[i] = config.wifiList[i - 1];
  }
  config.wifiList[0].ssid     = s;
  config.wifiList[0].password = p;
  config.wifiCount = newCount;
  save();
  LOG("CFG", "WiFi已插入首位: %s，列表共 %d 条", s.c_str(), config.wifiCount);
}
