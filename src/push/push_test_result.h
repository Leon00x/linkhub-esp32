#pragma once
#include <ArduinoJson.h>

namespace PushTestResult {
enum class Ack { Http, Bark, DingTalk, PushPlus, ServerChan, Feishu, Telegram, WechatWork };

inline bool accepted(int httpStatus, Ack ack, const char* json = "", size_t length = 0) {
  if (httpStatus < 200 || httpStatus >= 300) return false;
  if (ack == Ack::Http) return true;
  JsonDocument doc;
  if (deserializeJson(doc, json, length, DeserializationOption::NestingLimit(8)) ||
      !doc.is<JsonObject>()) return false;
  auto intEquals = [&](const char* field, int value) {
    return doc[field].is<int>() && doc[field].as<int>() == value;
  };
  switch (ack) {
    case Ack::Bark: return intEquals("code", 200);
    case Ack::DingTalk:
    case Ack::WechatWork: return intEquals("errcode", 0);
    case Ack::PushPlus: return intEquals("code", 200);
    case Ack::ServerChan: return intEquals("code", 0);
    case Ack::Feishu: return doc["code"].isNull() ? intEquals("StatusCode", 0) : intEquals("code", 0);
    case Ack::Telegram: return doc["ok"].is<bool>() && doc["ok"].as<bool>();
    default: return false;
  }
}
} // namespace PushTestResult
