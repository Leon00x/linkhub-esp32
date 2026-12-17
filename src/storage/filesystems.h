#pragma once
#include <LittleFS.h>

// Arduino's global LittleFS instance serves web assets only.
extern fs::LittleFSFS UserFiles;
namespace Storage {
  void mount();
  bool webReady();
  bool userReady();
}
