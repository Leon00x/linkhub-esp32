#include "wifi_manager.h"
#include "ble/blufi.h"
#include <WiFi.h>
#include <esp_task_wdt.h>
#include <esp_wifi.h>
#include <vector>
#include <atomic>
#include <freertos/semphr.h>
#include "config/config.h"
#include "../logger/logger.h"

static WiFiMode s_mode = WIFI_MODE_UNINITIALIZED;

static bool                  s_everConnected = false;
static bool                  s_initDone      = false;  // 初始化完成标志：STA 获取到 IP 或已进入 AP 模式
static WifiReconnectCallback s_reconnectCb   = nullptr;

// 轮询重连状态机
enum ReconnState {
  RECONNECT_IDLE,
  RECONNECT_WAITING,
  RECONNECT_CONNECTING,
  RECONNECT_AP_SCAN_WAIT  // 等待异步扫描完成（AP 模式后台扫描专用）
};

static ReconnState   s_reconnState    = RECONNECT_IDLE;
static int           s_reconnWIdx     = 0;
static int           s_reconnAttempt  = 0;
static unsigned long s_lastAttemptMs  = 0;
static unsigned long s_apRescanNextMs = 0;     // 下次 AP 后台扫描触发时间戳
static bool          s_reconnFromAP   = false;  // 本次重连是否来自 AP 恢复
static volatile bool s_webScanBusy    = false;  // 网页扫描期间暂停 tick 消费扫描结果
static volatile WifiNearbyScanState s_nearbyState = WIFI_NEARBY_IDLE;
static String        s_nearbyJson     = "[]";
static String        s_nearbyError    = "";
static int           s_nearbyCount    = 0;
static bool          s_nearbyReusesAp = false;
static bool          s_nearbyPrevAutoReconnect = true;
static bool          s_nearbyChangedAutoReconnect = false;


enum class TrialState : uint8_t { Idle, Queued, Testing, Saved, Verified, Switched, Failed };
static WifiTrialAction s_trialAction = WifiTrialAction::SaveOnly;
static bool s_holdProvisioning = false;
static SemaphoreHandle_t s_trialLock = nullptr;
static TrialState s_trialState = TrialState::Idle;
static WifiEntry s_trialList[MAX_WIFI_ENTRIES];
static int s_trialCount = 0;
static int s_trialTarget = 0;
static uint32_t s_trialId = 0;
static uint32_t s_trialStarted = 0;
static uint32_t s_apGraceStart = 0;
static bool s_trialHadAp = false;
static bool s_trialAutoReconnect = true;
static String s_trialIp;
static String s_trialMessage;
static uint8_t s_trialReason = 0;
static std::atomic<uint8_t> s_wifiReason{0};
static std::atomic<bool> s_wifiAssociated{false};
static constexpr uint32_t TRIAL_TIMEOUT_MS = 20000;
static constexpr uint32_t AP_GRACE_MS = 90000;

static void recordWifiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
    s_wifiReason.store(0);
    s_wifiAssociated.store(true);
  } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    s_wifiAssociated.store(false);
    const uint8_t reason = info.wifi_sta_disconnected.reason;
    // An intentional local disconnect is not proof that the candidate failed.
    if (reason != WIFI_REASON_ASSOC_LEAVE && reason != WIFI_REASON_AUTH_LEAVE) {
      s_wifiReason.store(reason);
    }
  }
}

int WifiManager::savedSnapshot(WifiEntry* list) {
  if (s_trialLock) xSemaphoreTake(s_trialLock, portMAX_DELAY);
  const int count = config.wifiCount;
  for (int i = 0; i < count; ++i) list[i] = config.wifiList[i];
  if (s_trialLock) xSemaphoreGive(s_trialLock);
  return count;
}

static bool canVerifyWithoutSwitch() {
  return s_mode == WIFI_MODE_AP_ACTIVE && WiFi.status() != WL_CONNECTED &&
         !s_wifiAssociated.load();
}

