#include "soc.h"
#include <AsyncJson.h>
#include <ArduinoJson.h>
#include "storage/filesystems.h"

void socController(AsyncWebServerRequest* request) {
  AsyncJsonResponse* resp = new AsyncJsonResponse();
  JsonObject root = resp->getRoot();

  root["freeHeap"]     = ESP.getFreeHeap();
  root["minFreeHeap"]  = ESP.getMinFreeHeap();
  root["flashTotal"]   = ESP.getFlashChipSize();
  root["flashUsed"]    = ESP.getSketchSize();
  root["flashFree"]    = ESP.getFlashChipSize() - ESP.getSketchSize();

  root["userFsMounted"] = Storage::userReady();
  root["webFsMounted"] = Storage::webReady();
  if (Storage::userReady()) {
    const auto total = UserFiles.totalBytes();
    const auto used = UserFiles.usedBytes();
    root["fsTotal"] = total;
    root["fsUsed"] = used;
    root["fsFree"] = total >= used ? total - used : 0;
  }

  root["cpuFreqMHz"]   = ESP.getCpuFreqMHz();

  // Format chip ID as 12-digit uppercase hex string
  uint64_t mac = ESP.getEfuseMac();
  char chipIdStr[13];
  snprintf(chipIdStr, sizeof(chipIdStr), "%04X%08X",
           (uint32_t)(mac >> 32), (uint32_t)(mac & 0xFFFFFFFF));
  root["chipId"]       = chipIdStr;

  root["uptimeSeconds"] = millis() / 1000;

  resp->setLength();
  request->send(resp);
}
