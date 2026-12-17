#include "mobile.h"
#include "api_v1.h"
#include "http/body_accumulator.h"
#include "http/json_response.h"
#include "sim/sim.h"
#include "sim/sim_dispatcher.h"
#include "../../config/config.h"
#include "../../logger/logger.h"
#include <ArduinoJson.h>
#include <vector>
#include <algorithm>
#include <atomic>
#include <time.h>

namespace {

constexpr unsigned long kOperatorScanTimeoutMs = 180000;
constexpr size_t kOperatorScanRespCap = 4096;

// 0=idle 1=running 2=done 3=error. 单核 ESP32-C3 上写入 payload 后再置完成态，
// async_tcp 轮询只在状态为 done 时读取结果。
std::atomic<int> g_scanState{0};
unsigned long g_scannedAt = 0;
String g_operatorsJson = "[]";
String g_scanError = "";
String g_currentCode = "";
unsigned long g_scanStartedAt = 0;
unsigned long g_scanFinishedAt = 0;
unsigned long g_scanDurationMs = 0;

enum class Apply : uint8_t { Idle, Applying, Registering, Registered, Unverified, Different, Uncertain, Failed };
std::atomic<Apply> g_apply{Apply::Idle};
uint32_t g_applyId = 0;
unsigned long g_applyStarted = 0;
unsigned long g_applyAccepted = 0;
bool g_applyAuto = true;
String g_applyCode, g_applyName, g_applyError;

uint32_t g_applyObserved = 0;
bool g_applyRoaming = false;

bool applyBusy() {
  const auto state = g_apply.load();
  return state == Apply::Applying || state == Apply::Registering;
}

void addApplyStatus(JsonObject out) {
  const auto state = g_apply.load();
  out["id"] = g_applyId;
  out["mode"] = g_applyAuto ? "auto" : "manual";
  if (!g_applyAuto) out["targetOperator"] = g_applyCode;
  out["elapsedMs"] = g_applyId ? millis() - g_applyStarted : 0;
  out["busy"] = state == Apply::Applying || state == Apply::Registering;
  static const char* const labels[] = {"idle","applying","registering","registered","unverified","different","uncertain","failed"};
  out["state"] = labels[static_cast<unsigned>(state)];
  out["saved"] = state == Apply::Registered;
  out["commandAccepted"] = state == Apply::Registering || state == Apply::Registered ||
                           state == Apply::Different || state == Apply::Unverified;
  if (state == Apply::Registered || state == Apply::Different) {
    out["roaming"] = g_applyRoaming;
    const uint32_t actual = g_applyObserved;
    if (actual) {
      char digits[7] = {};
      snprintf(digits, sizeof(digits), "%0*u", int(actual / 1000000u), unsigned(actual % 1000000u));
      out["observedOperator"] = digits;
    }
  }
  if (state == Apply::Failed || state == Apply::Uncertain) out["message"] = g_applyError;
}

void performApply() {
  bool uncertain = false;
  if (!Sim::applyOperatorSelection(g_applyAuto, g_applyCode, g_applyError, uncertain)) {
    g_apply = uncertain ? Apply::Uncertain : Apply::Failed;
    return;
  }
  g_applyAccepted = millis();
  g_apply = Apply::Registering;
  const uint32_t target = g_applyCode.length() * 1000000u + g_applyCode.toInt();
  while (millis() - g_applyAccepted < 110000) {
    const auto sim = Sim::state();
    const auto stat = Sim::lteRegistrationStat();
    const auto plmn = Sim::observedOperatorPlmn();
    if (sim == SIM_READY && (stat == 1 || stat == 5) && (g_applyAuto || plmn)) {
      g_applyObserved = plmn;
      g_applyRoaming = stat == 5;
      if (!g_applyAuto && plmn != target) {
        g_apply = Apply::Different;
        return;
      }
      config.mobileAutoOperator = g_applyAuto;
      if (!g_applyAuto) {
        config.mobileOperator = g_applyCode;
        config.mobileOperatorName = g_applyName;
      }
      ConfigStore::save();
      g_apply = Apply::Registered;
      return;
    }
    if (sim == SIM_INIT_FAILED || sim == SIM_NOT_INSERTED) break;
    vTaskDelay(pdMS_TO_TICKS(500));
  }
  // Leave the last verified persistent configuration intact. No retry, fallback or reboot.
  g_apply = Apply::Unverified;
}

void mobileApplyTask(void*) {
  performApply();
  vTaskDelete(nullptr);
}

const char* simStateLabel(SimState s) {
  switch (s) {
    case SIM_UNKNOWN:      return "未检测";
    case SIM_NOT_INSERTED: return "未插卡";
    case SIM_NOT_READY:    return "已插卡，未就绪";
    case SIM_INITIALIZING: return "初始化中";
    case SIM_READY:        return "已就绪";
    case SIM_INIT_FAILED:  return "初始化失败";
    default:               return "未知";
  }
}

bool allDigits(const String& s) {
  if (s.length() == 0) return false;
  for (unsigned int i = 0; i < s.length(); i++) {
    if (!isDigit(s[i])) return false;
  }
  return true;
}

void splitCsv(const String& input, std::vector<String>& out) {
  out.clear();
  size_t i = 0;
  const size_t n = input.length();
  while (i <= n) {
    while (i < n && (input[i] == ' ' || input[i] == '\t')) i++;
    String field;
    if (i < n && input[i] == '"') {
      i++;
      while (i < n) {
        if (input[i] == '"') {
          if (i + 1 < n && input[i + 1] == '"') {
            field += '"';
            i += 2;
            continue;
          }
          i++;
          break;
        }
        field += input[i++];
      }
      while (i < n && input[i] != ',') i++;
    } else {
      while (i < n && input[i] != ',') field += input[i++];
      field.trim();
    }
    out.push_back(field);
    if (i >= n) break;
    i++;  // skip comma
  }
}

struct OperatorEntry {
  String code;
  String name;
  int    status;
  int    act;
  int    order;
};

bool nameLooksLikeFallback(const String& name, const String& code) {
  if (name.length() == 0) return true;
  if (name == code) return true;
  return name.startsWith("运营商 ");
}

void parseOperatorTuple(const String& tuple, int order, std::vector<OperatorEntry>& list) {
  std::vector<String> f;
  splitCsv(tuple, f);
  if (f.size() < 4) return;

  int status = 1;
  String longName, shortName, code;
  int act = -1;

  if (f.size() >= 5 && f[0].length() <= 1 && allDigits(f[0]) && allDigits(f[3])) {
    status = f[0].toInt();
    longName = f[1];
    shortName = f[2];
    code = f[3];
    if (allDigits(f[4])) act = f[4].toInt();
  } else {
    // 兼容省略 <stat> 的 4 字段形式。
    longName = f[0];
    shortName = f[1];
    int codeIdx = -1;
    for (size_t i = 2; i < f.size(); i++) {
      if (allDigits(f[i]) && f[i].length() >= 5 && f[i].length() <= 6) {
        codeIdx = (int)i;
        break;
      }
    }
    if (codeIdx < 0) return;
    code = f[codeIdx];
    if (codeIdx + 1 < (int)f.size() && allDigits(f[codeIdx + 1])) {
      act = f[codeIdx + 1].toInt();
    }
  }

  if (code.length() < 5 || code.length() > 6 || !allDigits(code)) return;
  if (status < 0 || status > 3) status = 1;

  String name = longName;
  if (name.length() == 0) name = shortName;
  if (name.length() == 0 || name == code) {
    String known = Sim::operatorNameForCode(code);
    name = known.length() > 0 ? known : ("运营商 " + code);
  }

  for (auto& existing : list) {
    if (existing.code == code) {
      if (status == 2) existing.status = 2;
      if (nameLooksLikeFallback(existing.name, existing.code) &&
          !nameLooksLikeFallback(name, code)) {
        existing.name = name;
      }
      if (act > existing.act) existing.act = act;
      return;
    }
  }
  list.push_back(OperatorEntry{code, name, status, act, order});
}

bool parseOperatorList(const String& resp, std::vector<OperatorEntry>& list) {
  int start = resp.indexOf("+COPS:");
  if (start < 0) return false;
  int lineEnd = resp.indexOf('\n', start);
  String body = (lineEnd < 0) ? resp.substring(start + 6)
                              : resp.substring(start + 6, lineEnd);
  body.trim();

  bool inQuotes = false;
  int depth = 0;
  int groupStart = -1;
  int order = 0;
  for (int i = 0; i < (int)body.length(); i++) {
    char c = body[i];
    if (c == '"') {
      inQuotes = !inQuotes;
      continue;
    }
    if (inQuotes) continue;
    if (c == '(') {
      if (depth == 0) groupStart = i + 1;
      depth++;
    } else if (c == ')' && depth > 0) {
      depth--;
      if (depth == 0 && groupStart >= 0) {
        String tuple = body.substring(groupStart, i);
        if (tuple.indexOf('"') >= 0) {
          parseOperatorTuple(tuple, order++, list);
        }
        groupStart = -1;
      }
    }
  }
  return !list.empty();
}

bool runMobileScan() {
  LOG("HMOBILE", "开始扫描附近运营商（AT+COPS=?）");
  String resp;
  bool ok = SimDispatcher::sendCommand("AT+COPS=?", kOperatorScanTimeoutMs,
                                       &resp, false, kOperatorScanRespCap);
  if (!ok) {
    if (resp.indexOf("ERROR") >= 0) {
      g_scanError = "模组拒绝或暂不支持运营商扫描";
    } else {
      g_scanError = "运营商扫描超时，请确认 SIM 已注册后再试";
    }
    g_scanFinishedAt = millis();
    g_scanDurationMs = g_scanFinishedAt - g_scanStartedAt;
    LOG("HMOBILE", "运营商扫描失败: %s", g_scanError.c_str());
    return false;
  }

  std::vector<OperatorEntry> list;
  if (!parseOperatorList(resp, list)) {
    g_scanError = "未解析到运营商列表，请稍后重试";
    g_scanFinishedAt = millis();
    g_scanDurationMs = g_scanFinishedAt - g_scanStartedAt;
    LOG("HMOBILE", "运营商扫描返回无法解析，长度=%u", (unsigned)resp.length());
    return false;
  }

  std::stable_sort(list.begin(), list.end(),
                   [](const OperatorEntry& a, const OperatorEntry& b) {
                     int pa = (a.status == 2) ? 0 : (a.status == 1 ? 1 : (a.status == 0 ? 2 : 3));
                     int pb = (b.status == 2) ? 0 : (b.status == 1 ? 1 : (b.status == 0 ? 2 : 3));
                     if (pa != pb) return pa < pb;
                     return a.order < b.order;
                   });

  JsonDocument out;
  JsonArray arr = out.to<JsonArray>();
  String currentCode = "";
  for (const auto& op : list) {
    JsonObject o = arr.add<JsonObject>();
    o["code"] = op.code;
    o["name"] = op.name;
    o["status"] = op.status;
    o["act"] = op.act;
    o["current"] = (op.status == 2);
    o["available"] = (op.status != 3);
    if (op.status == 2) currentCode = op.code;
  }
  if (currentCode.length() == 0) {
    String cached = Sim::operatorCode();
    if (allDigits(cached)) currentCode = cached;
  }

  g_operatorsJson = "";
  serializeJson(arr, g_operatorsJson);
  g_currentCode = currentCode;
  g_scanFinishedAt = millis();
  g_scanDurationMs = g_scanFinishedAt - g_scanStartedAt;
  const time_t now = time(nullptr);
  g_scannedAt = now > 100000 ? (unsigned long)now : 0;
  LOG("HMOBILE", "运营商扫描完成，共 %u 个，耗时 %lu ms",
      (unsigned)list.size(), g_scanDurationMs);
  return true;
}

void mobileScanTask(void*) {
  // vTaskDelete does not unwind C++ stack objects. Release the scan buffer,
  // operator list and JSON document before publishing the final state.
  const bool success = runMobileScan();
  g_scanState = success ? 2 : 3;
  vTaskDelete(nullptr);
}

void sendRunningScan(AsyncWebServerRequest* request, int status) {
  JsonDocument doc;
  doc["ok"] = true;
  doc["state"] = "running";
  doc["startedAt"] = g_scanStartedAt;
  doc["elapsedMs"] = millis() - g_scanStartedAt;
  doc["timeoutMs"] = kOperatorScanTimeoutMs;
  String body;
  serializeJson(doc, body);
  request->send(status, "application/json", body);
}

}  // namespace

