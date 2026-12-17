#include "api_key_store.h"
#include "../logger/logger.h"
#include <Preferences.h>
#include <esp_random.h>
#include <mbedtls/sha256.h>
#include <string.h>
#include <time.h>

namespace {

constexpr char kNamespace[] = "api_keys";
constexpr uint32_t kRecordMagic = 0x314B4153;  // "SAK1"
constexpr size_t kHashLen = 32;
constexpr size_t kNameMax = 32;
constexpr size_t kPrefixMax = 13;  // smsf_ + 8 hex

struct PersistKey {
  uint32_t magic;
  uint32_t id;
  uint32_t createdAt;
  uint8_t  scopes;
  uint8_t  nameLen;
  uint8_t  prefixLen;
  uint8_t  reserved;
  char     name[kNameMax + 1];
  char     prefix[kPrefixMax + 1];
  uint8_t  hash[kHashLen];
};

struct RamKey {
  bool     used = false;
  uint32_t id = 0;
  uint32_t createdAt = 0;
  uint8_t  scopes = 0;
  char     name[kNameMax + 1] = {};
  char     prefix[kPrefixMax + 1] = {};
  uint8_t  hash[kHashLen] = {};
};

RamKey s_keys[API_KEY_MAX];
bool s_initialized = false;

void slotName(int slot, char out[4]) {
  out[0] = 'k';
  out[1] = (char)('0' + slot);
  out[2] = '\0';
}

String clipUtf8(const String& input, size_t maxBytes) {
  if (input.length() <= maxBytes) return input;
  size_t n = maxBytes;
  while (n > 0 && (((uint8_t)input[n]) & 0xC0) == 0x80) --n;
  return input.substring(0, n);
}

String makeKey(uint8_t raw[kHashLen]) {
  static const char hex[] = "0123456789abcdef";
  esp_fill_random(raw, kHashLen);
  String key;
  key.reserve(5 + kHashLen * 2);
  key = "smsf_";
  for (size_t i = 0; i < kHashLen; ++i) {
    key += hex[raw[i] >> 4];
    key += hex[raw[i] & 0x0F];
  }
  return key;
}

void hashKey(const String& key, uint8_t out[kHashLen]) {
  mbedtls_sha256_ret(reinterpret_cast<const unsigned char*>(key.c_str()),
                     key.length(), out, 0);
}

void fillPersist(const RamKey& k, PersistKey& p) {
  memset(&p, 0, sizeof(p));
  p.magic = kRecordMagic;
  p.id = k.id;
  p.createdAt = k.createdAt;
  p.scopes = k.scopes;
  p.nameLen = (uint8_t)strlen(k.name);
  p.prefixLen = (uint8_t)strlen(k.prefix);
  memcpy(p.name, k.name, p.nameLen);
  memcpy(p.prefix, k.prefix, p.prefixLen);
  memcpy(p.hash, k.hash, kHashLen);
}

bool saveSlot(int slot, const RamKey& k) {
  PersistKey p;
  fillPersist(k, p);
  char keyName[4];
  slotName(slot, keyName);
  Preferences prefs;
  if (!prefs.begin(kNamespace, false)) return false;
  size_t written = prefs.putBytes(keyName, &p, sizeof(p));
  prefs.end();
  return written == sizeof(p);
}

void removeSlot(int slot) {
  char keyName[4];
  slotName(slot, keyName);
  Preferences prefs;
  if (!prefs.begin(kNamespace, false)) return;
  prefs.remove(keyName);
  prefs.end();
}

uint8_t loadedScopesCount(const RamKey& k) {
  uint8_t n = 0;
  for (uint8_t bit = 1; bit; bit <<= 1) if (k.scopes & bit) ++n;
  return n;
}

}  // namespace

void ApiKeyStore::init() {
  if (s_initialized) return;
  memset(s_keys, 0, sizeof(s_keys));
  Preferences prefs;
  if (prefs.begin(kNamespace, true)) {
    for (int i = 0; i < API_KEY_MAX; ++i) {
      char keyName[4];
      slotName(i, keyName);
      if (!prefs.isKey(keyName) || prefs.getBytesLength(keyName) != sizeof(PersistKey)) continue;
      PersistKey p;
      if (prefs.getBytes(keyName, &p, sizeof(p)) != sizeof(p) ||
          p.magic != kRecordMagic || p.id == 0 || p.scopes == 0 ||
          (p.scopes & ~API_SCOPES_ALL) != 0 || p.nameLen == 0 ||
          p.nameLen > kNameMax || p.prefixLen == 0 || p.prefixLen > kPrefixMax) {
        continue;
      }
      RamKey& k = s_keys[i];
      k.used = true;
      k.id = p.id;
      k.createdAt = p.createdAt;
      k.scopes = p.scopes;
      memcpy(k.name, p.name, p.nameLen);
      k.name[p.nameLen] = '\0';
      memcpy(k.prefix, p.prefix, p.prefixLen);
      k.prefix[p.prefixLen] = '\0';
      memcpy(k.hash, p.hash, kHashLen);
    }
    prefs.end();
  }
  s_initialized = true;
  LOG("APIKEY", "API Key 已加载，共 %d 个", count());
}

int ApiKeyStore::count() {
  if (!s_initialized) init();
  int n = 0;
  for (int i = 0; i < API_KEY_MAX; ++i) if (s_keys[i].used) ++n;
  return n;
}