bool WifiManager::startTrial(const WifiEntry* list, int count, int target,
                             WifiTrialAction action, uint32_t& id, String& error) {
  if (!s_trialLock || !s_initDone || !list || count < 1 ||
      count > MAX_WIFI_ENTRIES ||
      (action != WifiTrialAction::SaveOnly && (target < 0 || target >= count))) {
    error = "WiFi 尚未就绪或试连参数无效";
    return false;
  }
  xSemaphoreTake(s_trialLock, portMAX_DELAY);
  if (s_trialState == TrialState::Queued || s_trialState == TrialState::Testing || s_webScanBusy) {
    error = "正在扫描或试连，请稍后再试";
    xSemaphoreGive(s_trialLock);
    return false;
  }
  if (action == WifiTrialAction::VerifyOnly && !canVerifyWithoutSwitch()) {
    error = "设备正在使用其他网络，不能无中断验证；可先只保存";
    xSemaphoreGive(s_trialLock);
    return false;
  }
  if (s_mode == WIFI_MODE_RECONNECTING) {
    error = "设备正在恢复网络，请等连接稳定或返回配网热点后再试";
    xSemaphoreGive(s_trialLock);
    return false;
  }
  for (int i = 0; i < count; ++i) s_trialList[i] = list[i];
  s_trialAction = action;
  s_trialCount = count;
  s_trialTarget = target;
  if (++s_trialId == 0) ++s_trialId;
  id = s_trialId;
  s_trialIp = "";
  s_trialMessage = "等待试连";
  s_trialReason = 0;
  s_trialState = TrialState::Queued;
  xSemaphoreGive(s_trialLock);
  return true;
}

void WifiManager::trialStatus(JsonDocument& doc) {
  doc["ok"] = true;
  if (s_trialLock) xSemaphoreTake(s_trialLock, portMAX_DELAY);
  const char* state = "idle";
  if (s_trialState == TrialState::Queued || s_trialState == TrialState::Testing) state = "testing";
  else if (s_trialState == TrialState::Saved) state = "saved";
  else if (s_trialState == TrialState::Verified) state = "verified";
  else if (s_trialState == TrialState::Switched) state = "switched";
  else if (s_trialState == TrialState::Failed) state = "failed";
  doc["state"] = state;
  doc["trialId"] = s_trialId;
  doc["ip"] = s_trialIp;
  doc["message"] = s_trialMessage;
  doc["reason"] = s_trialReason;
  doc["canVerify"] = canVerifyWithoutSwitch();
  if (s_trialLock) xSemaphoreGive(s_trialLock);
}

// 利用已完成的 WiFi 扫描结果，将 config.wifiList 下标重排到 outOrder[]
// - 可见 SSID 的下标按信号强度（RSSI 降序）排列在前
// - 不可见 SSID 的下标按原始下标顺序追加在后
// 返回值：可见（匹配）的 SSID 数量
// 前提：调用前 WiFi.scanComplete() >= 0
static int buildSortedWifiOrder(int* outOrder, int count) {
  int scanCount = WiFi.scanComplete();
  if (scanCount < 0) scanCount = 0;

  // 为每条配置 SSID 找到最强信号（处理同名 SSID 多 AP 情况）
  // bestRssi[i] = 配置项 i 对应的最强 RSSI；INT_MIN 表示不可见
  int bestRssi[MAX_WIFI_ENTRIES];
  for (int i = 0; i < count; i++) bestRssi[i] = INT_MIN;

  for (int s = 0; s < scanCount; s++) {
    String scannedSsid = WiFi.SSID(s);
    int    rssi        = WiFi.RSSI(s);
    for (int i = 0; i < count; i++) {
      if (config.wifiList[i].ssid == scannedSsid) {
        if (rssi > bestRssi[i]) bestRssi[i] = rssi;
      }
    }
  }

  // 分离可见/不可见列表
  // visible[]: 可见项的 {configIdx, rssi}，用于排序
  struct VisEntry { int idx; int rssi; };
  VisEntry visible[MAX_WIFI_ENTRIES];
  int      visCount   = 0;
  int      invisible[MAX_WIFI_ENTRIES];
  int      invisCount = 0;

  for (int i = 0; i < count; i++) {
    if (bestRssi[i] != INT_MIN) {
      visible[visCount++] = {i, bestRssi[i]};
    } else {
      invisible[invisCount++] = i;
    }
  }

  // 可见列表按 RSSI 降序排序（简单插入排序，MAX_WIFI_ENTRIES=5，开销可忽略）
  for (int a = 1; a < visCount; a++) {
    VisEntry key = visible[a];
    int b = a - 1;
    while (b >= 0 && visible[b].rssi < key.rssi) {
      visible[b + 1] = visible[b];
      b--;
    }
    visible[b + 1] = key;
  }

  // 填充 outOrder[]
  int pos = 0;
  for (int i = 0; i < visCount;   i++) outOrder[pos++] = visible[i].idx;
  for (int i = 0; i < invisCount; i++) outOrder[pos++] = invisible[i];

  return visCount;
}

