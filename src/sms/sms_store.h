#pragma once
#include <Arduino.h>
#include <vector>

constexpr uint8_t SMS_DIR_IN  = 0;
constexpr uint8_t SMS_DIR_OUT = 1;

constexpr uint8_t SMS_STATUS_RECEIVED = 0;
constexpr uint8_t SMS_STATUS_ACCEPTED = 1;
constexpr uint8_t SMS_STATUS_FAILED   = 2;

constexpr uint8_t SMS_FLAG_BLOCKED   = 1 << 0;
constexpr uint8_t SMS_FLAG_ADMIN     = 1 << 1;
constexpr uint8_t SMS_FLAG_TRUNCATED = 1 << 2;

struct StoredSms {
  uint32_t id = 0;
  uint32_t storedAt = 0;
  uint16_t fullBodyLen = 0;
  uint8_t direction = SMS_DIR_IN;
  uint8_t status = SMS_STATUS_RECEIVED;
  uint8_t flags = 0;
  String address;
  String timestamp;
  String body;
};

struct SmsStorageStats {
  uint32_t count = 0;
  uint32_t smsBytes = 0;
  uint32_t fsTotal = 0;
  uint32_t fsUsed = 0;
  uint32_t fsFree = 0;
  uint32_t reserveBytes = 0;
  bool canStore = false;
};

// 每条短信独立存成一个小文件。追加新消息只需写一个新文件，淘汰旧消息只需删除最旧文件，
// 不需要把全部历史读入内存，也不存在重写整库时断电损坏的问题。
class SmsStore {
public:
  static void init();
  static bool addInbound(const String& address, const String& body,
                         const String& timestamp, bool blocked, bool adminCommand,
                         uint32_t* outId = nullptr);
  static bool addOutbound(const String& address, const String& body,
                          const String& timestamp, bool accepted,
                          uint32_t* outId = nullptr);
  static bool get(uint32_t id, StoredSms& out, size_t maxBodyBytes = 0);
  static void listIds(std::vector<uint32_t>& ids, bool ascending = true);
  static SmsStorageStats stats();
  static uint32_t latestId();
  static bool isReserveSafe();
  static String idString(uint32_t id);
  static bool parseId(const String& text, uint32_t& id);
};