bool mobileOperatorBusy() {
  return g_scanState.load() == 1 || applyBusy();
}

void mobileGetController(AsyncWebServerRequest* request) {
  bool refresh = request->hasParam("refresh") &&
                 request->getParam("refresh")->value() == "1";
  if (refresh && !mobileOperatorBusy() && SimDispatcher::running() && Sim::state() == SIM_READY) {
    Sim::fetchInfo();
  }

  JsonDocument doc;
  doc["ok"] = true;
  SimState st = Sim::state();
  doc["simState"] = (int)st;
  doc["simStateLabel"] = simStateLabel(st);
  doc["ready"] = (st == SIM_READY);
  doc["carrier"] = Sim::carrier();
  doc["signal"] = Sim::signal();
  doc["operatorCode"] = Sim::operatorCode();
  doc["operatorMode"] = Sim::operatorMode();
  doc["operatorAct"] = Sim::operatorAct();
  doc["autoSelect"] = config.mobileAutoOperator;
  doc["lockedOperator"] = config.mobileOperator;
  doc["lockedOperatorName"] = config.mobileOperatorName;
  const int state = g_scanState.load();
  doc["scanState"] = state;
  doc["scanRunning"] = (state == 1);
  addApplyStatus(doc["apply"].to<JsonObject>());
  String body;
  serializeJson(doc, body);
  request->send(200, "application/json", body);
}