// 将已完成扫描结果去重（同名 SSID 取最强信号）、过滤隐藏网络并降序排列。
// 输出是稳定的 JSON 文本，后续页面轮询无需再次访问 WiFi 驱动的扫描缓存。
static int collectNearbyNetworks(int scanCount, String& outJson) {
  struct ScanItem {
    String ssid;
    int    rssi;
    int    channel;
    bool   secure;
  };
  std::vector<ScanItem> items;
  if (scanCount > 0) items.reserve(scanCount);

  for (int i = 0; i < scanCount; i++) {
    String ssid = WiFi.SSID(i);
    if (ssid.length() == 0) continue;
    int rssi = WiFi.RSSI(i);
    bool secure = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    int channel = WiFi.channel(i);

    bool merged = false;
    for (auto& item : items) {
      if (item.ssid == ssid) {
        if (rssi > item.rssi) {
          item.rssi = rssi;
          item.channel = channel;
          item.secure = secure;
        }
        merged = true;
        break;
      }
    }
    if (!merged) items.push_back(ScanItem{ssid, rssi, channel, secure});
  }

  for (size_t i = 1; i < items.size(); i++) {
    ScanItem key = items[i];
    size_t j = i;
    while (j > 0 && items[j - 1].rssi < key.rssi) {
      items[j] = items[j - 1];
      j--;
    }
    items[j] = key;
  }

  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (const auto& item : items) {
    JsonObject o = arr.add<JsonObject>();
    o["ssid"]    = item.ssid;
    o["rssi"]    = item.rssi;
    o["channel"] = item.channel;
    o["secure"]  = item.secure;
  }
  outJson = "[]";
  serializeJson(arr, outJson);
  return (int)items.size();
}

static void setupSTAMode() {
  WiFi.setHostname(WifiManager::deviceName().c_str());
  WiFi.mode(WIFI_STA);
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
}

static void enterAPMode() {
  WiFi.softAP(kApSsid);
  // AP 模式下必须启用 Modem Sleep，否则 WiFi 持续占用射频，BLE 无法发送广播包
  esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
  s_mode           = WIFI_MODE_AP_ACTIVE;
  s_initDone       = true;
  s_reconnState    = RECONNECT_IDLE;       // 清除可能残留的扫描等待状态
  s_apRescanNextMs = millis() + WIFI_AP_RESCAN_INTERVAL_MS;  // 30s 后首次后台扫描
  LOG("WIFI", "AP模式启动，SSID: %s，IP: 192.168.4.1", kApSsid);
  Blufi::init();
}

void WifiManager::init() {
  if (!s_trialLock) {
    s_trialLock = xSemaphoreCreateMutex();
    if (s_trialLock) WiFi.onEvent(recordWifiEvent);
  }
  // LinkHub owns credential persistence. A radio trial must not write them in the SDK's NVS.
  WiFi.persistent(false);
  // 重置重连状态机（支持重复调用）
  s_reconnState    = RECONNECT_IDLE;
  s_reconnWIdx     = 0;
  s_reconnAttempt  = 0;
  s_lastAttemptMs  = 0;
  s_apRescanNextMs = 0;
  s_reconnFromAP   = false;
  s_everConnected  = false;
  s_initDone       = false;

  // 软重启（ESP.restart）后 WiFi 驱动状态可能残留，强制关闭后再初始化
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  delay(500);
  esp_task_wdt_reset();

  if (config.wifiCount == 0) {
    LOG("WIFI", "未配置任何WiFi，直接进入AP模式");
    enterAPMode();
    return;
  }

  // 设置客户端主机名（路由器 DHCP 列表中显示的名称），格式：LinkHub-XXXXXXXX
  setupSTAMode();

  // 扫描当前环境 WiFi，优先连接可见 SSID
  WiFi.scanNetworks(false);  // 阻塞扫描，此处处于 setup() 或 AP 恢复前，WDT 已有保护
  esp_task_wdt_reset();
  int initOrder[MAX_WIFI_ENTRIES] = {};
  int initMatchCount = buildSortedWifiOrder(initOrder, config.wifiCount);
  WiFi.scanDelete();  // 释放阻塞扫描结果内存（与 AP tick 路径保持一致）
  LOG("WIFI", "扫描完成，%d/%d 条配置SSID当前可见，将优先连接", initMatchCount, config.wifiCount);

  for (int oi = 0; oi < config.wifiCount; oi++) {
    int w = initOrder[oi];
    if (config.wifiList[w].ssid.length() == 0) continue;

    const char* ssid = config.wifiList[w].ssid.c_str();
    const char* pass = config.wifiList[w].password.c_str();
    LOG("WIFI", "尝试第 %d/%d 条WiFi: %s", w + 1, config.wifiCount, ssid);

    for (int attempt = 1; attempt <= WIFI_RECONNECT_ATTEMPTS_PER_SSID; attempt++) {
      WiFi.begin(ssid, pass, 0, nullptr, true);
      unsigned long start = millis();
      while (millis() - start < 10000) {
        if (WiFi.status() == WL_CONNECTED) {
          s_mode          = WIFI_MODE_STA_CONNECTED;
          s_everConnected = true;
          s_initDone      = true;
          WiFi.setSleep(false);  // 关闭 WiFi Modem Sleep，避免 TCP SYN 丢包导致 3 秒连接延迟
          LOG("WIFI", "第 %d/%d 条WiFi，第 %d/%d 次连接成功，IP: %s", w + 1, config.wifiCount, attempt, WIFI_RECONNECT_ATTEMPTS_PER_SSID, WiFi.localIP().toString().c_str());
          return;
        }
        delay(100);
        esp_task_wdt_reset();
      }

      LOG("WIFI", "第 %d/%d 条WiFi，第 %d/%d 次连接超时", w + 1, config.wifiCount, attempt, WIFI_RECONNECT_ATTEMPTS_PER_SSID);
      // disconnect(false)：只断开 AP 连接，保持 STA 模式开启
      // 避免 disconnect(true) 关掉 STA 后 begin() 的 enableSTA(true) 触发
      // ESP_ERR_WIFI_STATE（0x3014）"STA enable failed!" 的驱动状态竞争
      WiFi.disconnect(false);
      delay(500);
      esp_task_wdt_reset();
    }
  }

  LOG("WIFI", "所有WiFi条目全部失败，切换到AP模式");
  enterAPMode();
}


