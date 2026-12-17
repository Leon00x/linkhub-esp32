#pragma once
#include <ESPAsyncWebServer.h>

namespace WebAuth {
  void install(AsyncWebServer& server);
  void refreshCredentials();
  void loginPage(AsyncWebServerRequest* request);
  void login(AsyncWebServerRequest* request);
  void logout(AsyncWebServerRequest* request);
  ArBodyHandlerFunction protectedBody(ArBodyHandlerFunction handler);
}
