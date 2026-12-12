#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <SD_MMC.h>
#include <Preferences.h>
#include <vector>
#include "telegram.h"
#include "web_serial.h"
#include "fototpast_cli.h"

static Preferences tgPrefs;
static bool loaded = false;
static String tgToken;
static String tgChat;
static int tgSent = 0;

static void tg_load() {
    if (loaded) return;
    tgPrefs.begin("tg", false);
    tgToken = tgPrefs.getString("token", "");
    tgChat = tgPrefs.getString("chat", "");
    tgSent = tgPrefs.getInt("sent", 0);
    loaded = true;
}

bool tg_configured() {
    tg_load();
    return tgToken.length() > 10 && tgChat.length() > 0;
}

void tg_set(const char *token, const char *chat) {
    tg_load();
    tgToken = token ? token : "";
    tgChat = chat ? chat : "";
    tgPrefs.putString("token", tgToken);
    tgPrefs.putString("chat", tgChat);
    Console.printf("TG: nastaveno (chat %s)\n", tgChat.c_str());
}

static String tgLastErr;

static bool tg_read_status(WiFiClientSecure &client) {
    String status;
    uint32_t start = millis();
    while (millis() - start < 30000) {
        if (client.available()) {
            status = client.readStringUntil('\n');
            status.trim();
            break;
        }
        delay(10);
    }
    if (status.length() == 0) {
        tgLastErr = "timeout";
        return false;
    }
    bool ok = status.indexOf(" 200") >= 0;
    if (!ok) {
        // precti kus tela odpovedi (Telegram vraci chybu v JSONu)
        String body;
        uint32_t s2 = millis();
        while (millis() - s2 < 1500 && body.length() < 200) {
            while (client.available() && body.length() < 200) body += (char)client.read();
            delay(10);
        }
        tgLastErr = status + " " + body;
    }
    return ok;
}

static String url_encode(const String &s) {
    String o;
    char buf[4];
    for (size_t i = 0; i < s.length(); i++) {
        char c = s[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            o += c;
        } else {
            snprintf(buf, sizeof(buf), "%%%02X", (unsigned char)c);
            o += buf;
        }
    }
    return o;
}

static bool tg_send_message(const String &text) {
    WiFiClientSecure client;
    client.setInsecure();
    client.setTimeout(20);
    if (!client.connect("api.telegram.org", 443)) {
        return false;
    }
    String enc = url_encode(text);
    String body = "chat_id=" + tgChat + "&text=" + enc;

    client.print(String("POST /bot") + tgToken + "/sendMessage HTTP/1.1\r\n");
    client.print("Host: api.telegram.org\r\n");
    client.print("Content-Type: application/x-www-form-urlencoded\r\n");
    client.print("Content-Length: " + String(body.length()) + "\r\n");
    client.print("Connection: close\r\n\r\n");
    client.print(body);
    client.flush();

    bool ok = tg_read_status(client);
    client.stop();
    Console.printf("TG msg: %s\n", ok ? "OK" : "FAIL");
    return ok;
}

static bool tg_send_photo(const String &path) {
    File f = SD_MMC.open(path, FILE_READ);
    if (!f) { tgLastErr = "open"; return false; }
    size_t flen = f.size();
    if (flen == 0) {
        f.close();
        tgLastErr = "prazdny";
        return false;
    }

    String boundary = "----FP" + String((unsigned)(millis() % 100000UL));
    String head = "--" + boundary + "\r\n";
    head += "Content-Disposition: form-data; name=\"chat_id\"\r\n\r\n" + tgChat + "\r\n";
    head += "--" + boundary + "\r\n";
    head += "Content-Disposition: form-data; name=\"photo\"; filename=\"fotka.jpg\"\r\n";
    head += "Content-Type: image/jpeg\r\n\r\n";
    String tail = "\r\n--" + boundary + "--\r\n";
    size_t total = head.length() + flen + tail.length();

    // cela fotka do RAM (PSRAM) a poslat jednim zapisem
    uint8_t *body = (uint8_t *)ps_malloc(total);
    if (!body) body = (uint8_t *)malloc(total);
    if (!body) {
        f.close();
        Console.println("TG: malo pameti na fotku");
        tgLastErr = "mem";
        return false;
    }
    memcpy(body, head.c_str(), head.length());
    size_t rd = f.read(body + head.length(), flen);
    f.close();
    if (rd != flen) {
        Console.printf("TG: SD read %u/%u\n", (unsigned)rd, (unsigned)flen);
        tgLastErr = "sd " + String((unsigned)rd) + "/" + String((unsigned)flen);
        free(body);
        return false;
    }
    memcpy(body + head.length() + flen, tail.c_str(), tail.length());

    WiFiClientSecure client;
    client.setInsecure();
    client.setTimeout(30);
    if (!client.connect("api.telegram.org", 443)) {
        free(body);
        Console.println("TG: connect selhal");
        tgLastErr = "connect";
        return false;
    }

    client.print(String("POST /bot") + tgToken + "/sendPhoto HTTP/1.1\r\n");
    client.print("Host: api.telegram.org\r\n");
    client.print("Content-Type: multipart/form-data; boundary=" + boundary + "\r\n");
    client.print("Content-Length: " + String((unsigned)total) + "\r\n");
    client.print("Connection: close\r\n\r\n");
    size_t wr = client.write(body, total);
    free(body);
    client.flush();   // dotlacit vsechna TLS data na server

    bool ok = tg_read_status(client);
    client.stop();
    if (!ok) tgLastErr += " (wr " + String((unsigned)wr) + "/" + String((unsigned)total) + ")";
    Console.printf("TG: %s -> %s (zapsano %u/%u)\n", path.c_str(), ok ? "OK" : "FAIL",
                   (unsigned)wr, (unsigned)total);
    return ok;
}

