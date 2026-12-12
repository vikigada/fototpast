#pragma once

#include <Arduino.h>

// WiFi (site z NVS) + kontrola GitHubu + ArduinoOTA.
void ota_flash_begin();
void ota_flash_start();
void ota_flash_stop();
void ota_flash_request_stop();
void ota_flash_extend();
bool ota_flash_is_running();
void ota_flash_loop();
void ota_flash_check();

// Blokujici okno po startu: pripoji WiFi, zkontroluje GitHub, drzi web serial.
void ota_flash_run_blocking(uint32_t maxMs);
