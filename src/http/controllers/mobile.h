#pragma once
#include <ESPAsyncWebServer.h>

constexpr size_t MOBILE_BODY_MAX = 2048;

void mobileGetController(AsyncWebServerRequest* request);
void mobileOperatorsController(AsyncWebServerRequest* request);
void mobilePostController(AsyncWebServerRequest* request);

// The modem serial channel is reserved while an operator scan or selection is in progress.
bool mobileOperatorBusy();