int tg_send_pending() {
    if (!tg_configured()) {
        Console.println("TG: neni nastaveno (tg set <token> <chat>)");
        return 0;
    }

    // nacti index fotek
    std::vector<String> paths;
    String all = fototpast_read_file("/photos/list.txt");
    int pos = 0;
    while (pos < (int)all.length()) {
        int nl = all.indexOf('\n', pos);
        if (nl < 0) nl = all.length();
        String line = all.substring(pos, nl);
        line.trim();
        if (line.length() > 8 && line.startsWith("/photos/")) {
            paths.push_back(line);
        }
        pos = nl + 1;
    }

    int total = (int)paths.size();
    if (tgSent > total) tgSent = total;
    int fresh = total - tgSent;
    Console.printf("TG: index %u B, fotek=%d, tgSent=%d\n", (unsigned)all.length(), total, tgSent);

    int sent = 0;
    int skipped = 0;
    std::vector<String> remaining;
    tgLastErr = "";
    int k = tgSent;
    bool stop = false;
    while (k < total && sent < 30 && !stop) {
        String p = paths[k];
        if (!SD_MMC.exists(p)) {
            // v indexu je fotka, ktera na SD uz neni -> zahodit, at neblokuje frontu
            Console.printf("TG: chybi %s, preskakuji\n", p.c_str());
            skipped++;
            k++;
            continue;
        }
        bool ok = false;
        for (int attempt = 0; attempt < 3 && !ok; attempt++) {
            ok = tg_send_photo(p);
            if (!ok) delay(800);
        }
        if (ok) {
            SD_MMC.remove(p);   // po uspesnem odeslani smazat ze SD
            sent++;
        } else if (tgLastErr.startsWith("open") || tgLastErr.startsWith("sd ") || tgLastErr == "prazdny") {
            // soubor nejde precist (poskozena karta) -> zahodit a jit dal
            Console.printf("TG: %s poskozena (%s), preskakuji\n", p.c_str(), tgLastErr.c_str());
            skipped++;
        } else {
            // sit/pamet -> nechat na priste a zbytek nemazat
            remaining.push_back(p);
            stop = true;
        }
        delay(1000);
        k++;
    }
    while (k < total) {
        remaining.push_back(paths[k]);
        k++;
    }

    // report az po fotkach (fotky dostanou cerstve TLS spojeni)
    char info[192];
    if (sent > 0 || skipped > 0) {
        snprintf(info, sizeof(info), "Fototpast: %.2f V (%d %%), fotek: %d, odeslano: %d, preskoceno: %d",
                 (double)fototpast_battery_voltage(), fototpast_battery_percent(), fresh, sent, skipped);
    } else {
        snprintf(info, sizeof(info), "Fototpast: %.2f V (%d %%), fotek: %d, odeslano: 0, chyba: %s",
                 (double)fototpast_battery_voltage(), fototpast_battery_percent(), fresh,
                 tgLastErr.c_str());
    }
    tg_send_message(String(info));

    // prepsat index jen na to, co zbyva
    File out = SD_MMC.open("/photos/list.txt", FILE_WRITE);
    if (out) {
        for (size_t m = 0; m < remaining.size(); m++) {
            out.println(remaining[m]);
        }
        out.close();
    }
    tgSent = 0;
    tgPrefs.putInt("sent", 0);

    Console.printf("TG: odeslano %d, preskoceno %d, zbyva %d\n", sent, skipped, (int)remaining.size());
    return sent;
}
