// TwinSignal hardware identification only. This sketch does not drive GPIO.
// SPDX-License-Identifier: Apache-2.0

#include <Arduino.h>

#if !defined(ARDUINO_ARCH_ESP32)
#error "Select an Espressif ESP32 board target."
#endif

void setup() {
  Serial.begin(115200);

  // Give a USB CDC Serial Monitor time to connect, but never wait indefinitely.
  const uint32_t waitStartedMs = millis();
  while (!Serial && static_cast<uint32_t>(millis() - waitStartedMs) < 5000u) {
    delay(10);
  }

  const uint32_t flashBytes = ESP.getFlashChipSize();

  Serial.println();
  Serial.println("TwinSignal hardware identification");
  Serial.printf("Chip model: %s\n", ESP.getChipModel());
  Serial.printf("Chip revision: %u\n", static_cast<unsigned>(ESP.getChipRevision()));
  Serial.printf("CPU frequency: %u MHz\n", static_cast<unsigned>(ESP.getCpuFreqMHz()));
  Serial.print("Flash size: ");
  Serial.print(flashBytes);
  Serial.print(" bytes (");
  Serial.print(flashBytes / (1024u * 1024u));
  Serial.println(" MiB)");
  Serial.println("Identification complete; no GPIO pins were driven.");
}

void loop() {}
