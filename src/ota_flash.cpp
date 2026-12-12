#include <Arduino.h>
#include <ArduinoOTA.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ESPmDNS.h>
#include <Update.h>
#include "ota_flash.h"
#include "network_store.h"
#include "web_serial.h"
#include "fototpast_ota_config.h"
#include "fototpast_cli.h"
#include "telegram.h"

static const char* OTA_VERSION_URL  = FP_OTA_VERSION_URL;
static const char* OTA_FIRMWARE_URL = FP_OTA_FIRMWARE_URL;

static enum {
    OTA_CLOSED,
    OTA_WAIT,
    OTA_READY,
} state = OTA_CLOSED;

static uint32_t window_start;
static uint32_t last_network_try;
static uint32_t last_log = 0;
static uint8_t network_number;
static bool gh_check_done = false;
static bool stop_requested = false;
static bool ap_mode = false;
static bool tg_done = false;
static bool hold_open = false;

static void ota_close();
static void ota_try_network(uint8_t n);
static void startAp();

bool ota_flash_is_running() {
    return state != OTA_CLOSED;
}

void ota_flash_begin() {
    ArduinoOTA.setHostname(FP_HOSTNAME);
    state = OTA_CLOSED;
    stop_requested = false;
}

void ota_flash_start() {
    if (state != OTA_CLOSED) {
        window_start = millis();
        Console.println("OTA: okno uz bezi, prodluzuji");
        return;
    }

    if (number_of_networks() == 0) {
        Console.println("OTA: zadna ulozena WiFi -> spoustim vlastni AP");
        startAp();
        return;
    }

    WiFi.mode(WIFI_STA);
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    WiFi.setSleep(false);

    state = OTA_WAIT;
    window_start = millis();
    network_number = 0;
    gh_check_done = false;
    tg_done = false;
    stop_requested = false;

    ota_try_network(0);
}

void ota_flash_loop() {
    switch (state) {
        case OTA_CLOSED:
            return;

        case OTA_WAIT: {
            wl_status_t status = WiFi.status();

            if (status == WL_CONNECTED) {
                Console.printf("OTA: pripojeno, IP %s\n", WiFi.localIP().toString().c_str());
                fototpast_sync_ntp();
                state = OTA_READY;
                ArduinoOTA.begin();
                web_serial_start();
                break;
            }

            bool failed = (status == WL_NO_SSID_AVAIL || status == WL_CONNECT_FAILED);
            uint32_t interval = failed ? 500 : 4000;  // pri selhani zkousej rychle (slaby signal)
            if (millis() - last_network_try > interval) {
                if (failed && millis() - last_log > 5000) {
                    last_log = millis();
                    Console.println("OTA: sit zatim nenalezena, zkousim znovu...");
                }
                uint8_t next = network_number + 1;
                if (next >= number_of_networks()) next = 0;
                ota_try_network(next);
            }

            if (millis() - window_start > 25000) {
                Console.println("OTA: zadna znama sit -> spoustim vlastni AP");
                startAp();
            }
            break;
        }

        case OTA_READY: {
            if (!ap_mode) {
                ArduinoOTA.handle();
            }

            if (!gh_check_done) {
                gh_check_done = true;
                if (!ap_mode && strcmp(FW_VERSION, "dev") != 0) {
                    ota_flash_check();
                } else if (!ap_mode) {
                    Console.println("OTA: dev build, automatickou kontrolu preskakuji (lze 'ota check')");
                }
            }

            if (!tg_done) {
                tg_done = true;
                tg_send_pending();
            }

            if (stop_requested) {
                Console.println("OTA: pozadavek na vypnuti WiFi");
                ota_close();
                break;
            }

            if (!hold_open && millis() - window_start > OTA_WINDOW_MS && !web_serial_client_connected()) {
                Console.println("OTA: okno vyprselo, zavíram");
                ota_close();
            }
            break;
        }
    }
}

void ota_flash_stop() {
    ota_close();
}