void mobileOperatorsController(AsyncWebServerRequest* request) {
  bool start = (request->hasParam("start") &&
                request->getParam("start")->value() == "1") ||
               (request->hasParam("refresh") &&
                request->getParam("refresh")->value() == "1");

  if (start) {
    if (applyBusy()) {
      JsonResp::err(request, 409, "正在应用选网，暂不能扫描");
      return;
    }
    if (g_scanState == 1) {
      sendRunningScan(request, 202);
      return;
    }
    if (!SimDispatcher::running() || Sim::state() != SIM_READY) {
      JsonResp::err(request, 503, "SIM 尚未就绪，请等待网络注册完成后再扫描");
      return;
    }
    g_operatorsJson = "[]";
    g_scanError = "";
    g_scanStartedAt = millis();
    g_scanFinishedAt = 0;
    g_scanDurationMs = 0;
    g_scanState = 1;
    BaseType_t created = xTaskCreate(mobileScanTask, "mobile_scan", 8192,
                                     nullptr, 1, nullptr);
    if (created != pdPASS) {
      g_scanError = "后台扫描任务创建失败";
      g_scanState = 3;
      JsonResp::err(request, 500, g_scanError);
      return;
    }
    LOG("HMOBILE", "网页端启动运营商扫描");
    sendRunningScan(request, 202);
    return;
  }

  const int state = g_scanState.load();
  if (state == 2) {
    String body;
    body.reserve(g_operatorsJson.length() + 160);
    body = "{\"ok\":true,\"state\":\"done\",\"operators\":";
    body += g_operatorsJson;
    body += ",\"currentCode\":\"";
    body += g_currentCode;
    body += "\",\"scannedAt\":";
    body += String(g_scannedAt);
    body += ",\"durationMs\":";
    body += String(g_scanDurationMs);
    body += "}";
    request->send(200, "application/json", body);
    return;
  }

  if (state == 3) {
    JsonDocument doc;
    doc["ok"] = true;
    doc["state"] = "error";
    doc["error"] = g_scanError;
    doc["durationMs"] = g_scanDurationMs;
    String body;
    serializeJson(doc, body);
    request->send(200, "application/json", body);
    return;
  }

  if (state == 1) {
    sendRunningScan(request, 200);
    return;
  }

  request->send(200, "application/json",
                "{\"ok\":true,\"state\":\"idle\",\"operators\":[]}");
}