static const char* trialFailure(uint8_t reason, bool associated) {
  if (associated) return "已关联路由器，但 DHCP 未分配地址；原配置未改动";
  switch (reason) {
    case WIFI_REASON_NO_AP_FOUND: return "未找到目标网络；原配置未改动";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
      return "WiFi 认证或握手失败，请检查密码及路由器加密设置；原配置未改动";
    case WIFI_REASON_ASSOC_FAIL:
      return "路由器拒绝或未完成关联；原配置未改动";
    default: return "连接超时，未完成关联；原配置未改动";
  }
}

static bool tickTrial() {
  if (!s_trialLock) return false;
  xSemaphoreTake(s_trialLock, portMAX_DELAY);
  const TrialState state = s_trialState;
  xSemaphoreGive(s_trialLock);
  if (state != TrialState::Queued && state != TrialState::Testing) {
    if (s_apGraceStart && millis() - s_apGraceStart >= AP_GRACE_MS &&
        WiFi.status() == WL_CONNECTED) {
      WiFi.softAPdisconnect(false);
      WiFi.mode(WIFI_STA);
      s_apGraceStart = 0;
    }
    return false;
  }

  if (state == TrialState::Queued && s_trialAction == WifiTrialAction::SaveOnly) {
    // Save is a pure config write. If provisioning, do not let the background
    // scan treat the newly saved network as permission to switch to it.
    if (s_mode == WIFI_MODE_AP_ACTIVE) s_holdProvisioning = true;
    xSemaphoreTake(s_trialLock, portMAX_DELAY);
    for (int i = 0; i < MAX_WIFI_ENTRIES; ++i) {
      config.wifiList[i] = i < s_trialCount ? s_trialList[i] : WifiEntry{};
      s_trialList[i] = WifiEntry{};
    }
    config.wifiCount = s_trialCount;
    ConfigStore::save();
    s_trialState = TrialState::Saved;
    s_trialMessage = "已保存，未切换当前网络";
    xSemaphoreGive(s_trialLock);
    return true;
  }

  if (state == TrialState::Queued && s_trialAction == WifiTrialAction::VerifyOnly &&
      !canVerifyWithoutSwitch()) {
    xSemaphoreTake(s_trialLock, portMAX_DELAY);
    for (auto& entry : s_trialList) entry = WifiEntry{};
    s_trialState = TrialState::Failed;
    s_trialMessage = "网络状态已变化，取消验证；未切换网络";
    xSemaphoreGive(s_trialLock);
    return true;
  }

  const WifiEntry& target = s_trialList[s_trialTarget];
  if (state == TrialState::Queued) {
    s_trialHadAp = (WiFi.getMode() & WIFI_MODE_AP) != 0;
    if (s_trialAction == WifiTrialAction::VerifyOnly) s_holdProvisioning = true;
    s_trialAutoReconnect = WiFi.getAutoReconnect();
    s_apGraceStart = 0;
    s_reconnState = RECONNECT_IDLE;
    // A saved password is not evidence of the current STA credentials; even
    // for the same SSID, a switch must actually authenticate with the candidate.
    esp_wifi_scan_stop();
    WiFi.scanDelete();
    WiFi.setAutoReconnect(false);
    WiFi.mode(s_trialHadAp ? WIFI_AP_STA : WIFI_STA);
    WiFi.disconnect(false, false);
    s_wifiAssociated.store(false);
    s_wifiReason.store(0);
    WiFi.begin(target.ssid.c_str(), target.password.c_str(), 0, nullptr, true);
    s_trialStarted = millis();
    LOG("WIFI", "开始试连（不重启，不保存未验证配置）");
    xSemaphoreTake(s_trialLock, portMAX_DELAY);
    s_trialState = TrialState::Testing;
    s_trialMessage = "正在关联并等待 DHCP";
    xSemaphoreGive(s_trialLock);
    // Do not treat a stale STA status left by disconnect as a new association.
    return true;
  }

  IPAddress address = WiFi.localIP();
  if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == target.ssid &&
      address != IPAddress(0, 0, 0, 0) &&
      s_wifiAssociated.load()) {
    if (s_trialAction == WifiTrialAction::VerifyOnly) {
      // The target is used temporarily to authenticate and obtain an address.
      // Drop it before reporting success; preserve the provisioning network and saved list.
      WiFi.disconnect(false, false);
      WiFi.mode(WIFI_AP);
      WiFi.setAutoReconnect(s_trialAutoReconnect);
      s_mode = WIFI_MODE_AP_ACTIVE;
      s_reconnState = RECONNECT_IDLE;
      xSemaphoreTake(s_trialLock, portMAX_DELAY);
      for (auto& entry : s_trialList) entry = WifiEntry{};
      s_trialState = TrialState::Verified;
      s_trialMessage = "密码验证通过；未保存，也未切换网络";
      xSemaphoreGive(s_trialLock);
      LOG("WIFI", "配网验证通过；保留配网热点");
      return true;
    }
    xSemaphoreTake(s_trialLock, portMAX_DELAY);
    for (int i = 0; i < MAX_WIFI_ENTRIES; ++i) {
      config.wifiList[i] = i < s_trialCount ? s_trialList[i] : WifiEntry{};
      s_trialList[i] = WifiEntry{};
    }
    config.wifiCount = s_trialCount;
    ConfigStore::save();
    s_trialIp = address.toString();
    s_trialMessage = "已切换，WiFi 配置已保存";
    s_trialState = TrialState::Switched;
    xSemaphoreGive(s_trialLock);
    s_mode = WIFI_MODE_STA_CONNECTED;
    s_everConnected = true;
    s_initDone = true;
    s_reconnFromAP = false;
    s_holdProvisioning = false;
    if (s_trialHadAp) s_apGraceStart = millis();
    WiFi.setAutoReconnect(s_trialAutoReconnect);
    WiFi.setSleep(false);
    LOG("WIFI", "试连成功，IP: %s", address.toString().c_str());
    return true;
  }

  if (millis() - s_trialStarted >= TRIAL_TIMEOUT_MS) {
    const bool associated = s_wifiAssociated.load();
    const uint8_t reason = s_wifiReason.load();
    WiFi.disconnect(false, false);
    WiFi.setAutoReconnect(s_trialAutoReconnect);
    if (s_trialHadAp) {
      WiFi.mode(WIFI_AP);
      s_mode = WIFI_MODE_AP_ACTIVE;
      s_reconnState = RECONNECT_IDLE;
      // A failed explicit switch must leave the provisioning session available.
      s_holdProvisioning = true;
    } else {
      s_mode = WIFI_MODE_RECONNECTING;
      s_reconnFromAP = true; // Return to the saved networks, then provisioning AP if all fail.
      s_reconnWIdx = 0;
      s_reconnAttempt = 0;
      s_lastAttemptMs = millis() - WIFI_RECONNECT_INTERVAL_MS;
      s_reconnState = RECONNECT_WAITING;
    }
    xSemaphoreTake(s_trialLock, portMAX_DELAY);
    for (auto& entry : s_trialList) entry = WifiEntry{};
    s_trialReason = reason;
    s_trialIp = "";
    s_trialMessage = trialFailure(reason, associated);
    s_trialState = TrialState::Failed;
    xSemaphoreGive(s_trialLock);
    LOG("WIFI", "试连失败: associated=%d reason=%u; 保留旧配置", associated, reason);
  }
  return true;
}

