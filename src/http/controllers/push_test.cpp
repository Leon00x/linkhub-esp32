#include "push_test.h"
#include "config/config.h"
#include "http/body_accumulator.h"
#include "http/web_auth.h"
#include "push/push_channels.h"
#include "push/push_test_state.h"
#include <ArduinoJson.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <new>

namespace {
using namespace PushTestState;
constexpr size_t kBodyLimit = 128;
Jobs jobs;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

struct Job {
  uint32_t id{};
  uint32_t revision{};
  PushChannel channel;
};

void response(AsyncWebServerRequest* request, int code, uint32_t id, State state,
              const char* error = nullptr) {
  JsonDocument doc;
  doc["ok"] = !error;
  if (error) doc["error"] = error;
  else {
    doc["id"] = id;
    doc["state"] = name(state);
  }
  String body;
  serializeJson(doc, body);
  auto* result = request->beginResponse(code, "application/json", body);
  if (!result) return;
  result->addHeader("Cache-Control", "no-store");
  if (code == 429) result->addHeader("Retry-After", "15");
  request->send(result);
}

void task(void* ptr) {
  auto* job = static_cast<Job*>(ptr);
  portENTER_CRITICAL(&mux);
  jobs.running(job->id);
  portEXIT_CRITICAL(&mux);
  const bool accepted = job->revision == ConfigStore::pushRevision() &&
                        WiFi.status() == WL_CONNECTED &&
                        PushChannels::sendDiagnostic(job->channel);
  const uint32_t now = millis();
  portENTER_CRITICAL(&mux);
  jobs.complete(job->id, accepted, now);
  portEXIT_CRITICAL(&mux);
  delete job;
  vTaskDelete(nullptr);
}

bool validUrl(const String& url) {
  if (!url.length()) return true; // Adapters for some official services use their default.
  if (url.length() > 1536 || !(url.startsWith("https://") || url.startsWith("http://"))) return false;
  for (unsigned i = 0; i < url.length(); ++i)
    if (static_cast<unsigned char>(url[i]) <= 0x20 || url[i] == 0x7f) return false;
  return true;
}

void start(AsyncWebServerRequest* request) {
  String media = request->contentType();
  const int separator = media.indexOf(';');
  if (separator >= 0) media = media.substring(0, separator);
  media.trim();
  if (!media.equalsIgnoreCase("application/json")) {
    httpReleaseAccumulatedBody(request);
    return response(request, 415, 0, State::Unknown, "json_required");
  }
  if (request->contentLength() > kBodyLimit) {
    httpReleaseAccumulatedBody(request);
    return response(request, 413, 0, State::Unknown, "body_too_large");
  }
  JsonDocument doc;
  const char* input = static_cast<const char*>(request->_tempObject);
  const size_t length = request->contentLength();
  const bool parsed = input && length && strlen(input) == length &&
      !deserializeJson(doc, input, length, DeserializationOption::NestingLimit(2));
  httpReleaseAccumulatedBody(request);
  if (!parsed || !doc.is<JsonObject>() || doc.size() != 2 || !doc["index"].is<int>() ||
      !doc["revision"].is<uint32_t>() || !doc["revision"].as<uint32_t>()) {
    return response(request, 400, 0, State::Unknown, "invalid_channel");
  }
  const int index = doc["index"].as<int>();
  if (index < 0 || index >= MAX_PUSH_CHANNELS) {
    return response(request, 400, 0, State::Unknown, "invalid_channel");
  }
  const uint32_t revision = doc["revision"].as<uint32_t>();
  if (revision != ConfigStore::pushRevision())
    return response(request, 409, 0, State::Unknown, "stale_config");
  if (WiFi.status() != WL_CONNECTED)
    return response(request, 503, 0, State::Unknown, "wifi_unavailable");

  auto* job = new (std::nothrow) Job{};
  if (!job) return response(request, 503, 0, State::Unknown, "service_unavailable");
  if (!ConfigStore::snapshotPushChannel(index, job->channel, revision)) {
    delete job;
    return response(request, 409, 0, State::Unknown, "stale_config");
  }
  const auto& source = job->channel;
  if (source.type < PUSH_TYPE_POST_JSON || source.type > PUSH_TYPE_WECHAT_WORK ||
      !ConfigStore::isPushChannelValid(source) || !validUrl(source.url) ||
      source.key1.length() > 1024 || source.key2.length() > 1024) {
    delete job;
    return response(request, 422, 0, State::Unknown, "channel_not_testable");
  }
  uint32_t id = 0;
  const uint32_t now = millis();
  portENTER_CRITICAL(&mux);
  const auto admission = jobs.start(now, id);
  portEXIT_CRITICAL(&mux);
  if (admission != Admission::Ok) {
    delete job;
    return response(request, 429, 0, State::Unknown, "rate_limited");
  }
  job->id = id;
  job->revision = revision;
  if (xTaskCreate(task, "push_diag", 8192, job, 1, nullptr) != pdPASS) {
    const uint32_t failedAt = millis();
    portENTER_CRITICAL(&mux);
    jobs.complete(id, false, failedAt);
    portEXIT_CRITICAL(&mux);
    delete job;
    return response(request, 503, 0, State::Unknown, "service_unavailable");
  }
  response(request, 202, id, State::Queued);
}

void status(AsyncWebServerRequest* request) {
  const auto* p = request->getParam("id");
  if (!p || !p->value().length() || p->value().length() > 10) {
    return response(request, 400, 0, State::Unknown, "invalid_id");
  }
  uint64_t parsed = 0;
  for (unsigned i = 0; i < p->value().length(); ++i) {
    const char c = p->value()[i];
    if (c < '0' || c > '9') return response(request, 400, 0, State::Unknown, "invalid_id");
    parsed = parsed * 10 + (c - '0');
  }
  if (!parsed || parsed > UINT32_MAX) return response(request, 400, 0, State::Unknown, "invalid_id");
  const uint32_t id = static_cast<uint32_t>(parsed);
  const uint32_t now = millis();
  portENTER_CRITICAL(&mux);
  const auto state = jobs.get(id, now);
  portEXIT_CRITICAL(&mux);
  if (state == State::Unknown) return response(request, 404, 0, state, "unknown_or_expired_id");
  response(request, 200, id, state);
}
} // namespace

void registerPushTestRoutes(AsyncWebServer& server) {
  server.on(AsyncURIMatcher::exact("/api/push/test"), HTTP_GET, status);
  server.on(AsyncURIMatcher::exact("/api/push/test"), HTTP_POST, start, nullptr,
    WebAuth::protectedBody([](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
      if (!total || total > kBodyLimit || index > total || len > total - index) return;
      if (index == 0) req->_tempObject = calloc(total + 1, 1);
      if (req->_tempObject) memcpy(static_cast<char*>(req->_tempObject) + index, data, len);
    }));
}
