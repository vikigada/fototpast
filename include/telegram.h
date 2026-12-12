#pragma once

#include <Arduino.h>

// Telegram: token+chat ulozene v NVS (ne v gitu), odesilani neodeslanych fotek.
bool tg_configured();
void tg_set(const char *token, const char *chat);
int tg_send_pending();   // vrati pocet odeslanych fotek
