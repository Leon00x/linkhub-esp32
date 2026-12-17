#include "http_server.h"
#include "controllers/save.h"
#include "controllers/tools.h"
#include "controllers/config.h"
#include "controllers/status.h"
#include "controllers/health.h"
#include "controllers/soc.h"
#include "controllers/wifi.h"
#include "controllers/blacklist.h"
#include "controllers/ota.h"
#include "controllers/logs.h"
#include "controllers/at_bridge_api.h"
#include "controllers/api_v1.h"
#include "controllers/agent_config.h"
#include "controllers/mobile.h"
#include "controllers/push_test.h"
#include "config/config.h"
#include "../logger/logger.h"
#include <LittleFS.h>

#include "web_auth.h"

void HttpServer::refreshAuthCredentials() {
  WebAuth::refreshCredentials();
}

void HttpServer::setup(AsyncWebServer& server) {
  WebAuth::install(server);
  server.on("/login", HTTP_GET, WebAuth::loginPage);
  server.on("/login", HTTP_POST, WebAuth::login);
  server.on("/logout", HTTP_POST, WebAuth::logout);

  // API routes (new)
  server.on("/api/config/export", HTTP_GET, configExportController);
  server.on("/api/config/import", HTTP_POST,
    [](AsyncWebServerRequest* request) {},
    nullptr,
    WebAuth::protectedBody(configImportController));
  server.on("/api/config/detail",  HTTP_GET,  configController);
  server.on("/api/status",  HTTP_GET,  statusController);
  server.on("/api/health",  HTTP_GET,  healthController);
  server.on("/api/agents/info", HTTP_GET, apiAgentsInfoController);
  server.on("/api/logs",    HTTP_GET,    logsController);
  server.on("/api/logs",    HTTP_DELETE, logsDeleteController);
  server.on("/api/soc",     HTTP_GET,  socController);

  // WiFi configuration API
  server.on("/api/wifi/trial", HTTP_GET, wifiTrialController);
  server.on("/api/wifi/scan", HTTP_GET, wifiScanController);
  server.on("/api/wifi", HTTP_GET, wifiGetController);
  server.on("/api/wifi", HTTP_POST,
    [](AsyncWebServerRequest* request) {},
    nullptr,
    WebAuth::protectedBody(wifiPostController));

  // 移动运营商网络 API
  server.on("/api/mobile/operators", HTTP_GET, mobileOperatorsController);
  server.on("/api/mobile", HTTP_GET, mobileGetController);
  server.on("/api/mobile", HTTP_POST, mobilePostController,
    nullptr,
    WebAuth::protectedBody([](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
      apiReadBody(req, data, len, index, total, MOBILE_BODY_MAX);
    }));

  // Blacklist API
  server.on("/api/blacklist", HTTP_GET, blacklistGetController);
  server.on("/api/blacklist", HTTP_POST,
    [](AsyncWebServerRequest* request) {},
    nullptr,
    WebAuth::protectedBody(blacklistPostController));

  registerPushTestRoutes(server);

  // Configuration save
  server.on("/api/save", HTTP_POST, saveController);
  server.on("/api/reboot", HTTP_POST, saveRebootController);

  // Tool handlers
  server.on("/sendsms", HTTP_POST, sendSmsController);
  server.on("/ping",    HTTP_POST, pingController);
  server.on("/query",   HTTP_GET,  queryController);
  server.on("/flight",  HTTP_GET,  flightModeController);
  server.on("/at",      HTTP_GET,  atCommandController);

  // 远程 AT 桥（Simplus internal/atremote 的对端）。会话期间 /at 与 /ping 被拒绝，
  // 以保证 APDU 序列不被网页端插入的命令破坏。契约见 Simplus docs/remote-at-bridge.md。
  server.on("/at/session", HTTP_POST, atBridgeSessionOpenController);
  server.on("/at/session", HTTP_DELETE,
    [](AsyncWebServerRequest* request) {},
    nullptr,
    WebAuth::protectedBody(atBridgeSessionCloseController));
  server.on("/at/command", HTTP_POST,
    [](AsyncWebServerRequest* request) {},
    nullptr,
    WebAuth::protectedBody(atBridgeCommandController));
  server.on("/events/calls", HTTP_GET, callEventsController);
  server.on("/at/exchange", HTTP_POST,
    [](AsyncWebServerRequest* request) {},
    nullptr,
    WebAuth::protectedBody(atBridgeExchangeController));

  // Config reset / reboot API
  server.on("/api/tools/reset-token", HTTP_GET, resetTokenController);
  server.on("/api/tools/reset", HTTP_POST,
    [](AsyncWebServerRequest* request) {},
    nullptr,
    WebAuth::protectedBody(resetConfigController));
  server.on("/api/tools/reboot", HTTP_POST,
    [](AsyncWebServerRequest* request) {},
    nullptr,
    WebAuth::protectedBody(rebootController));
  server.on("/api/tools/coredump/info",   HTTP_GET, coredumpInfoController);
  server.on("/api/tools/coredump/export", HTTP_GET, exportCoreDumpController);

  // Read-only version / compatibility denies for old upload endpoints
  server.on("/api/ota/status",  HTTP_GET,  otaStatusController);
  server.on("/api/ota/version", HTTP_GET,  otaVersionController);
  server.on("/api/ota/start", HTTP_POST, otaDisabledController);
  server.on("/api/ota/upload", HTTP_POST, otaDisabledController);
  server.on("/api/ota/upload-fs", HTTP_POST, otaDisabledController);

  // Agent API v1（Bearer Key）
  registerAgentConfigRoutes(server);
  server.on(AsyncURIMatcher::exact("/api/v1/status"), HTTP_GET, apiV1StatusController);
  server.on(AsyncURIMatcher::exact("/api/v1/sms"), HTTP_GET, apiV1SmsListController);
  server.on(AsyncURIMatcher::exact("/api/v1/sms/send"), HTTP_POST,
    apiV1SmsSendController,
    nullptr,
    WebAuth::protectedBody([](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
      apiReadBody(req, data, len, index, total, API_V1_SEND_BODY_MAX);
    }));
  server.on(AsyncURIMatcher::prefix("/api/v1/sms/"), HTTP_GET, apiV1SmsGetController);

  // Web 短信中心 API（网页会话）
  server.on(AsyncURIMatcher::exact("/api/sms"), HTTP_GET, webSmsListController);
  server.on(AsyncURIMatcher::exact("/api/sms/send"), HTTP_POST,
    webSmsSendController,
    nullptr,
    WebAuth::protectedBody([](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
      apiReadBody(req, data, len, index, total, API_V1_SEND_BODY_MAX);
    }));
  server.on(AsyncURIMatcher::prefix("/api/sms/"), HTTP_GET, webSmsGetController);

  // API Key 管理（管理鉴权，独立于 Agent Bearer）
  server.on(AsyncURIMatcher::exact("/api/keys"), HTTP_GET, apiKeysGetController);
  server.on(AsyncURIMatcher::exact("/api/keys"), HTTP_POST,
    apiKeysCreateController,
    nullptr,
    WebAuth::protectedBody([](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
      apiReadBody(req, data, len, index, total, API_V1_KEY_BODY_MAX);
    }));
  server.on(AsyncURIMatcher::exact("/api/keys"), HTTP_DELETE, apiKeysDeleteController);
  server.on(AsyncURIMatcher::prefix("/api/keys/"), HTTP_PUT,
    apiKeysUpdateController,
    nullptr,
    WebAuth::protectedBody([](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
      apiReadBody(req, data, len, index, total, API_V1_KEY_BODY_MAX);
    }));

  // Suppress LittleFS error logs for common browser auto-requests
  server.on("/favicon.ico", HTTP_GET, [](AsyncWebServerRequest* request) {
    request->send(204);
  });

  // Static pages — served from LittleFS as gzip, browser decompresses automatically
  auto serveGz = [](const char* file, const char* contentType) {
    return [file, contentType](AsyncWebServerRequest* request) {
      if (!LittleFS.exists(file)) {
        LOG("HTTP", "静态资源缺失: %s", file);
        request->send(404, "text/plain; charset=utf-8",
                      "页面资源缺失。请通过 USB 更新 Web 镜像。");
        return;
      }
      AsyncWebServerResponse* resp = request->beginResponse(LittleFS, file, contentType);
      if (!resp) {
        LOG("HTTP", "无法创建静态资源响应: %s", file);
        request->send(500, "text/plain; charset=utf-8", "页面资源读取失败。");
        return;
      }
      resp->addHeader("Content-Encoding", "gzip");
      resp->addHeader("Cache-Control", "no-cache");
      request->send(resp);
    };
  };
  server.on("/", HTTP_GET, serveGz("/index.html.gz", "text/html; charset=utf-8"));
  server.on("/push", HTTP_GET, serveGz("/push.html.gz", "text/html; charset=utf-8"));
  server.on("/mobile", HTTP_GET, serveGz("/mobile.html.gz", "text/html; charset=utf-8"));
  server.on("/wifi", HTTP_GET, serveGz("/wifi.html.gz", "text/html; charset=utf-8"));
  server.on("/sms", HTTP_GET, serveGz("/sms.html.gz", "text/html; charset=utf-8"));
  server.on("/agents", HTTP_GET, serveGz("/agents.html.gz", "text/html; charset=utf-8"));
  server.on("/settings", HTTP_GET, serveGz("/settings.html.gz", "text/html; charset=utf-8"));
  server.on("/tools/diagnostics", HTTP_GET, serveGz("/tools-diagnostics.html.gz", "text/html; charset=utf-8"));
  server.on("/tools/ota", HTTP_GET, serveGz("/tools-ota.html.gz", "text/html; charset=utf-8"));
  server.on("/tools/maintenance", HTTP_GET, serveGz("/tools-maintenance.html.gz", "text/html; charset=utf-8"));
  server.on("/keys", HTTP_GET, [](AsyncWebServerRequest* request) {
    AsyncWebServerResponse* resp = request->beginResponse(302, "text/plain", "");
    resp->addHeader("Location", "/agents");
    request->send(resp);
  });
  server.on("/tools", HTTP_GET, [](AsyncWebServerRequest* request) {
    AsyncWebServerResponse* resp = request->beginResponse(302, "text/plain", "");
    resp->addHeader("Location", "/tools/diagnostics");
    request->send(resp);
  });
  server.on("/shared.css", HTTP_GET, serveGz("/shared.css.gz", "text/css; charset=utf-8"));
  server.on("/shared.js", HTTP_GET, serveGz("/shared.js.gz", "application/javascript; charset=utf-8"));

  // Board-hosted Agent skill files (uncompressed, public, no secrets).
  auto serveSkill = [](const char* file, const char* contentType) {
    return [file, contentType](AsyncWebServerRequest* request) {
      if (!LittleFS.exists(file)) {
        request->send(404, "text/plain", "Not Found");
        return;
      }
      AsyncWebServerResponse* resp = request->beginResponse(LittleFS, file, contentType);
      resp->addHeader("Cache-Control", "no-cache");
      resp->addHeader("X-Content-Type-Options", "nosniff");
      request->send(resp);
    };
  };
  server.on("/skills/esp32-sms-forwarder/SKILL.md", HTTP_GET,
    serveSkill("/skills/esp32-sms-forwarder/SKILL.md", "text/markdown; charset=utf-8"));

  // All unmatched routes → 404 (no LittleFS lookup, no VFS error logs)
  server.onNotFound([](AsyncWebServerRequest* request) {
    request->send(404, "text/plain", "Not Found");
  });

  server.begin();

  LOG("HTTP", "HTTP服务器已启动");
}
