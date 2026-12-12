#pragma once

#include <stdint.h>

#define MAX_NETWORKS 10

struct wifi_id {
    char ssid[33];      // 32 znaku + '\0'
    char password[64];  // 63 znaku + '\0'
};

bool load_networks();                           // NVS -> RAM
uint8_t number_of_networks();                   // kolik je siti (cte RAM)
bool select_network(uint8_t n, wifi_id& out);   // i-ta sit do 'out'

bool add_network(const char* ssid, const char* password);
bool remove_network(uint8_t network_id);
bool clear_networks();
