#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace PushSnapshotFormat {
// Compact atomic NVS blob. Bounded below the 20 KiB shared partition and
// checked by actual NVS putBytes; other records/legacy data can still fill NVS.
constexpr size_t MaxBytes = 12288;
constexpr uint32_t Magic = 0x3250484c; // LHP2
constexpr uint32_t MaxTtl = 2592000;
constexpr char OfficialUrl[] = "https://api.day.app/push";

inline bool official(unsigned type, const char* url) {
  return type == 2 && strcmp(url, OfficialUrl) == 0;
}

inline bool token(const char* key) {
  size_t n = strlen(key);
  if (!n || n > 128) return false;
  for (const char* p = key; *p; ++p) {
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
          (*p >= '0' && *p <= '9') || *p == '-' || *p == '_')) return false;
  }
  return true;
}

inline bool claimOrigin(int index, int count, uint16_t& used) {
  if (index < 0 || index >= count || index >= 10 || (used & (1u << index))) return false;
  used |= (1u << index);
  return true;
}

inline uint32_t nextRevision(uint32_t current) {
  return current == UINT32_MAX ? 1 : current + 1;
}

struct Writer {
  uint8_t* data;
  size_t limit;
  size_t size = 0;
  bool ok = true;
  Writer(uint8_t* bytes, size_t capacity) : data(bytes), limit(capacity) {}
  bool append(const void* value, size_t count) {
    if (!ok || count > limit - size) { ok = false; return false; }
    if (count) memcpy(data + size, value, count);
    size += count;
    return true;
  }
  void u8(uint8_t v) { append(&v, sizeof(v)); }
  void u16(uint16_t v) {
    const uint8_t bytes[] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)};
    append(bytes, sizeof(bytes));
  }
  void u32(uint32_t v) {
    u16(static_cast<uint16_t>(v));
    u16(static_cast<uint16_t>(v >> 16));
  }
  void text(const char* str, size_t length) {
    if (length > UINT16_MAX) { ok = false; return; }
    u16(static_cast<uint16_t>(length));
    append(str, length);
  }
};

struct Reader {
  const uint8_t* data;
  size_t left;
  bool ok = true;
  Reader(const uint8_t* bytes, size_t length) : data(bytes), left(length) {}
  const uint8_t* take(size_t count) {
    if (!ok || count > left) { ok = false; return nullptr; }
    auto* span = data;
    data += count;
    left -= count;
    return span;
  }
  uint8_t u8() { auto* p = take(1); return p ? p[0] : 0; }
  uint16_t u16() {
    auto* p = take(2);
    return p ? (uint16_t(p[1]) << 8) | p[0] : 0;
  }
  uint32_t u32() {
    const uint32_t low = u16(), high = u16();
    return (high << 16) | low;
  }
  const uint8_t* text(size_t& length) {
    length = u16();
    const auto* value = take(length);
    if (value && length && memchr(value, 0, length)) { ok = false; return nullptr; }
    return value;
  }
};
} // namespace PushSnapshotFormat
