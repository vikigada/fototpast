#pragma once

// Hostname pro mDNS a ArduinoOTA (http://fototpast.local)
#define FP_HOSTNAME "fototpast"

// Nouzovy vlastni AP, kdyz domaci WiFi neni dostupna
#define FP_AP_SSID "Fototpast"
#define FP_AP_PASS "fototpast"

// GitHub repo s release (owner/repo).
#define FP_GITHUB_REPO "vikigada/fototpast-release"

#define FP_OTA_VERSION_URL  "https://github.com/" FP_GITHUB_REPO "/releases/latest/download/version.txt"
#define FP_OTA_FIRMWARE_URL "https://github.com/" FP_GITHUB_REPO "/releases/latest/download/firmware.bin"

// Verze firmwaru. Lokalne "dev" (auto-OTA se preskoci), CI ji prepise tagem.
#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

// Jak dlouho drzet OTA/web-serial okno po startu (ms), kdyz se nikdo nepripoji.
#define OTA_WINDOW_MS 120000

// Strop, dokud je pripojeny web-serial klient (ms).
#define OTA_WEB_MAX_MS (60UL * 60UL * 1000UL)
