#include "status.h"
#include "config/config.h"
#include "sim/sim.h"
#include "sms/sms_store.h"
#include "sim/at_bridge.h"
#include "time/time_sync.h"
#include "ota/ota_manager.h"
#include <AsyncJson.h>
#include <ArduinoJson.h>
#include <WiFi.h>

static const char* simStateLabel(SimState s) {
  switch (s) {
    case SIM_UNKNOWN:      return "未检测";
    case SIM_NOT_INSERTED: return "未插入";
    case SIM_NOT_READY:    return "已插入，未就绪";
    case SIM_INITIALIZING: return "初始化中";
    case SIM_READY:        return "就绪";
    case SIM_INIT_FAILED:  return "初始化失败";
    default:               return "未知";
  }
}

void statusController(AsyncWebServerRequest* request) {
  AsyncJsonResponse* resp = new AsyncJsonResponse();
  JsonObject root = resp->getRoot();

  IPAddress localIp = WiFi.localIP();
  root["ip"]            = (localIp == IPAddress(0, 0, 0, 0)) ? WiFi.softAPIP().toString() : localIp.toString();
  root["wifiConnected"] = WiFi.isConnected();
  root["ssid"]          = WiFi.SSID();
  root["rssi"]          = WiFi.isConnected() ? WiFi.RSSI() : 0;
  root["configValid"]   = ConfigStore::isValid();
  root["timeSynced"]    = TimeSync::isSynced();
  root["uptime"]        = millis() / 1000;
  root["firmware"]      = Ota::version();

  SimState ss = Sim::state();
  root["simState"]      = (int)ss;
  root["simStateLabel"] = simStateLabel(ss);
  root["carrier"]       = Sim::carrier();
  root["signal"]        = Sim::signal();
  root["operatorCode"]  = Sim::operatorCode();
  root["operatorMode"]  = Sim::operatorMode();

  // USB AT 透传模式：active() 反映实际运行态，atBridgeEnabled 反映配置态。
  // 两者不一致说明改了配置但还没重启。
  root["atBridge"]        = AtBridge::active();
  root["atBridgeEnabled"] = config.atBridgeEnabled;
  // 短信消费归属：瘦模式下本固件不消费入站短信，交由外部系统轮询取走。
  root["thinMode"]        = config.thinModeEnabled;

  // Only the dashboard needs filesystem stats. Do not load SMS text or channel secrets.
  if (request->hasParam("overview") && request->getParam("overview")->value() == "1") {
    int enabled = 0;
    int saved = 0;
    ConfigStore::pushTotals(saved, enabled);
    root["pushEnabled"] = enabled;
    root["pushCount"] = saved;
    root["ready"] = (ss == SIM_READY);
    root["autoSelect"] = config.mobileAutoOperator;
    root["lockedOperator"] = config.mobileOperator;
    root["lockedOperatorName"] = config.mobileOperatorName;
    const auto stats = SmsStore::stats();
    if (stats.fsTotal) {
      JsonObject storage = root["storage"].to<JsonObject>();
      storage["count"] = stats.count;
      storage["freeBytes"] = stats.fsFree;
      storage["reserveBytes"] = stats.reserveBytes;
      storage["canStore"] = stats.canStore;
    }
  }
  resp->addHeader("Cache-Control", "no-store");
  resp->setLength();
  request->send(resp);
}
