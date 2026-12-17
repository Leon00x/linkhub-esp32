#pragma once
#include <ESPAsyncWebServer.h>

constexpr size_t API_V1_SEND_BODY_MAX = 16384;
constexpr size_t API_V1_KEY_BODY_MAX  = 2048;

void apiReadBody(AsyncWebServerRequest* request, uint8_t* data, size_t len,
                 size_t index, size_t total, size_t maxBytes);

void apiV1StatusController(AsyncWebServerRequest* request);
void apiV1SmsListController(AsyncWebServerRequest* request);
void apiV1SmsGetController(AsyncWebServerRequest* request);
void apiV1SmsSendController(AsyncWebServerRequest* request);

void apiKeysGetController(AsyncWebServerRequest* request);
void apiKeysCreateController(AsyncWebServerRequest* request);
void apiKeysUpdateController(AsyncWebServerRequest* request);
void apiKeysDeleteController(AsyncWebServerRequest* request);
void apiAgentsInfoController(AsyncWebServerRequest* request);

void webSmsListController(AsyncWebServerRequest* request);
void webSmsGetController(AsyncWebServerRequest* request);
void webSmsSendController(AsyncWebServerRequest* request);
