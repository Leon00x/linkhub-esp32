#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>

namespace WebAuthCore {
constexpr size_t TokenBytes = 32;
constexpr uint64_t SessionLifetime = 12 * 60 * 60;
constexpr uint64_t IdleLifetime = 60 * 60;

// Comparison is independent of matching prefix; callers use fixed-sized digests.
inline bool sameBytes(const void* lhs, const void* rhs, size_t n) {
  auto a = static_cast<const uint8_t*>(lhs);
  auto b = static_cast<const uint8_t*>(rhs);
  uint8_t diff = 0;
  for (size_t i = 0; i < n; ++i) diff |= a[i] ^ b[i];
  return diff == 0;
}

inline bool pagePath(const char* p) {
  static const char* const pages[] = {
    "/", "/push", "/wifi", "/mobile", "/sms", "/agents", "/settings",
    "/tools", "/tools/diagnostics", "/tools/maintenance", "/tools/ota", "/keys"
  };
  for (auto page : pages) if (strcmp(p, page) == 0) return true;
  return false;
}

inline bool oldApiPath(const char* p) {
  // Push diagnostics are new and require the same-origin web admin session.
  if (strcmp(p, "/api/push/test") == 0) return false;
  // Former password-authenticated management API only, not HTML, login, or Bearer v1.
  return (strncmp(p, "/api/", 5) == 0 && strncmp(p, "/api/v1/", 8) != 0) ||
         strcmp(p, "/sendsms") == 0 || strcmp(p, "/query") == 0 ||
         strcmp(p, "/flight") == 0 || strcmp(p, "/ping") == 0 ||
         strcmp(p, "/at") == 0 || strcmp(p, "/at/session") == 0 ||
         strcmp(p, "/at/command") == 0 || strcmp(p, "/at/exchange") == 0 ||
         strcmp(p, "/events/calls") == 0;
}

inline bool legacyActionGet(const char* p) {
  return strcmp(p, "/flight") == 0 || strcmp(p, "/at") == 0 ||
         strcmp(p, "/api/wifi/scan") == 0 || strcmp(p, "/api/mobile/operators") == 0 ||
         strcmp(p, "/api/tools/reset-token") == 0;
}

inline bool browserContext(const char* origin, const char* ref, const char* fetchSite,
                           const char* expected, bool nativeForm, bool explicitHeader) {
  if (*fetchSite && strcmp(fetchSite, "same-origin") != 0) return false;
  if (*origin && strcasecmp(origin, expected) != 0) return false;
  const size_t n = strlen(expected);
  if (*ref && (strlen(ref) <= n || ref[n] != '/' ||
               strncasecmp(ref, expected, n) != 0)) return false;
  return nativeForm ? *origin || *ref || strcmp(fetchSite, "same-origin") == 0
                    : explicitHeader;
}

class Sessions {
  struct Session { uint8_t digest[TokenBytes]; uint64_t issued; uint64_t seen; bool active; };
  Session slots[6]{};
  static bool live(const Session& s, uint64_t now) {
    return s.active && now - s.issued < SessionLifetime && now - s.seen < IdleLifetime;
  }
public:
  bool use(const uint8_t* digest, uint64_t now) {
    for (auto& s : slots) {
      if (!live(s, now)) { s.active = false; continue; }
      if (sameBytes(s.digest, digest, TokenBytes)) { s.seen = now; return true; }
    }
    return false;
  }
  void issue(const uint8_t* digest, uint64_t now) {
    Session* slot = &slots[0];
    for (auto& s : slots) {
      if (!live(s, now)) { slot = &s; break; }
      if (s.seen < slot->seen) slot = &s;
    }
    memcpy(slot->digest, digest, TokenBytes);
    slot->issued = slot->seen = now;
    slot->active = true;
  }
  void revoke(const uint8_t* digest) {
    for (auto& s : slots) if (sameBytes(s.digest, digest, TokenBytes)) s = {};
  }
  void revokeAll() { for (auto& s : slots) s = {}; }
};

class Failures {
  struct Bucket { uint32_t ip; uint64_t start; uint8_t count; bool used; };
  static constexpr uint64_t Window = 60;
  Bucket clients[8]{};
  Bucket total{};
  static bool live(const Bucket& b, uint64_t now) { return b.used && now - b.start < Window; }
public:
  bool limited(uint32_t ip, uint64_t now) const {
    if (live(total, now) && total.count >= 30) return true;
    for (const auto& b : clients) if (live(b, now) && b.ip == ip) return b.count >= 6;
    return false;
  }
  void failed(uint32_t ip, uint64_t now) {
    if (!live(total, now)) total = {0, now, 0, true};
    if (total.count < 255) ++total.count;
    Bucket* slot = &clients[0];
    for (auto& b : clients) {
      if (live(b, now) && b.ip == ip) { if (b.count < 255) ++b.count; return; }
      if (!live(b, now) || (live(*slot, now) && b.start < slot->start)) slot = &b;
    }
    *slot = {ip, now, 1, true};
  }
};
}  // namespace WebAuthCore