int ApiKeyStore::list(ApiKeyInfo out[API_KEY_MAX]) {
  if (!s_initialized) init();
  int n = 0;
  for (int i = 0; i < API_KEY_MAX; ++i) {
    const RamKey& k = s_keys[i];
    if (!k.used) continue;
    out[n].id = k.id;
    out[n].createdAt = k.createdAt;
    out[n].scopes = k.scopes;
    out[n].name = k.name;
    out[n].prefix = k.prefix;
    ++n;
  }
  return n;
}

bool ApiKeyStore::create(const String& nameIn, uint8_t scopes,
                         ApiKeyInfo& info, String& fullKey) {
  if (!s_initialized) init();
  if (scopes == 0 || (scopes & ~API_SCOPES_ALL) != 0) return false;
  String name = nameIn;
  name.trim();
  if (name.length() == 0) return false;
  if (name.length() > kNameMax) name = clipUtf8(name, kNameMax);
  if (name.length() == 0) return false;

  int slot = -1;
  for (int i = 0; i < API_KEY_MAX; ++i) {
    if (!s_keys[i].used) { slot = i; break; }
  }
  if (slot < 0) return false;

  fullKey = makeKey(s_keys[slot].hash);  // 临时借用 hash 缓冲区生成随机数
  uint32_t id = 0;
  do {
    esp_fill_random(&id, sizeof(id));
    bool clash = (id == 0);
    for (int i = 0; i < API_KEY_MAX && !clash; ++i) {
      if (s_keys[i].used && s_keys[i].id == id) clash = true;
    }
    if (!clash) break;
  } while (true);

  RamKey& k = s_keys[slot];
  memset(&k, 0, sizeof(k));
  k.used = true;
  k.id = id;
  k.createdAt = (uint32_t)time(nullptr);
  k.scopes = scopes;
  strncpy(k.name, name.c_str(), kNameMax);
  String prefix = fullKey.substring(0, kPrefixMax);
  strncpy(k.prefix, prefix.c_str(), kPrefixMax);
  hashKey(fullKey, k.hash);

  if (!saveSlot(slot, k)) {
    memset(&k, 0, sizeof(k));
    fullKey = "";
    LOG("APIKEY", "Key 保存到 NVS 失败");
    return false;
  }

  info.id = k.id;
  info.createdAt = k.createdAt;
  info.scopes = k.scopes;
  info.name = k.name;
  info.prefix = k.prefix;
  LOG("APIKEY", "已创建 Key %s（id=%08lX，权限数=%u）",
      k.prefix, (unsigned long)k.id, loadedScopesCount(k));
  return true;
}

bool ApiKeyStore::update(uint32_t id, const String& nameIn, uint8_t scopes,
                         ApiKeyInfo* info) {
  if (!s_initialized) init();
  if (id == 0 || scopes == 0 || (scopes & ~API_SCOPES_ALL) != 0) return false;
  String name = nameIn;
  name.trim();
  if (name.length() == 0) return false;
  if (name.length() > kNameMax) name = clipUtf8(name, kNameMax);
  if (name.length() == 0) return false;

  for (int i = 0; i < API_KEY_MAX; ++i) {
    if (!s_keys[i].used || s_keys[i].id != id) continue;
    RamKey next = s_keys[i];
    next.scopes = scopes;
    memset(next.name, 0, sizeof(next.name));
    strncpy(next.name, name.c_str(), kNameMax);
    if (!saveSlot(i, next)) {
      LOG("APIKEY", "Key 更新保存到 NVS 失败（id=%08lX）", (unsigned long)id);
      return false;
    }
    s_keys[i] = next;
    if (info) {
      info->id = next.id;
      info->createdAt = next.createdAt;
      info->scopes = next.scopes;
      info->name = next.name;
      info->prefix = next.prefix;
    }
    LOG("APIKEY", "已更新 Key %s（id=%08lX，权限数=%u）",
        next.prefix, (unsigned long)id, loadedScopesCount(next));
    return true;
  }
  return false;
}

bool ApiKeyStore::revoke(uint32_t id) {
  if (!s_initialized) init();
  if (id == 0) return false;
  for (int i = 0; i < API_KEY_MAX; ++i) {
    if (!s_keys[i].used || s_keys[i].id != id) continue;
    String prefix = s_keys[i].prefix;
    removeSlot(i);
    memset(&s_keys[i], 0, sizeof(s_keys[i]));
    LOG("APIKEY", "已撤销 Key %s（id=%08lX）", prefix.c_str(), (unsigned long)id);
    return true;
  }
  return false;
}

uint8_t ApiKeyStore::authenticate(const String& fullKey, uint32_t* keyId) {
  if (!s_initialized) init();
  if (fullKey.length() != 69 || !fullKey.startsWith("smsf_")) return 0;
  uint8_t digest[kHashLen];
  hashKey(fullKey, digest);
  for (int i = 0; i < API_KEY_MAX; ++i) {
    const RamKey& k = s_keys[i];
    if (!k.used) continue;
    uint8_t diff = 0;
    for (size_t j = 0; j < kHashLen; ++j) diff |= digest[j] ^ k.hash[j];
    if (diff == 0) {
      if (keyId) *keyId = k.id;
      return k.scopes;
    }
  }
  return 0;
}
