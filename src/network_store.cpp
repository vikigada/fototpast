#include <Arduino.h>
#include <Preferences.h>
#include <string.h>
#include <stdio.h>
#include "network_store.h"
#include "web_serial.h"

// WiFi site ukladame do NVS (přežije reboot i OTA flash).
// Zmena jen pres serii / web serial: 'wifi add <ssid> <heslo>'.

static Preferences NVS;
static wifi_id cache[MAX_NETWORKS];
static uint8_t count = 0;

bool load_networks() {
    if (!NVS.begin("wifi", false)) return false;

    uint8_t n = NVS.getUChar("networks", 0);
    if (n > MAX_NETWORKS) n = MAX_NETWORKS;

    char key[16];
    for (int i = 0; i < n; i++) {
        snprintf(key, sizeof(key), "ssid%d", i);
        NVS.getString(key, cache[i].ssid, sizeof(cache[i].ssid));

        snprintf(key, sizeof(key), "passw%d", i);
        NVS.getString(key, cache[i].password, sizeof(cache[i].password));
    }
    count = n;
    return true;
}

static bool save_networks() {
    NVS.putUChar("networks", count);
    char key[16];
    for (int i = 0; i < count; i++) {
        snprintf(key, sizeof(key), "ssid%d", i);
        NVS.putString(key, cache[i].ssid);

        snprintf(key, sizeof(key), "passw%d", i);
        NVS.putString(key, cache[i].password);
    }
    return true;
}

uint8_t number_of_networks() {
    return count;
}

bool select_network(uint8_t n, wifi_id& out) {
    if (n >= count) return false;
    out = cache[n];
    return true;
}

bool add_network(const char* ssid, const char* password) {
    if (count >= MAX_NETWORKS) {
        Console.println("MAX_NETWORKS reached");
        return false;
    }
    if (ssid == nullptr || ssid[0] == '\0') {
        Console.println("WiFi SSID nesmi byt prazdne");
        return false;
    }
    for (int i = 0; i < count; i++) {
        if (strcmp(cache[i].ssid, ssid) == 0) {
            // existujici sit -> jen prepsat heslo
            snprintf(cache[i].password, sizeof(cache[i].password), "%s", password ? password : "");
            save_networks();
            Console.printf("WiFi '%s' aktualizovano\n", ssid);
            return true;
        }
    }
    snprintf(cache[count].ssid, sizeof(cache[count].ssid), "%s", ssid);
    snprintf(cache[count].password, sizeof(cache[count].password), "%s", password ? password : "");
    count++;
    save_networks();
    return true;
}

bool remove_network(uint8_t network_id) {
    if (network_id >= count) {
        Console.println("Network id out of range");
        return false;
    }
    for (int i = network_id; i < count - 1; i++) {
        cache[i] = cache[i + 1];
    }
    count--;
    save_networks();
    return true;
}

bool clear_networks() {
    count = 0;
    save_networks();
    return true;
}