void WifiManager::tick() {
  if (tickTrial()) return;
  if (s_webScanBusy) {
    // 网页扫描由异步 WiFi.scanNetworks(true) 发起；这里只消费完成结果。
    // 所有 WiFi 扫描 API 都只在 loop 的 tick 中调用，避免与 AP 后台状态机竞争。
    if (s_nearbyState == WIFI_NEARBY_STARTING) {
      bool needsStart = !s_nearbyReusesAp;
      if (s_nearbyReusesAp) {
        int prior = WiFi.scanComplete();
        if (prior == WIFI_SCAN_FAILED) {
          s_reconnState    = RECONNECT_IDLE;
          s_apRescanNextMs = millis() + WIFI_AP_RESCAN_INTERVAL_MS;
          s_nearbyReusesAp = false;
          needsStart = true;
        }
      }
      if (needsStart) {
        // Arduino WiFiScan 的异步超时等于 max_ms_per_chan * 20。默认 300 ms
        // 只有 6 秒；已连接 STA 时扫描回调偶尔会被推迟到 8–10 秒而误报失败。
        // 放宽单信道等待上限，给异步扫描留足 20 秒超时窗口。
        // 扫描过程中若热点短暂丢 beacon，Arduino 默认自动重连会调用
        // WiFi.disconnect/begin 并中止正在进行的扫描；这里暂时关闭，结束后恢复。
        s_nearbyPrevAutoReconnect = WiFi.getAutoReconnect();
        WiFi.setAutoReconnect(false);
        s_nearbyChangedAutoReconnect = true;
        int ret = WiFi.scanNetworks(true, true, false, 1000);
        if (ret == WIFI_SCAN_FAILED) {
          WiFi.setAutoReconnect(s_nearbyPrevAutoReconnect);
          s_nearbyChangedAutoReconnect = false;
          s_nearbyJson  = "[]";
          s_nearbyCount = 0;
          s_nearbyError = "WiFi 扫描启动失败，请稍后重试";
          s_nearbyState = WIFI_NEARBY_ERROR;
          s_webScanBusy = false;
          return;
        }
      }
      s_nearbyState = WIFI_NEARBY_RUNNING;
    }
    if (s_nearbyState != WIFI_NEARBY_RUNNING) return;

    int scanCount = WiFi.scanComplete();
    if (scanCount == WIFI_SCAN_RUNNING) return;

    if (scanCount >= 0) {
      s_nearbyJson  = "[]";
      s_nearbyCount = collectNearbyNetworks(scanCount, s_nearbyJson);
      s_nearbyError = "";
      s_nearbyState = WIFI_NEARBY_DONE;
    } else {
      s_nearbyJson  = "[]";
      s_nearbyCount = 0;
      s_nearbyError = "WiFi 扫描失败或超时，请稍后重试";
      s_nearbyState = WIFI_NEARBY_ERROR;
    }
    if (s_nearbyChangedAutoReconnect) {
      WiFi.setAutoReconnect(s_nearbyPrevAutoReconnect);
      s_nearbyChangedAutoReconnect = false;
    }
    WiFi.scanDelete();

    // 若复用了 AP 模式的后台扫描，结束网页扫描后重新计时，避免立刻再次抢占射频。
    if (s_mode == WIFI_MODE_AP_ACTIVE && s_nearbyReusesAp &&
        s_reconnState == RECONNECT_AP_SCAN_WAIT) {
      s_reconnState    = RECONNECT_IDLE;
      s_apRescanNextMs = millis() + WIFI_AP_RESCAN_INTERVAL_MS;
    }
    s_nearbyReusesAp = false;
    s_webScanBusy = false;
    return;
  }
  if (s_mode == WIFI_MODE_AP_ACTIVE) {
    if (s_reconnState == RECONNECT_AP_SCAN_WAIT) {
      int n = WiFi.scanComplete();
      if (n == WIFI_SCAN_RUNNING) return;  // 扫描进行中，下次 tick 继续轮询
      if (n < 0) {
        // 扫描失败（WIFI_SCAN_FAILED），重新调度，避免状态机永久卡在 SCAN_WAIT
        LOG("WIFI", "AP模式后台扫描失败，%lums后重试", WIFI_AP_RESCAN_INTERVAL_MS);
        s_reconnState    = RECONNECT_IDLE;
        s_apRescanNextMs = millis() + WIFI_AP_RESCAN_INTERVAL_MS;
        return;
      }

      if (s_holdProvisioning || config.wifiCount == 0) {
        // Drain an already-running scan without letting it initiate a switch.
        WiFi.scanDelete();
        s_reconnState = RECONNECT_IDLE;
        return;
      }
      int apOrder[MAX_WIFI_ENTRIES] = {};
      int matchCount = buildSortedWifiOrder(apOrder, config.wifiCount);
      // apOrder[] 在此路径中仅用于 matchCount>0 判断；重连顺序由 RECONNECT_WAITING 状态机
      // 从 config.wifiList[0] 顺序遍历（与 init 扫描重排路径不同，属于已知差异）
      WiFi.scanDelete();  // 释放扫描结果内存，避免内存泄漏

      if (matchCount > 0) {
        // Serialize the handover with HTTP queuing so a newly queued operation
        // cannot lose its provisioning AP before the next loop tick.
        if (s_trialLock) xSemaphoreTake(s_trialLock, portMAX_DELAY);
        if (s_webScanBusy || s_trialState == TrialState::Queued ||
            s_trialState == TrialState::Testing) {
          s_reconnState = RECONNECT_IDLE;
          s_apRescanNextMs = millis() + WIFI_AP_RESCAN_INTERVAL_MS;
          if (s_trialLock) xSemaphoreGive(s_trialLock);
          return;
        }
        s_mode = WIFI_MODE_RECONNECTING;
        if (s_trialLock) xSemaphoreGive(s_trialLock);
        LOG("WIFI", "AP模式后台扫描发现 %d 条匹配SSID，切换到重连状态机", matchCount);
        // 关闭 AP，切到 STA 模式，交由非阻塞重连状态机处理
        WiFi.softAPdisconnect(true);
        delay(100);
        esp_task_wdt_reset();
        setupSTAMode();
        s_reconnFromAP  = true;
        s_reconnState   = RECONNECT_WAITING;
        s_reconnWIdx    = 0;
        s_reconnAttempt = 0;
        s_lastAttemptMs = 0;  // 使 WAITING 立即触发首次尝试
      } else {
        LOG("WIFI", "AP模式后台扫描无匹配SSID，%lums后重试", WIFI_AP_RESCAN_INTERVAL_MS);
        s_reconnState    = RECONNECT_IDLE;
        s_apRescanNextMs = millis() + WIFI_AP_RESCAN_INTERVAL_MS;
      }
      return;
    }

    if (s_holdProvisioning || config.wifiCount == 0) return;

    // 定时触发异步扫描
    if (millis() >= s_apRescanNextMs) {
      LOG("WIFI", "AP模式启动后台WiFi扫描...");
      WiFi.scanNetworks(true, true, false, 1000);  // 异步，不阻塞 loop()
      s_reconnState = RECONNECT_AP_SCAN_WAIT;
    }
    return;
  }

  switch (s_reconnState) {
    case RECONNECT_IDLE:
      if (s_everConnected && s_mode == WIFI_MODE_STA_CONNECTED && WiFi.status() != WL_CONNECTED) {
        WiFi.disconnect(true);
        s_mode = WIFI_MODE_RECONNECTING;
        s_reconnState   = RECONNECT_WAITING;
        s_reconnWIdx    = 0;
        s_reconnAttempt = 0;
        s_lastAttemptMs = 0;  // 使 WAITING 立即触发首次尝试
        LOG("WIFI", "检测到WiFi断线，启动重连轮询");
      }
      break;

    case RECONNECT_WAITING:
      if (millis() - s_lastAttemptMs >= WIFI_RECONNECT_INTERVAL_MS) {
        // 跳过空 SSID
        while (s_reconnWIdx < config.wifiCount && config.wifiList[s_reconnWIdx].ssid.length() == 0) {
          s_reconnWIdx++;
        }
        if (s_reconnWIdx >= config.wifiCount) {
          // 所有 SSID 已尝试完一轮
          if (s_reconnFromAP) {
            // 来自 AP 恢复的重连，全部失败则退回 AP 模式，等待下一轮后台扫描
            LOG("WIFI", "AP恢复重连全部失败，重新进入AP模式等待下次扫描");
            s_reconnFromAP = false;
            enterAPMode();
            return;
          }
          // 普通 STA 断线重连，重置后继续无限循环
          s_reconnWIdx    = 0;
          s_reconnAttempt = 0;
          LOG("WIFI", "所有 SSID 重连均失败，重置循环重试");
        }
        const char* ssid = config.wifiList[s_reconnWIdx].ssid.c_str();
        const char* pass = config.wifiList[s_reconnWIdx].password.c_str();
        LOG("WIFI", "重连尝试 SSID: %s，第 %d/%d 次", ssid, s_reconnAttempt + 1, WIFI_RECONNECT_ATTEMPTS_PER_SSID);
        WiFi.disconnect(false);
        delay(300);
        WiFi.begin(ssid, pass, 0, nullptr, true);
        s_lastAttemptMs = millis();
        s_reconnState   = RECONNECT_CONNECTING;
      }
      break;

    case RECONNECT_CONNECTING:
      if (WiFi.status() == WL_CONNECTED) {
        s_mode          = WIFI_MODE_STA_CONNECTED;
        s_reconnState   = RECONNECT_IDLE;
        s_reconnFromAP  = false;  // AP 恢复成功后清除标志，防止后续普通断线走 AP 回退路径
        WiFi.setSleep(false);  // 重连后重新关闭 Modem Sleep
        LOG("WIFI", "重连成功，SSID: %s，IP: %s", config.wifiList[s_reconnWIdx].ssid.c_str(), WiFi.localIP().toString().c_str());
        if (s_reconnectCb) s_reconnectCb();
      } else if (millis() - s_lastAttemptMs >= WIFI_RECONNECT_INTERVAL_MS) {
        LOG("WIFI", "重连超时，SSID: %s，第 %d/%d 次", config.wifiList[s_reconnWIdx].ssid.c_str(), s_reconnAttempt + 1, WIFI_RECONNECT_ATTEMPTS_PER_SSID);
        LOG("WIFI", "重连诊断: associated=%d reason=%u", s_wifiAssociated.load(), s_wifiReason.load());
        WiFi.disconnect(false);
        s_reconnAttempt++;
        if (s_reconnAttempt >= WIFI_RECONNECT_ATTEMPTS_PER_SSID) {
          s_reconnAttempt = 0;
          s_reconnWIdx++;
        }
        s_lastAttemptMs = millis();
        s_reconnState   = RECONNECT_WAITING;
      }
      break;
  }
}