void mobilePostController(AsyncWebServerRequest* request) {
  const char* body = static_cast<const char*>(request->_tempObject);
  if (!body) {
    JsonResp::err(request, 400, "缺少 JSON 请求体");
    return;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);
  httpReleaseAccumulatedBody(request);
  if (err || !doc.is<JsonObject>()) {
    JsonResp::err(request, 400, "请求体不是有效 JSON 对象");
    return;
  }
  if (mobileOperatorBusy()) {
    JsonResp::err(request, 409, "已有运营商扫描或切换，请查看当前状态");
    return;
  }

  bool autoSelect = false;
  bool valid = false;
  String code = "";
  String name = "";
  if (doc["mode"].is<const char*>()) {
    String mode = doc["mode"].as<String>();
    if (mode == "auto") {
      autoSelect = true;
      valid = true;
    } else if (mode == "manual") {
      autoSelect = false;
      valid = true;
      code = doc["operator"] | "";
      name = doc["name"] | "";
    }
  } else if (doc["auto"].is<bool>()) {
    autoSelect = doc["auto"].as<bool>();
    valid = true;
    if (!autoSelect) {
      code = doc["operator"] | "";
      name = doc["name"] | "";
    }
  }
  if (!valid) {
    JsonResp::err(request, 400, "mode 仅支持 auto 或 manual");
    return;
  }

  code.trim();
  name.trim();
  if (!autoSelect) {
    if (code.length() < 5 || code.length() > 6 || !allDigits(code)) {
      JsonResp::err(request, 400, "请选择有效的运营商（PLMN 为 5 或 6 位数字）");
      return;
    }
    if (name.length() > 48) name = name.substring(0, 48);
    if (name.length() == 0) {
      String mapped = Sim::operatorNameForCode(code);
      name = mapped.length() > 0 ? mapped : code;
    }
  }

  if (!SimDispatcher::running() ||
      (Sim::state() != SIM_READY && Sim::state() != SIM_INIT_FAILED)) {
    JsonResp::err(request, 503, "SIM 尚未就绪，请等待初始化后再选网");
    return;
  }
  if (++g_applyId == 0) ++g_applyId;
  g_applyAuto = autoSelect;
  g_applyCode = code;
  g_applyName = name;
  g_applyError = "";
  g_applyObserved = 0;
  g_applyRoaming = false;
  g_applyStarted = millis();
  g_apply = Apply::Applying;
  if (xTaskCreate(mobileApplyTask, "mobile_apply", 6144, nullptr, 1, nullptr) != pdPASS) {
    g_applyError = "无法启动后台选网，未更改保存配置";
    g_apply = Apply::Failed;
    JsonResp::err(request, 503, g_applyError);
    return;
  }
  JsonDocument out;
  out["ok"] = true;
  out["operationId"] = g_applyId;
  out["autoSelect"] = autoSelect;
  out["lockedOperator"] = autoSelect ? config.mobileOperator : code;
  out["lockedOperatorName"] = autoSelect ? config.mobileOperatorName : name;
  out["message"] = "正在后台执行选网，尚未确认注册";
  addApplyStatus(out["apply"].to<JsonObject>());
  String payload;
  serializeJson(out, payload);
  request->send(202, "application/json", payload);
}
