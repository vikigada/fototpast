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

// Blokujici okno: pripoji WiFi, zkontroluje GitHub, drzi web serial.
// hold=true = okno se samo nezavre (ceka na 'Vypnout WiFi') - pro power-on na nabijecce.
void ota_flash_run_blocking(uint32_t maxMs, bool hold);
