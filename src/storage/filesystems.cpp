#include "filesystems.h"

// Distinct partition labels and VFS paths. Never format either partition at boot.
fs::LittleFSFS UserFiles;
namespace {
  bool webMounted = false;
  bool userMounted = false;
}

void Storage::mount() {
  webMounted = LittleFS.begin(false, "/linkweb", 10, "web");
  userMounted = UserFiles.begin(false, "/linkdata", 10, "userdata");
}

bool Storage::webReady() { return webMounted; }
bool Storage::userReady() { return userMounted; }
