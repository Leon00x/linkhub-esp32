#pragma once
#include <ESPAsyncWebServer.h>

void otaStatusController(AsyncWebServerRequest* request);
void otaVersionController(AsyncWebServerRequest* request);
void otaDisabledController(AsyncWebServerRequest* request);
