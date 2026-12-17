#include "sms_store.h"
#include "../logger/logger.h"
#include "../common/nvs_helper.h"
#include "storage/filesystems.h"
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <time.h>
#include <algorithm>

namespace {

constexpr uint32_t kMagic = 0x31534D53;  // "SMS1"
constexpr uint8_t  kVersion = 1;
constexpr size_t   kMaxAddress = 64;
constexpr size_t   kMaxTimestamp = 40;
constexpr size_t   kMaxBody = 3072;
constexpr size_t   kWriteMargin = 4096;  // 预留 LittleFS 至少一个块的分配抖动
constexpr size_t   kBlockSize = 4096;
constexpr size_t   kPathLen = 24;

struct __attribute__((packed)) SmsHeader {
  uint32_t magic;
  uint32_t storedAt;
  uint32_t totalLen;
  uint16_t bodyLen;
  uint8_t  addrLen;
  uint8_t  tsLen;
  uint8_t  direction;
  uint8_t  status;
  uint8_t  flags;
  uint8_t  version;
  uint32_t crc32;
};

SemaphoreHandle_t s_mutex = nullptr;
uint32_t s_nextId = 1;
uint32_t s_totalSmsBytes = 0;
std::vector<uint32_t> s_ids;
bool s_initialized = false;

uint32_t crc32Update(uint32_t crc, const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b) crc = (crc >> 1) ^ (0xEDB88320UL & (-(int32_t)(crc & 1)));
  }
  return crc;
}

uint32_t crc32String(uint32_t crc, const String& s) {
  return crc32Update(crc, reinterpret_cast<const uint8_t*>(s.c_str()), s.length());
}

void lockStore() {
  if (s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY);
}

void unlockStore() {
  if (s_mutex) xSemaphoreGive(s_mutex);
}

void pathFor(uint32_t id, char* path, size_t pathLen) {
  snprintf(path, pathLen, "/sms_%08lX.bin", (unsigned long)id);
}

bool parseFileName(const char* name, uint32_t& id) {
  if (!name) return false;
  const char* base = (name[0] == '/') ? name + 1 : name;
  if (strlen(base) != 16 || strncmp(base, "sms_", 4) != 0 ||
      strcmp(base + 12, ".bin") != 0) return false;
  const char* hex = base + 4;
  uint32_t value = 0;
  for (int i = 0; i < 8; ++i) {
    char c = hex[i];
    uint8_t d;
    if (c >= '0' && c <= '9') d = (uint8_t)(c - '0');
    else if (c >= 'A' && c <= 'F') d = (uint8_t)(c - 'A' + 10);
    else if (c >= 'a' && c <= 'f') d = (uint8_t)(c - 'a' + 10);
    else return false;
    value = (value << 4) | d;
  }
  if (value == 0) return false;
  id = value;
  return true;
}

String clipUtf8(const String& input, size_t maxBytes) {
  if (input.length() <= maxBytes) return input;
  size_t n = maxBytes;
  while (n > 0 && (((uint8_t)input[n]) & 0xC0) == 0x80) --n;
  return input.substring(0, n);
}

size_t reserveBytes(size_t total) {
  return (total + 4) / 5;
}

void collectIdsUnlocked(std::vector<uint32_t>& ids) {
  ids.clear();
  File dir = UserFiles.open("/");
  if (!dir) return;
  File entry = dir.openNextFile();
  while (entry) {
    if (!entry.isDirectory()) {
      uint32_t id;
      const char* name = entry.name();
      if (parseFileName(name, id)) ids.push_back(id);
    }
    entry = dir.openNextFile();
  }
}

void refreshNextIdUnlocked() {
  uint32_t maxId = 0;
  for (uint32_t id : s_ids) if (id > maxId) maxId = id;
  uint32_t persisted = Nvs::getUInt("sms_meta", "next_id", 1);
  uint32_t derived = (maxId == 0xFFFFFFFFUL) ? 1 : maxId + 1;
  s_nextId = persisted > derived ? persisted : derived;
  if (s_nextId == 0) s_nextId = 1;
}

