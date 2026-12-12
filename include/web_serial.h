#pragma once

#include <Arduino.h>

// Dualni vystup: USB Serial + WebSerial (kdyz bezi).
class DualPrint : public Print {
public:
    size_t write(uint8_t c) override;
    size_t write(const uint8_t* buffer, size_t size) override;
    using Print::write;
};
extern DualPrint Console;

// WebSerial bezi jen behem OTA/WiFi okna.
void web_serial_start();
void web_serial_stop();
void web_serial_loop();
bool web_serial_client_connected();
