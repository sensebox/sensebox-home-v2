#pragma once

#include "Clock.h"
#include "Health.h"
#include "LatestValues.h"
#include "LmicTransport.h"
#include "OsemUplink.h"
#include "RainTotal.h"
#include "SdStore.h"
#include "SelfTest.h"
#include "SensorManager.h"
#include "StationConfig.h"
#include "WifiStation.h"

// Objects the serial console needs to inspect. Owned by main.cpp.
struct App {
  Clock& clock;
  HealthRegistry& health;
  config::StationConfig& config;
  SensorManager& sensors;
  const LatestValues& latest;  // most recent value per sensor and phenomenon
  const RainTotal& rain;       // last 24 hours
  LmicTransport& lora;
  SdStore& storage;
  const WifiStation& wifi;
  const SelfTest& selfTest;
  bool safeMode;
  bool serviceMode;  // sensors and LoRaWAN are not running; see BootMode.h
  const OsemUplink* osem = nullptr;  // nullptr: nothing is uploaded to the openSenseMap
};
