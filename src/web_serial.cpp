#include "web_serial.h"
#include <ESPAsyncWebServer.h>
#include <WebSerial.h>
#include <ESPmDNS.h>
#include <SD_MMC.h>
#include <vector>
#include <algorithm>
#include "fototpast_ota_config.h"
#include "ota_flash.h"
#include "fototpast_cli.h"

static AsyncWebServer server(80);
static bool initialized = false;
static bool running = false;
static volatile bool user_connected = false;

DualPrint Console;

size_t DualPrint::write(uint8_t c) {
    Serial.write(c);
    if (running) WebSerial.write(c);
    return 1;
}

size_t DualPrint::write(const uint8_t* buffer, size_t size) {
    Serial.write(buffer, size);
    if (running) WebSerial.write(buffer, size);
    return size;
}

// ------------------------- minimalisticky web -------------------------

static void handleRoot(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();

    time_t e = fototpast_now_epoch();
    String cas = "-";
    if (e > 0) {
        struct tm lt;
        localtime_r(&e, &lt);
        char buf[32];
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &lt);
        cas = buf;
    }
    String rezim = fototpast_is_night() ? "NOC" : "DEN";
    String pauza = fototpast_is_paused() ? "ANO" : "NE";
    String batt = String(fototpast_battery_voltage(), 2) + " V (" + String(fototpast_battery_percent()) + " %)";

    String h = "<!doctype html><html lang=cs><head><meta charset=utf-8>";
    h += "<meta name=viewport content='width=device-width,initial-scale=1'><title>Fototpast</title>";
    h += "<style>body{font-family:system-ui;background:#111;color:#eee;padding:16px}";
    h += "button,a{display:inline-block;margin:6px 6px 6px 0;padding:11px 15px;background:#2c2c2e;color:#fff;";
    h += "border:1px solid #444;border-radius:9px;text-decoration:none;font-size:.95rem}button{cursor:pointer}";
    h += "#m{margin-top:12px;color:#9ad}</style></head><body>";
    h += "<h2>Fototpast</h2>";
    h += "<p>Verze: <b>" + String(FW_VERSION) + "</b><br>Cas: <b>" + cas + "</b> (" + rezim + ")<br>Baterie: <b>" + batt + "</b><br>Pauza oken: <b>" + pauza + "</b></p>";
    h += "<button onclick=\"st()\">Nastavit cas</button>";
    h += "<button onclick=\"cap()\">Vyfotit (IR)</button>";
    h += "<button onclick=\"pa(7)\">Pauza 7 dni</button>";
    h += "<button onclick=\"pa(30)\">Pauza 30 dni</button>";
    h += "<button onclick=\"re()\">Obnovit okna</button><br>";
    h += "<a href=\"/files\">Fotky na SD</a>";
    h += "<a href=\"/webserial\">Web serial</a>";
    h += "<button onclick=\"wo()\">Vypnout WiFi</button>";
    h += "<div style='margin-top:16px'><b>Prikazy (web serial):</b><pre style='background:#000;padding:10px;border-radius:8px;font-size:.8rem;line-height:1.5;white-space:pre-wrap'>";
    h += "time                          cas a rezim\n";
    h += "version                       verze firmwaru\n";
    h += "settime 2026-12-12 21:30:00   nastavi cas\n";
    h += "t                             testovaci foceni\n";
    h += "l                             prepne svetlo (IR)\n";
    h += "sleep                         vynuti deep sleep\n";
    h += "wifi list|add|remove|clear|scan\n";
    h += "ota check | ota stop\n";
    h += "tg set <token> <chatid> | tg send | tg status\n";
    h += "pause <dny> | resume          pozastavi/obnovi okna\n";
    h += "help                          napoveda";
    h += "</pre></div>";
    h += "<div id=\"m\"></div><script>";
    h += "const m=t=>document.getElementById('m').textContent=t;";
    h += "async function st(){await fetch('/settime?epoch='+Math.floor(Date.now()/1000));m('Cas nastaven');}";
    h += "async function cap(){m('Fotim s IR...');try{const r=await fetch('/capture');const j=await r.json();if(j.ok){m('Fotka: '+j.path);window.open('/download?f='+encodeURIComponent(j.path),'_blank');}else m('Chyba: '+(j.error||'foto selhalo'));}catch(e){m('Chyba: '+e);}}";
    h += "async function pa(d){await fetch('/pause?days='+d);m('Okna pozastavena na '+d+' dni');}";
    h += "async function re(){await fetch('/resume');m('Okna obnovena');}";
    h += "async function wo(){m('Vypinam WiFi...');try{await fetch('/wifi-off')}catch(e){}m('WiFi vypnuto');}";
    h += "</script></body></html>";
    request->send(200, "text/html; charset=utf-8", h);
}

