#pragma once
#include "push_snapshot.h"
#include <type_traits>

namespace PushSnapshotFormat {
const size_t kMaxField[] = {384, 1536, 1024, 1024, 4096, 512, 128};
constexpr int kNumberFields = 7;

template<typename Text>
bool readString(Reader& reader, Text& out, size_t max) {
  size_t length = 0;
  const auto* bytes = reader.text(length);
  if (!reader.ok || length > max) return false;
  out = "";
  return !length || (out.reserve(length) && out.concat(reinterpret_cast<const char*>(bytes), length));
}

template<typename Config>
bool encode(Writer& w, const Config& cfg, uint32_t revision) {
  if (cfg.count < 1 || cfg.count > 10 || !revision ||
      (cfg.strategy != 0 && cfg.strategy != 1)) return false;
  w.u32(Magic);
  w.u32(revision);
  w.u8(static_cast<uint8_t>(cfg.strategy));
  w.u8(static_cast<uint8_t>(cfg.count));
  for (int i = 0; i < cfg.count; ++i) {
    const auto& ch = cfg.channels[i];
    const bool isBark = official(static_cast<unsigned>(ch.type), ch.url.c_str());
    if (static_cast<unsigned>(ch.type) > 12 || ch.barkTtl > MaxTtl ||
        (!isBark && (ch.barkDeviceKey.length() || ch.barkGroup.length() || ch.barkTtl))) return false;
    w.u8(static_cast<uint8_t>(ch.type));
    w.u8((ch.enabled ? 1 : 0) | (ch.retryOnFail ? 2 : 0));
    w.u32(ch.barkTtl);
    const typename std::decay<decltype(ch.name)>::type* fields[] = {&ch.name, &ch.url, &ch.key1, &ch.key2, &ch.customBody,
                              &ch.barkDeviceKey, &ch.barkGroup};
    for (int j = 0; j < kNumberFields; ++j) {
      const size_t length = fields[j]->length();
      if (length > kMaxField[j] || strlen(fields[j]->c_str()) != length) return false;
      w.text(fields[j]->c_str(), length);
    }
  }
  return w.ok;
}

template<typename Config>
bool decode(Reader& r, Config& result) {
  if (r.u32() != Magic) return false;
  result.revision = r.u32();
  const auto strategy = r.u8();
  const auto count = r.u8();
  if (!result.revision || strategy > 1 || count < 1 || count > 10) return false;
  result.count = count;
  result.strategy = static_cast<decltype(result.strategy)>(strategy);
  for (int i = 0; i < count; ++i) {
    auto& ch = result.channels[i];
    auto type = r.u8(), flags = r.u8();
    if (type > 12 || flags > 3) return false;
    ch.type = static_cast<decltype(ch.type)>(type);
    ch.enabled = flags & 1;
    ch.retryOnFail = flags & 2;
    ch.barkTtl = r.u32();
    if (ch.barkTtl > MaxTtl) return false;
    typename std::decay<decltype(ch.name)>::type* fields[] = {&ch.name, &ch.url, &ch.key1, &ch.key2, &ch.customBody,
                        &ch.barkDeviceKey, &ch.barkGroup};
    for (int j = 0; j < kNumberFields; ++j)
      if (!readString(r, *fields[j], kMaxField[j])) return false;
    if (!official(static_cast<unsigned>(ch.type), ch.url.c_str()) &&
        (ch.barkDeviceKey.length() || ch.barkGroup.length() || ch.barkTtl)) return false;
  }
  return r.ok && !r.left;
}

// A legacy single key was already being used by every persisted official Bark row.
template<typename Channel, typename Text>
bool inheritLegacy(Channel& channel, const Text& key, const Text& group, uint32_t ttl) {
  if (!official(static_cast<unsigned>(channel.type), channel.url.c_str())) return false;
  channel.barkDeviceKey = key;
  channel.barkGroup = group;
  channel.barkTtl = ttl > MaxTtl ? MaxTtl : ttl;
  return true;
}

template<typename Channel>
bool canRetainOfficial(const Channel& next, bool hasOrigin, const Channel& old) {
  return hasOrigin && official(static_cast<unsigned>(next.type), next.url.c_str()) &&
      official(static_cast<unsigned>(old.type), old.url.c_str());
}
} // namespace PushSnapshotFormat