void rebuildIndexUnlocked() {
  collectIdsUnlocked(s_ids);
  std::sort(s_ids.begin(), s_ids.end());
  s_totalSmsBytes = 0;
  char path[kPathLen];
  for (uint32_t id : s_ids) {
    pathFor(id, path, sizeof(path));
    File f = UserFiles.open(path, "r");
    if (f) {
      s_totalSmsBytes += (uint32_t)f.size();
      f.close();
    }
  }
  refreshNextIdUnlocked();
}

bool readRecordUnlocked(uint32_t id, StoredSms& out, size_t maxBodyBytes) {
  char path[kPathLen];
  pathFor(id, path, sizeof(path));
  File f = UserFiles.open(path, "r");
  if (!f) return false;
  SmsHeader h{};
  if (f.size() < sizeof(h) || f.read((uint8_t*)&h, sizeof(h)) != (int)sizeof(h)) {
    f.close();
    return false;
  }
  size_t expected = sizeof(h) + h.addrLen + h.tsLen + h.bodyLen;
  if (h.magic != kMagic || h.version != kVersion || h.totalLen != f.size() ||
      h.totalLen != expected || h.addrLen > kMaxAddress || h.tsLen > kMaxTimestamp ||
      h.bodyLen > kMaxBody || h.direction > SMS_DIR_OUT || h.status > SMS_STATUS_FAILED ||
      h.addrLen == 0 || h.bodyLen == 0) {
    f.close();
    return false;
  }
  // 分块读取并同步算 CRC。逐字节 f.read() 在 1500 字节测试记录上会让
  // 50 条列表查询超过 1.7 秒；分块后只需十几次文件读取。
  uint32_t crc = 0xFFFFFFFFUL;
  auto readField = [&](uint16_t len, String& out, size_t keep) -> bool {
    if (keep > len) keep = len;
    out.reserve(keep);
    char buf[128];
    uint16_t left = len;
    while (left > 0) {
      size_t want = left < sizeof(buf) ? left : sizeof(buf);
      int got = f.read((uint8_t*)buf, want);
      if (got != (int)want) return false;
      crc = crc32Update(crc, (const uint8_t*)buf, (size_t)got);
      if (out.length() < keep) {
        size_t add = keep - out.length();
        if (add > (size_t)got) add = (size_t)got;
        for (size_t i = 0; i < add; ++i) out += buf[i];
      }
      left -= (uint16_t)got;
    }
    return true;
  };

  String addr, ts, body;
  size_t bodyKeep = (maxBodyBytes > 0) ? maxBodyBytes + 3 : h.bodyLen;
  bool readOk = readField(h.addrLen, addr, h.addrLen) &&
                readField(h.tsLen, ts, h.tsLen) &&
                readField(h.bodyLen, body, bodyKeep);
  f.close();
  if (!readOk) return false;
  crc ^= 0xFFFFFFFFUL;
  if (crc != h.crc32) return false;

  out.id = id;
  out.storedAt = h.storedAt;
  out.fullBodyLen = h.bodyLen;
  out.direction = h.direction;
  out.status = h.status;
  out.flags = h.flags;
  out.address = addr;
  out.timestamp = ts;
  out.body = (maxBodyBytes > 0) ? clipUtf8(body, maxBodyBytes) : body;
  return true;
}

