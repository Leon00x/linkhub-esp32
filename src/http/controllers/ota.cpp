#include "ota.h"
#include "ota/ota_manager.h"
#include "http/json_response.h"
#include <AsyncJson.h>
#include <ArduinoJson.h>

void otaStatusController(AsyncWebServerRequest* request) {
    AsyncJsonResponse* resp = new AsyncJsonResponse();
    JsonObject root = resp->getRoot();
    root["state"] = "idle";
    root["progress"] = 0;
    root["message"] = "单应用布局仅支持安全 USB 更新";
    root["currentVersion"] = Ota::version();
    root["latestVersion"] = "";
    root["onlineAvailable"] = false;
    root["manualUploadAvailable"] = false;
    resp->setLength();
    request->send(resp);
}

void otaVersionController(AsyncWebServerRequest* request) {
    otaStatusController(request);
}

void otaDisabledController(AsyncWebServerRequest* request) {
    JsonResp::err(request, 403, "无线固件和网页镜像上传已停用，请使用 USB 更新");
}