static void handleCapture(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
    if (!fototpast_camera_ready()) {
        request->send(503, "application/json", "{\"ok\":false,\"error\":\"kamera neni pripravena\"}");
        return;
    }

    fototpast_set_light(true);
    delay(450);  // IR + expozice

    char path[96];
    bool ok = fototpast_capture(path, sizeof(path));

    fototpast_set_light(false);

    if (!ok) {
        request->send(500, "application/json", "{\"ok\":false,\"error\":\"foto selhalo\"}");
        return;
    }
    String json = "{\"ok\":true,\"path\":\"";
    json += path;
    json += "\"}";
    request->send(200, "application/json", json);
}

static void handleSetTime(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
    if (!request->hasParam("epoch")) {
        request->send(400, "text/plain", "chybi epoch");
        return;
    }
    fototpast_set_time((time_t)request->getParam("epoch")->value().toInt());
    request->send(200, "text/plain", "OK");
}

static void handlePause(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
    int days = 7;
    if (request->hasParam("days")) days = request->getParam("days")->value().toInt();
    fototpast_pause_days(days);
    request->send(200, "text/plain", "OK");
}

static void handleResume(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
    fototpast_resume();
    request->send(200, "text/plain", "OK");
}

static void handleFiles(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();

    std::vector<String> paths;

    // index z /photos/list.txt (plni se pri kazdem foceni)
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

    // poznamka: stary fotky (pred zavedenim indexu) v seznamu nejsou

    int total = (int)paths.size();
    int start = total > 60 ? total - 60 : 0;

    String h = "<!doctype html><meta charset=utf-8>";
    h += "<meta name=viewport content='width=device-width,initial-scale=1'><title>Fotky</title>";
    h += "<style>body{font-family:system-ui;background:#111;color:#eee;padding:12px}";
    h += "a{color:#6cf}li{margin:4px 0}</style><h3>Fotky (" + String(total) + ")</h3>";
    if (total == 0) {
        h += "<p>Zadne fotky v indexu. Nove fotky se indexuji automaticky.</p>";
    }
    h += "<ul>";
    for (int i = total - 1; i >= start; i--) {
        String path = paths[i];
        int slash = path.lastIndexOf('/');
        String base = path.substring(slash + 1);
        h += "<li><a href=\"/download?f=" + path + "\" download>" + base + "</a></li>";
    }
    h += "</ul><a href=\"/\">Zpet</a>";
    request->send(200, "text/html; charset=utf-8", h);
}

static void handleDownload(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
    if (!request->hasParam("f")) {
        request->send(400, "text/plain", "chybi f");
        return;
    }
    String path = request->getParam("f")->value();
    if (!path.startsWith("/photos/") || path.indexOf("..") >= 0) {
        request->send(400, "text/plain", "neplatna cesta");
        return;
    }
    if (!SD_MMC.exists(path)) {
        request->send(404, "text/plain", "nenalezeno");
        return;
    }
    AsyncWebServerResponse *resp = request->beginResponse(SD_MMC, path, "image/jpeg", true);
    if (!resp) {
        request->send(500, "text/plain", "nelze otevrit");
        return;
    }
    request->send(resp);
}

static void handleWifiOff(AsyncWebServerRequest *request) {
    request->send(200, "text/plain", "WiFi se vypina");
    ota_flash_request_stop();
}

// ------------------------- start / stop -------------------------

void web_serial_start() {
    if (running) return;

    if (!initialized) {
        WebSerial.begin(&server);
        WebSerial.onMessage([](uint8_t* data, size_t len) {
            char cmd[160];
            if (len >= sizeof(cmd)) len = sizeof(cmd) - 1;
            memcpy(cmd, data, len);
            cmd[len] = '\0';
            fototpast_cli(cmd);
        });

        server.on("/", HTTP_GET, handleRoot);
        server.on("/capture", HTTP_GET, handleCapture);
        server.on("/settime", HTTP_GET, handleSetTime);
        server.on("/pause", HTTP_GET, handlePause);
        server.on("/resume", HTTP_GET, handleResume);
        server.on("/files", HTTP_GET, handleFiles);
        server.on("/download", HTTP_GET, handleDownload);
        server.on("/wifi-off", HTTP_GET, handleWifiOff);
        initialized = true;
    }

    server.begin();
    MDNS.begin(FP_HOSTNAME);
    MDNS.addService("http", "tcp", 80);
    running = true;

    Console.printf("Web: http://%s.local/  (serial /webserial)\n", FP_HOSTNAME);
}

void web_serial_stop() {
    if (!running) return;
    server.end();
    running = false;
}

bool web_serial_client_connected() {
    return running && (WebSerial.getConnectionCount() > 0 || user_connected);
}

void web_serial_loop() {
    if (running) WebSerial.loop();
}