bool addRecord(uint8_t direction, uint8_t status, uint8_t flags,
               const String& addressIn, const String& bodyIn, const String& timestampIn,
               uint32_t* outId) {
  // Capture at processing, not after file lock/storage and eviction work.
  const time_t recorded = time(nullptr);
  const uint32_t observedAt = recorded >= 946684800 && (uint64_t)recorded <= UINT32_MAX
      ? (uint32_t)recorded : 0;
  if (!s_initialized) init();
  lockStore();
  if (!Storage::userReady()) {
    unlockStore();
    return false;
  }

  String address = clipUtf8(addressIn, kMaxAddress);
  String timestamp = clipUtf8(timestampIn, kMaxTimestamp);
  String body = bodyIn;
  if (body.length() > kMaxBody) {
    body = clipUtf8(body, kMaxBody);
    flags |= SMS_FLAG_TRUNCATED;
  }
  address.trim();
  if (address.length() == 0 || body.length() == 0) {
    unlockStore();
    return false;
  }

  // 索引常驻 RAM：新增/淘汰时同步维护，避免每次列表和统计都遍历 LittleFS
  // 逐个打开文件（36 条记录时实测每次请求会超过 2 秒）。
  std::vector<uint32_t> ids = s_ids;
  size_t total = UserFiles.totalBytes();
  size_t used = UserFiles.usedBytes();
  size_t reserve = reserveBytes(total);
  size_t recordBytes = sizeof(SmsHeader) + address.length() + timestamp.length() + body.length();
  size_t freeNow = (total > used) ? total - used : 0;

  // 每条短信最大 3212 字节，稳定落在单个 4 KiB 分配块内；按每文件一块估算
  // 全部淘汰可释放的上限，无需打开所有历史文件。
  size_t reclaimUpper = ids.size() * kBlockSize;
  if (freeNow + reclaimUpper < reserve + recordBytes + kWriteMargin) {
    LOG("SMSSTORE", "空间不足，保留 20%% 后无法写入 %u 字节", (unsigned)recordBytes);
    unlockStore();
    return false;
  }

  while (freeNow < reserve + recordBytes + kWriteMargin && !ids.empty()) {
    uint32_t victim = ids.front();
    char victimPath[kPathLen];
    pathFor(victim, victimPath, sizeof(victimPath));
    File vf = UserFiles.open(victimPath, "r");
    size_t victimBytes = vf ? vf.size() : 0;
    if (vf) vf.close();
    UserFiles.remove(victimPath);
    ids.erase(ids.begin());
    auto it = std::lower_bound(s_ids.begin(), s_ids.end(), victim);
    if (it != s_ids.end() && *it == victim) {
      s_ids.erase(it);
      s_totalSmsBytes = (victimBytes >= s_totalSmsBytes) ? 0 : s_totalSmsBytes - victimBytes;
    }
    used = UserFiles.usedBytes();
    freeNow = (total > used) ? total - used : 0;
    if (victimBytes == 0) break;
  }
  if (freeNow < reserve + recordBytes) {
    unlockStore();
    return false;
  }

  uint32_t id = s_nextId++;
  if (id == 0) id = s_nextId++;
  char path[kPathLen];
  pathFor(id, path, sizeof(path));
  SmsHeader h{};
  h.magic = kMagic;
  h.storedAt = observedAt;
  h.totalLen = recordBytes;
  h.bodyLen = body.length();
  h.addrLen = address.length();
  h.tsLen = timestamp.length();
  h.direction = direction;
  h.status = status;
  h.flags = flags;
  h.version = kVersion;
  uint32_t crc = 0xFFFFFFFFUL;
  crc = crc32String(crc, address);
  crc = crc32String(crc, timestamp);
  crc = crc32String(crc, body);
  h.crc32 = crc ^ 0xFFFFFFFFUL;

  File f = UserFiles.open(path, "w");
  bool ok = false;
  if (f) {
    ok = f.write((const uint8_t*)&h, sizeof(h)) == sizeof(h);
    if (ok) ok = f.write((const uint8_t*)address.c_str(), address.length()) == address.length();
    if (ok) ok = f.write((const uint8_t*)timestamp.c_str(), timestamp.length()) == timestamp.length();
    if (ok) ok = f.write((const uint8_t*)body.c_str(), body.length()) == body.length();
    f.close();
  }
  if (!ok) {
    UserFiles.remove(path);
    unlockStore();
    LOG("SMSSTORE", "短信写入失败");
    return false;
  }

  // 写入后的真实占用若越过保留线，继续淘汰旧记录。若只剩新记录则回滚新记录。
  auto insertAt = std::lower_bound(s_ids.begin(), s_ids.end(), id);
  s_ids.insert(insertAt, id);
  s_totalSmsBytes += recordBytes;
  while ((size_t)UserFiles.usedBytes() + reserve > total && !s_ids.empty()) {
    uint32_t victim = s_ids.front();
    char victimPath[kPathLen];
    pathFor(victim, victimPath, sizeof(victimPath));
    File vf = UserFiles.open(victimPath, "r");
    size_t victimBytes = vf ? vf.size() : 0;
    if (vf) vf.close();
    UserFiles.remove(victimPath);
    s_ids.erase(s_ids.begin());
    s_totalSmsBytes = (victimBytes >= s_totalSmsBytes) ? 0 : s_totalSmsBytes - victimBytes;
    if (victim == id) {
      --s_nextId;
      unlockStore();
      LOG("SMSSTORE", "新短信无法满足 20%% 保留空间，已回滚");
      return false;
    }
  }

  if (outId) *outId = id;
  Nvs::putUInt("sms_meta", "next_id", s_nextId);
  unlockStore();
  return true;
}

}  // namespace