void ota_flash_request_stop() {
    stop_requested = true;
}

// Prodluž okno při webové aktivitě (stahování fotek apod.).
void ota_flash_extend() {
    if (state != OTA_CLOSED) {
        window_start = millis();
    }
}

void ota_flash_run_blocking(uint32_t maxMs, bool hold) {
    hold_open = hold;
    // kameru inicializuj PRED WiFi - po pripojeni WiFi se esp_camera_init zasekne
    fototpast_ensure_camera();

    ota_flash_start();
    if (state == OTA_CLOSED) {
        hold_open = false;
        return;
    }

    uint32_t start = millis();
    while (state != OTA_CLOSED) {
        ota_flash_loop();
        web_serial_loop();
        fototpast_poll_serial();

        if (!hold_open && millis() - start > maxMs && !web_serial_client_connected()) {
            ota_flash_stop();
            break;
        }
        delay(10);
    }
    hold_open = false;
}

void ota_flash_check() {
    if (state != OTA_READY) {
        Console.println("OTA: nejsme pripojeni, kontrola neni mozna");
        return;
    }

    WiFiClientSecure client;
    client.setInsecure();  // u verejneho release repa akceptovane (MITM riziko)
    HTTPClient https;

    // 1) version.txt
    if (!https.begin(client, OTA_VERSION_URL)) {
        Console.println("OTA: version request failed");
        return;
    }
    https.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
    int code = https.GET();
    if (code != HTTP_CODE_OK) {
        Console.printf("OTA: version check HTTP %d\n", code);
        https.end();
        return;
    }
    String remote = https.getString();
    remote.trim();
    https.end();

    Console.printf("OTA: local=%s remote=%s\n", FW_VERSION, remote.c_str());
    if (remote == FW_VERSION) {
        Console.println("OTA: firmware je aktualni");
        return;
    }

    // 2) firmware.bin
    Console.println("OTA: nova verze, stahuji...");
    if (!https.begin(client, OTA_FIRMWARE_URL)) {
        Console.println("OTA: download request failed");
        return;
    }
    https.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
    code = https.GET();
    if (code != HTTP_CODE_OK) {
        Console.printf("OTA: download HTTP %d\n", code);
        https.end();
        return;
    }

    int len = https.getSize();
    if (len <= 0) {
        Console.println("OTA: nezname velikost firmwaru");
        https.end();
        return;
    }

    // 3) zapis do druheho OTA oddilu
    if (!Update.begin(len)) {
        Console.printf("OTA: Update.begin failed: %s\n", Update.errorString());
        https.end();
        return;
    }

    size_t written = Update.writeStream(https.getStream());
    https.end();

    if (written != (size_t)len) {
        Console.printf("OTA: zapsano %u z %d B\n", (unsigned)written, len);
    }

    if (!Update.end(true)) {
        Console.printf("OTA: Update.end failed: %s\n", Update.errorString());
        return;
    }

    Console.println("OTA: hotovo, restartuji");
    delay(200);
    ESP.restart();
}

static void startAp() {
    WiFi.mode(WIFI_AP);
    delay(100);
    WiFi.softAP(FP_AP_SSID, FP_AP_PASS);
    Console.printf("AP \"%s\" heslo \"%s\", IP %s\n",
                   FP_AP_SSID, FP_AP_PASS, WiFi.softAPIP().toString().c_str());
    ap_mode = true;
    state = OTA_READY;
    window_start = millis();
    web_serial_start();
}

static void ota_close() {
    ArduinoOTA.end();
    web_serial_stop();
    WiFi.disconnect(true);
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);
    state = OTA_CLOSED;
    ap_mode = false;
    stop_requested = false;
}

static void ota_try_network(uint8_t n) {
    wifi_id network;
    if (!select_network(n, network)) {
        return;
    }
    network_number = n;
    last_network_try = millis();
    WiFi.begin(network.ssid, network.password);
    Console.printf("OTA: zkousim sit %s\n", network.ssid);
}
