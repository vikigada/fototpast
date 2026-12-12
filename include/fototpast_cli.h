#pragma once

#include <time.h>
#include <stdint.h>
#include <stddef.h>

// Prikazy z USB serialu i z web serialu.
void fototpast_cli(const char *line);
void fototpast_poll_serial();

// API pro webove ovladani (web_serial.cpp)
void fototpast_set_time(time_t e);
void fototpast_set_light(bool on);
bool fototpast_ensure_camera();
bool fototpast_camera_ready();
bool fototpast_capture(char *out, size_t outLen);

// Pozastaveni planovanych okna (baterie)
void fototpast_pause_days(int days);
void fototpast_resume();
uint32_t fototpast_pause_until();
bool fototpast_is_paused();
time_t fototpast_now_epoch();
bool fototpast_is_night();
uint32_t fototpast_photo_counter();
float fototpast_battery_voltage();
int fototpast_battery_percent();
String fototpast_read_file(const char *path);

// Synchronizace casu z NTP (po pripojeni WiFi)
void fototpast_sync_ntp();
