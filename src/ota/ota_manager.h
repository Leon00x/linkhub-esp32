#pragma once
#include <Arduino.h>

class Ota {
public:
  // Keep existing API version reporting; no firmware or filesystem OTA writer.
  static String version();
};
