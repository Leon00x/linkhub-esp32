#pragma once
#include <Arduino.h>

constexpr uint8_t API_SCOPE_DEVICE_READ = 1 << 0;
constexpr uint8_t API_SCOPE_SMS_READ    = 1 << 1;
constexpr uint8_t API_SCOPE_SMS_SEND    = 1 << 2;
constexpr uint8_t API_SCOPE_CONFIG_READ = 1 << 3;
constexpr uint8_t API_SCOPE_CONFIG_WRITE = 1 << 4;
constexpr uint8_t API_SCOPE_CONFIG_NOTIFY = 1 << 5;
constexpr uint8_t API_SCOPES_ALL        = API_SCOPE_DEVICE_READ | API_SCOPE_SMS_READ | API_SCOPE_SMS_SEND | API_SCOPE_CONFIG_READ | API_SCOPE_CONFIG_WRITE | API_SCOPE_CONFIG_NOTIFY;
constexpr int     API_KEY_MAX           = 8;

struct ApiKeyInfo {
  uint32_t id = 0;
  uint32_t createdAt = 0;
  uint8_t  scopes = 0;
  String   name;
  String   prefix;
};

class ApiKeyStore {
public:
  static void init();
  static int  count();
  static int  list(ApiKeyInfo out[API_KEY_MAX]);
  static bool create(const String& name, uint8_t scopes, ApiKeyInfo& info, String& fullKey);
  static bool update(uint32_t id, const String& name, uint8_t scopes,
                     ApiKeyInfo* info = nullptr);
  static bool revoke(uint32_t id);
  // 返回匹配 Key 的 scope 位掩码；无效或已撤销返回 0。
  static uint8_t authenticate(const String& fullKey, uint32_t* keyId = nullptr);
};