WiFiMode WifiManager::mode() {
  return s_mode;
}

bool WifiManager::isInitDone() {
  return s_initDone;
}

String WifiManager::ip() {
  if (s_mode == WIFI_MODE_STA_CONNECTED) {
    return WiFi.localIP().toString();
  }
  return IPAddress(192, 168, 4, 1).toString();
}

String WifiManager::deviceUrl() {
  return "http://" + ip() + "/";
}

String WifiManager::deviceId() {
  static String s_id = "";
  if (s_id.length() > 0) {
    return s_id;
  }
  uint64_t mac = ESP.getEfuseMac();
  uint32_t last3 = (uint32_t)(((mac >> 24) & 0xFF) << 16 |
                              ((mac >> 32) & 0xFF) << 8  |
                              ((mac >> 40) & 0xFF));
  s_id = String(last3, HEX);
  s_id.toUpperCase();
  while (s_id.length() < 6) {
    s_id = "0" + s_id;
  }
  return s_id;
}

String WifiManager::deviceName() {
  return String(APP_NAME "-") + deviceId();
}

void WifiManager::setReconnectCallback(WifiReconnectCallback cb) {
  s_reconnectCb = cb;
}

bool WifiManager::startNearbyScan(String& error) {
  error = "";
  if (s_trialLock) xSemaphoreTake(s_trialLock, portMAX_DELAY);
  const bool trialBusy = s_trialState == TrialState::Queued || s_trialState == TrialState::Testing;
  bool ok = false;
  if (trialBusy) {
    error = "正在试连，完成后再扫描";
  } else if (s_nearbyState == WIFI_NEARBY_RUNNING || s_nearbyState == WIFI_NEARBY_STARTING) {
    ok = true;
  } else if (s_mode == WIFI_MODE_UNINITIALIZED) {
    error = "WiFi 尚未初始化，请稍后重试";
  } else {
    s_nearbyJson = "[]";
    s_nearbyError = "";
    s_nearbyCount = 0;
    s_nearbyReusesAp = s_mode == WIFI_MODE_AP_ACTIVE && s_reconnState == RECONNECT_AP_SCAN_WAIT;
    s_nearbyChangedAutoReconnect = false;
    s_nearbyState = WIFI_NEARBY_STARTING;
    s_webScanBusy = true;
    ok = true;
  }
  if (s_trialLock) xSemaphoreGive(s_trialLock);
  return ok;
}

WifiNearbyScanState WifiManager::nearbyScanState() {
  return s_nearbyState;
}

String WifiManager::nearbyScanNetworksJson() {
  return s_nearbyJson;
}

int WifiManager::nearbyScanCount() {
  return s_nearbyCount;
}

String WifiManager::nearbyScanError() {
  return s_nearbyError;
}
