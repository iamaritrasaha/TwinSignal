// TwinSignal isolated low-voltage GPIO loopback check.
// Do not connect LEDs, vehicle wiring, or any signal above 3.3 V.
// SPDX-License-Identifier: Apache-2.0

#include <Arduino.h>

constexpr uint8_t GPIO_LEFT_DATA = 4;
constexpr uint8_t GPIO_RIGHT_DATA = 5;
constexpr uint8_t GPIO_BRAKE_INPUT = 3;
constexpr uint8_t GPIO_LEFT_INPUT = 0;
constexpr uint8_t GPIO_RIGHT_INPUT = 1;
constexpr uint32_t REPORT_INTERVAL_MS = 250;

uint8_t lastOutputPhase = 0xFF;
uint32_t lastReportMs = 0;

void setup() {
  Serial.begin(115200);

  const uint32_t waitStartedMs = millis();
  while (!Serial && static_cast<uint32_t>(millis() - waitStartedMs) < 5000u) {
    delay(10);
  }

  pinMode(GPIO_BRAKE_INPUT, INPUT_PULLUP);
  pinMode(GPIO_LEFT_INPUT, INPUT_PULLDOWN);
  pinMode(GPIO_RIGHT_INPUT, INPUT_PULLDOWN);
  pinMode(GPIO_LEFT_DATA, OUTPUT);
  pinMode(GPIO_RIGHT_DATA, OUTPUT);
  digitalWrite(GPIO_LEFT_DATA, LOW);
  digitalWrite(GPIO_RIGHT_DATA, LOW);

  Serial.println();
  Serial.println("TwinSignal GPIO check: isolated bench use only");
  Serial.println("Loopback GPIO4->GPIO0 and GPIO5->GPIO1 through 1k resistors.");
  Serial.println("Then test GPIO3 to GND and GPIO0/1 to 3V3, one input at a time.");
  Serial.println("Never apply 5V or a motorcycle signal to a GPIO.");
}

void loop() {
  const uint32_t nowMs = millis();
  const uint8_t phase = static_cast<uint8_t>((nowMs / 1000u) % 4u);

  // Exercise the two output pins in all four combinations, at 3.3 V logic.
  if (phase != lastOutputPhase) {
    digitalWrite(GPIO_LEFT_DATA, (phase & 0x01u) ? HIGH : LOW);
    digitalWrite(GPIO_RIGHT_DATA, (phase & 0x02u) ? HIGH : LOW);
    lastOutputPhase = phase;
  }

  if (static_cast<uint32_t>(nowMs - lastReportMs) < REPORT_INTERVAL_MS) return;
  lastReportMs = nowMs;

  Serial.printf(
      "phase=%u GPIO4out=%u GPIO0in=%u GPIO5out=%u GPIO1in=%u GPIO3brake=%s\n",
      static_cast<unsigned>(phase),
      static_cast<unsigned>(digitalRead(GPIO_LEFT_DATA)),
      static_cast<unsigned>(digitalRead(GPIO_LEFT_INPUT)),
      static_cast<unsigned>(digitalRead(GPIO_RIGHT_DATA)),
      static_cast<unsigned>(digitalRead(GPIO_RIGHT_INPUT)),
      digitalRead(GPIO_BRAKE_INPUT) == LOW ? "ACTIVE" : "inactive"
  );
}
