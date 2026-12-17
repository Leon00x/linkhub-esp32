#include "../src/config/push_snapshot_codec.h"
#include <assert.h>
#include <string>
#include <vector>

namespace pf = PushSnapshotFormat;

struct Text : std::string {
  using std::string::basic_string;
  using std::string::operator=;
  bool reserve(size_t n) {
    std::string::reserve(n);
    return true;
  }
  bool concat(const char* p, size_t n) {
    append(p, n);
    return true;
  }
};

struct Channel {
  unsigned type = 0;
  bool enabled = false, retryOnFail = false;
  uint32_t barkTtl = 0;
  Text name, url, key1, key2, customBody, barkDeviceKey, barkGroup;
};

struct Config {
  uint32_t revision = 0;
  int strategy = 0, count = 0;
  Channel channels[10];
};

Channel official(const char* name) {
  Channel ch;
  ch.type = 2;
  ch.enabled = true;
  ch.url = pf::OfficialUrl;
  ch.name = name;
  return ch;
}

// Test double models a 20 KiB shared NVS that may need space for both
// old and new atomic records. The original record is untouched on failure.
struct NvsFixture {
  static constexpr size_t capacity = 20 * 1024;
  size_t other = 0;
  std::vector<uint8_t> persisted;
  bool fail = false;

  bool store(const Config& config, uint32_t revision) {
    std::vector<uint8_t> candidate(pf::MaxBytes);
    pf::Writer output(candidate.data(), candidate.size());
    if (!pf::encode(output, config, revision) || fail ||
        other + persisted.size() + output.size > capacity) return false;
    candidate.resize(output.size);
    persisted.swap(candidate);
    return true;
  }

  bool load(Config& config) const {
    pf::Reader reader(persisted.data(), persisted.size());
    return pf::decode(reader, config);
  }
};

int main() {
  assert(pf::token("fake-key-ONE"));
  assert(!pf::token("fake+key&redirect=x"));
  assert(!pf::token(""));
  assert(pf::nextRevision(UINT32_MAX) == 1);

  Config old;
  old.count = 3;
  old.channels[0] = official("Living room");
  old.channels[1] = official("Work");
  old.channels[1].enabled = false;
  old.channels[2] = official("Custom");
  old.channels[2].url = "https://custom.invalid/push";

  for (int i = 0; i < old.count; ++i)
    assert(pf::inheritLegacy(old.channels[i], Text("synthetic-LEGACY"), Text("old-group"), 60) == (i < 2));
  assert(old.channels[0].barkDeviceKey == "synthetic-LEGACY");
  assert(old.channels[1].barkDeviceKey == "synthetic-LEGACY" && !old.channels[1].enabled);
  assert(old.channels[2].barkDeviceKey.empty());

  NvsFixture nvs;
  nvs.other = 7 * 1024;
  assert(nvs.store(old, 1));
  Config loaded;
  assert(nvs.load(loaded) && loaded.revision == 1);
  assert(loaded.channels[0].barkGroup == "old-group" && loaded.channels[0].barkTtl == 60);
  loaded.channels[0].barkDeviceKey = "test-device-ONE";
  loaded.channels[1].barkDeviceKey = "test-device-TWO";
  loaded.channels[1].enabled = true;
  assert(nvs.store(loaded, 2));
  assert(nvs.load(loaded));
  assert(loaded.channels[0].barkDeviceKey == "test-device-ONE");
  assert(loaded.channels[1].barkDeviceKey == "test-device-TWO");

  Config reorder;
  reorder.count = 3;
  reorder.channels[0] = official("Work");
  reorder.channels[1] = official("Living room");
  reorder.channels[2] = official("Duplicated without key");
  uint16_t used = 0;
  for (int i = 0; i < 2; ++i) {
    const int oldIndex = 1 - i;
    assert(pf::claimOrigin(oldIndex, loaded.count, used));
    assert(pf::canRetainOfficial(reorder.channels[i], true, loaded.channels[oldIndex]));
    reorder.channels[i].barkDeviceKey = loaded.channels[oldIndex].barkDeviceKey;
  }
  assert(!pf::claimOrigin(1, loaded.count, used));
  assert(!pf::claimOrigin(10, loaded.count, used));
  assert(!pf::canRetainOfficial(reorder.channels[2], false, loaded.channels[0]));
  assert(!pf::canRetainOfficial(reorder.channels[2], true, loaded.channels[2]));
  assert(reorder.channels[2].barkDeviceKey.empty());
  reorder.channels[2].enabled = false;

  // Near-full NVS or failed write: previous two independent keys retain their routing.
  auto before = nvs.persisted;
  nvs.fail = true;
  assert(!nvs.store(reorder, 3) && before == nvs.persisted);
  nvs.fail = false;
  nvs.other = NvsFixture::capacity - nvs.persisted.size() - 1;
  assert(!nvs.store(reorder, 3) && before == nvs.persisted);
  Config previous;
  assert(nvs.load(previous) && previous.revision == 2);
  assert(previous.channels[0].barkDeviceKey == "test-device-ONE" &&
         previous.channels[1].barkDeviceKey == "test-device-TWO");
  nvs.other = 7 * 1024;
  assert(nvs.store(reorder, 3) && nvs.load(previous));
  assert(previous.channels[0].barkDeviceKey == "test-device-TWO");
  assert(previous.channels[1].barkDeviceKey == "test-device-ONE");
  assert(previous.channels[2].barkDeviceKey.empty() && !previous.channels[2].enabled);
  previous.channels[1].barkDeviceKey.clear(); // deliberate removal while disabling
  previous.channels[1].enabled = false;
  previous.count = 2;                         // delete the last row
  assert(nvs.store(previous, 4));
  Config afterDelete;
  assert(nvs.load(afterDelete) && afterDelete.count == 2 && afterDelete.revision == 4);
  assert(afterDelete.channels[0].barkDeviceKey == "test-device-TWO");
  assert(afterDelete.channels[1].barkDeviceKey.empty() && !afterDelete.channels[1].enabled);

  // Size limit and corrupt record are rejected, not interpreted as legacy.
  Config oversized;
  oversized.count = 10;
  for (auto& ch : oversized.channels) {
    ch = official("sample");
    ch.customBody.assign(4096, 'a');
  }
  before = nvs.persisted;
  assert(!nvs.store(oversized, 5) && before == nvs.persisted);
  auto wrong = nvs.persisted;
  wrong[0] = 0;
  pf::Reader corrupt(wrong.data(), wrong.size());
  assert(!pf::decode(corrupt, afterDelete));
  pf::Reader truncated(before.data(), before.size() - 1);
  assert(!pf::decode(truncated, afterDelete));
  previous.channels[0].url = "https://unintended.invalid/push";
  assert(!nvs.store(previous, 5)); // Never store an official key for a custom URL.
}