void SmsStore::init() {
  if (s_initialized) return;
  s_mutex = xSemaphoreCreateMutex();
  s_initialized = true;
  lockStore();
  if (Storage::userReady()) rebuildIndexUnlocked();
  unlockStore();
  LOG("SMSSTORE", "短信存储已加载，下一条ID=%lu", (unsigned long)s_nextId);
}

bool SmsStore::addInbound(const String& address, const String& body,
                          const String& timestamp, bool blocked, bool adminCommand,
                          uint32_t* outId) {
  uint8_t flags = (blocked ? SMS_FLAG_BLOCKED : 0) | (adminCommand ? SMS_FLAG_ADMIN : 0);
  return addRecord(SMS_DIR_IN, SMS_STATUS_RECEIVED, flags, address, body, timestamp, outId);
}

bool SmsStore::addOutbound(const String& address, const String& body,
                           const String& timestamp, bool accepted,
                           uint32_t* outId) {
  return addRecord(SMS_DIR_OUT, accepted ? SMS_STATUS_ACCEPTED : SMS_STATUS_FAILED,
                   0, address, body, timestamp, outId);
}

bool SmsStore::get(uint32_t id, StoredSms& out, size_t maxBodyBytes) {
  if (!s_initialized) init();
  lockStore();
  bool ok = readRecordUnlocked(id, out, maxBodyBytes);
  unlockStore();
  return ok;
}

void SmsStore::listIds(std::vector<uint32_t>& ids, bool ascending) {
  if (!s_initialized) init();
  lockStore();
  ids = s_ids;
  if (!ascending) std::reverse(ids.begin(), ids.end());
  unlockStore();
}

SmsStorageStats SmsStore::stats() {
  if (!s_initialized) init();
  lockStore();
  SmsStorageStats s;
  s.fsTotal = UserFiles.totalBytes();
  s.fsUsed = UserFiles.usedBytes();
  s.fsFree = (s.fsTotal > s.fsUsed) ? s.fsTotal - s.fsUsed : 0;
  s.reserveBytes = reserveBytes(s.fsTotal);
  s.count = s_ids.size();
  s.smsBytes = s_totalSmsBytes;
  size_t reclaimUpper = s_ids.size() * kBlockSize;
  s.canStore = (s.fsTotal > s.reserveBytes + kWriteMargin) &&
               (s.fsFree + reclaimUpper >= s.reserveBytes + kWriteMargin);
  unlockStore();
  return s;
}

uint32_t SmsStore::latestId() {
  if (!s_initialized) init();
  lockStore();
  uint32_t maxId = s_ids.empty() ? 0 : s_ids.back();
  unlockStore();
  return maxId;
}

bool SmsStore::isReserveSafe() {
  if (!s_initialized) init();
  size_t total = UserFiles.totalBytes();
  return (size_t)UserFiles.usedBytes() + reserveBytes(total) <= total;
}

String SmsStore::idString(uint32_t id) {
  char buf[9];
  snprintf(buf, sizeof(buf), "%08lX", (unsigned long)id);
  return String(buf);
}

bool SmsStore::parseId(const String& text, uint32_t& id) {
  if (text.length() == 0 || text.length() > 8) return false;
  uint32_t value = 0;
  for (unsigned int i = 0; i < text.length(); ++i) {
    char c = text.charAt(i);
    uint8_t d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else return false;
    value = (value << 4) | d;
  }
  if (value == 0) return false;
  id = value;
  return true;
}
