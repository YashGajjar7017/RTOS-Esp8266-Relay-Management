#pragma once
#include <Arduino.h>

void avSerialRingPush(uint8_t c);
String avSerialRingRead();

/**
 * Mirrors all 115200 baud UART debug output into a fixed-size 2 KB circular RAM
 * buffer (zero dynamic allocation) so Admins connected via Local AP can inspect
 * real-time hardware serial traces on the phone app.
 */
class AvSerialTee : public Print {
public:
  using Print::write;
  void begin(unsigned long baud) { ::Serial.begin(baud); }
  void flush() { ::Serial.flush(); }
  int available() { return ::Serial.available(); }
  int read() { return ::Serial.read(); }
  size_t write(uint8_t c) override {
    avSerialRingPush(c);
    return ::Serial.write(c);
  }
  size_t write(const uint8_t* buffer, size_t size) override {
    if (buffer) {
      for (size_t i = 0; i < size; i++) {
        avSerialRingPush(buffer[i]);
      }
    }
    return ::Serial.write(buffer, size);
  }
};

extern AvSerialTee avSerial;
#define Serial avSerial
