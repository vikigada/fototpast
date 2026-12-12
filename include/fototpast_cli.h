#pragma once

#include <time.h>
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
