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

static bool tg_read_status(WiFiClientSecure &client) {
    String status;
    uint32_t start = millis();
    while (millis() - start < 30000) {
        if (client.available()) {
            status = client.readStringUntil('\n');
            break;
        }
        delay(10);
    }
    bool ok = status.indexOf(" 200") >= 0;
    return ok;
}

static bool tg_send_message(const String &text) {
    WiFiClientSecure client;
    client.setInsecure();
    client.setTimeout(20);
    if (!client.connect("api.telegram.org", 443)) {
        return false;
    }
    String enc = text;
    enc.replace(" ", "+");
    enc.replace("\n", "%0A");
    String body = "chat_id=" + tgChat + "&text=" + enc;

    client.print(String("POST /bot") + tgToken + "/sendMessage HTTP/1.1\r\n");
    client.print("Host: api.telegram.org\r\n");
    client.print("Content-Type: application/x-www-form-urlencoded\r\n");
    client.print("Content-Length: " + String(body.length()) + "\r\n");
    client.print("Connection: close\r\n\r\n");
    client.print(body);

    bool ok = tg_read_status(client);
    client.stop();
    Console.printf("TG msg: %s\n", ok ? "OK" : "FAIL");
    return ok;
}

static bool tg_send_photo(const String &path) {
    File f = SD_MMC.open(path, FILE_READ);
    if (!f) return false;
    size_t flen = f.size();
    if (flen == 0) {
        f.close();
        return false;
    }

    WiFiClientSecure client;
    client.setInsecure();
    client.setTimeout(30);
    if (!client.connect("api.telegram.org", 443)) {
        f.close();
        Console.println("TG: connect selhal");
        return false;
    }

    String boundary = "----FP" + String((unsigned)millis());
    String head = "--" + boundary + "\r\n";
    head += "Content-Disposition: form-data; name=\"chat_id\"\r\n\r\n" + tgChat + "\r\n";
    head += "--" + boundary + "\r\n";
    head += "Content-Disposition: form-data; name=\"photo\"; filename=\"fotka.jpg\"\r\n";
    head += "Content-Type: image/jpeg\r\n\r\n";
    String tail = "\r\n--" + boundary + "--\r\n";
    size_t total = head.length() + flen + tail.length();

    client.print(String("POST /bot") + tgToken + "/sendPhoto HTTP/1.1\r\n");
    client.print("Host: api.telegram.org\r\n");
    client.print("Content-Type: multipart/form-data; boundary=" + boundary + "\r\n");
    client.print("Content-Length: " + String((unsigned)total) + "\r\n");
    client.print("Connection: close\r\n\r\n");
    client.print(head);

    uint8_t buf[1024];
    while (f.available()) {
        size_t n = f.read(buf, sizeof(buf));
        if (n) client.write(buf, n);
    }
    f.close();
    client.print(tail);

    bool ok = tg_read_status(client);
    client.stop();
    Console.printf("TG: %s -> %s\n", path.c_str(), ok ? "OK" : "FAIL");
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
    int i = tgSent;
    for (; i < total && sent < 30; i++) {
        bool ok = false;
        for (int attempt = 0; attempt < 3 && !ok; attempt++) {
            ok = tg_send_photo(paths[i]);
            if (!ok) delay(800);
        }
        if (ok) {
            SD_MMC.remove(paths[i]);   // po uspesnem odeslani smazat ze SD
            sent++;
        } else {
            break;
        }
        delay(1000);
    }

    // report az po fotkach (fotky dostanou cerstve TLS spojeni)
    char info[128];
    snprintf(info, sizeof(info), "Fototpast: %.2f V (%d %%), fotek: %d, odeslano: %d",
             (double)fototpast_battery_voltage(), fototpast_battery_percent(), fresh, sent);
    tg_send_message(String(info));

    // prepsat index jen na neodeslane (odeslane uz jsou smazane)
    File out = SD_MMC.open("/photos/list.txt", FILE_WRITE);
    if (out) {
        for (int k = i; k < total; k++) {
            out.println(paths[k]);
        }
        out.close();
    }
    tgSent = 0;
    tgPrefs.putInt("sent", 0);

    Console.printf("TG: odeslano %d, zbyva %d\n", sent, total - i);
    return sent;
}
