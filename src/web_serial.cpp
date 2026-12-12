#include "web_serial.h"
#include <ESPAsyncWebServer.h>
#include <WebSerial.h>
#include <ESPmDNS.h>
#include <esp_camera.h>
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

// ------------------------- ovladaci panel -------------------------

static const char CONTROL_HTML[] =
    "<!doctype html><html lang=\"cs\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Fototpast</title><style>"
    "body{font-family:system-ui,sans-serif;background:#111;color:#eee;padding:16px;max-width:900px;margin:0 auto}"
    "h1{font-size:1.35rem}.card{background:#1c1c1e;border-radius:14px;padding:14px;margin:12px 0}"
    ".row{display:flex;gap:10px;flex-wrap:wrap}"
    "button,a.btn{display:inline-block;padding:11px 16px;border-radius:10px;border:1px solid #444;background:#2c2c2e;color:#fff;text-decoration:none;font-size:.95rem;cursor:pointer}"
    "button.primary{background:#0a84ff;border-color:#0a84ff}"
    "button.danger{background:#8a2b2b;border-color:#8a2b2b}"
    "img#preview{width:100%;max-width:640px;border-radius:10px;background:#000;display:none;margin-top:12px}"
    "pre{background:#000;padding:12px;border-radius:10px;overflow:auto;font-size:.82rem;line-height:1.55}"
    "#msg{min-height:1.2em;color:#9ad;margin-top:10px}"
    "</style></head><body>"
    "<h1>Fototpast</h1>"
    "<div class=\"card\"><div class=\"row\">"
    "<button class=\"primary\" onclick=\"setTime()\">Nastavit cas</button>"
    "<button onclick=\"capture()\">Vyfotit (IR)</button>"
    "<button id=\"prevBtn\" onclick=\"togglePreview()\">Spustit nahled</button>"
    "<a class=\"btn\" href=\"/files\">Fotky na SD</a>"
    "<a class=\"btn\" href=\"/webserial\">Web serial</a>"
    "<button class=\"danger\" onclick=\"wifiOff()\">Vypnout WiFi</button>"
    "</div><div class=\"row\" style=\"margin-top:10px\">"
    "<span style=\"align-self:center;color:#9ad\">Planovana okna:</span>"
    "<button onclick=\"pause(7)\">Pozastavit 7 dni</button>"
    "<button onclick=\"pause(14)\">14 dni</button>"
    "<button onclick=\"pause(30)\">30 dni</button>"
    "<button onclick=\"resume()\">Obnovit</button>"
    "</div><div id=\"msg\">Pripraveno.</div><img id=\"preview\"></div>"
    "<div class=\"card\"><b>Prehled prikazu (web serial i USB)</b><pre>"
    "time                          zobrazi cas a rezim\n"
    "settime 2026-12-12 21:30:00   nastavi mistni cas\n"
    "t                             testovaci foceni\n"
    "l                             prepne svetlo (IR)\n"
    "sleep                         vynuti deep sleep\n"
    "wifi list                     seznam ulozenych siti\n"
    "wifi add &lt;ssid&gt; &lt;heslo&gt;      prida sit (2,4 GHz!)\n"
    "wifi remove &lt;n&gt;               odebere sit\n"
    "wifi clear                    smaze vsechny site\n"
    "wifi scan                     oskenuje 2,4 GHz site\n"
    "ota check                     zkontroluje GitHub\n"
    "ota stop / webserial end      vypne WiFi\n"
    "help                          napoveda"
    "</pre></div>"
    "<script>"
    "const msg=(t)=>{document.getElementById('msg').textContent=t;};"
    "async function setTime(){const e=Math.floor(Date.now()/1000);"
    "try{const r=await fetch('/settime?epoch='+e);msg(r.ok?'Cas nastaven: '+new Date().toLocaleString():'Chyba casu');}"
    "catch(x){msg('Chyba: '+x);}}"
    "async function capture(){msg('Fotim s IR...');"
    "try{const r=await fetch('/capture');const j=await r.json();"
    "if(j.ok){msg('Fotka: '+j.path);window.open('/download?f='+encodeURIComponent(j.path),'_blank');}"
    "else msg('Chyba: '+(j.error||'foto selhalo'));}catch(x){msg('Chyba: '+x);}}"
    "let timer=null;"
    "function togglePreview(){const img=document.getElementById('preview');const b=document.getElementById('prevBtn');"
    "if(timer){clearInterval(timer);timer=null;b.textContent='Spustit nahled';img.style.display='none';"
    "fetch('/light?on=0');msg('Nahled zastaven, IR vypnuto.');return;}"
    "fetch('/light?on=1');img.style.display='block';"
    "const tick=()=>{img.src='/jpg?t='+Date.now();};tick();timer=setInterval(tick,800);"
    "b.textContent='Zastavit nahled';msg('Nahled bezi, IR zapnuto.');}"
    "async function wifiOff(){msg('Vypinam WiFi...');try{await fetch('/wifi-off');}catch(x){}msg('WiFi vypnuto, deska pokracuje.');}"
    "async function pause(d){try{await fetch('/pause?days='+d);msg('Planovana okna pozastavena na '+d+' dni.');}catch(x){msg('Chyba: '+x);}}"
    "async function resume(){try{await fetch('/resume');msg('Planovana okna obnovena.');}catch(x){msg('Chyba: '+x);}}"
    "</script></body></html>";

static void handleRoot(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
    request->send(200, "text/html; charset=utf-8", CONTROL_HTML);
}

static void handleSetTime(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
    if (!request->hasParam("epoch")) {
        request->send(400, "text/plain; charset=utf-8", "chybi epoch");
        return;
    }
    time_t e = (time_t)request->getParam("epoch")->value().toInt();
    fototpast_set_time(e);
    request->send(200, "text/plain; charset=utf-8", "OK");
}

static void handleLight(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
    bool on = request->hasParam("on") && request->getParam("on")->value() == "1";
    fototpast_set_light(on);
    request->send(200, "text/plain; charset=utf-8", on ? "ON" : "OFF");
}

static void handleCapture(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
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

static void handleJpg(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
    if (!fototpast_camera_ready()) {
        request->send(503, "text/plain; charset=utf-8", "kamera neni pripravena");
        return;
    }

    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) {
        request->send(500, "text/plain; charset=utf-8", "frame selhal");
        return;
    }

    size_t len = fb->len;
    uint8_t *copy = (uint8_t *)malloc(len);
    if (!copy) {
        esp_camera_fb_return(fb);
        request->send(500, "text/plain; charset=utf-8", "malo pameti");
        return;
    }
    memcpy(copy, fb->buf, len);
    esp_camera_fb_return(fb);

    AsyncWebServerResponse *resp = request->beginResponse(200, "image/jpeg", copy, len);
    resp->addHeader("Cache-Control", "no-store");
    resp->addHeader("Connection", "close");
    request->onDisconnect([copy]() { free(copy); });
    request->send(resp);
}

static void handleDownload(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
    if (!request->hasParam("f")) {
        request->send(400, "text/plain; charset=utf-8", "chybi f");
        return;
    }
    String path = request->getParam("f")->value();
    if (!path.startsWith("/photos/") || path.indexOf("..") >= 0) {
        request->send(400, "text/plain; charset=utf-8", "neplatna cesta");
        return;
    }
    if (!SD_MMC.exists(path)) {
        request->send(404, "text/plain; charset=utf-8", "nenalezeno");
        return;
    }
    AsyncWebServerResponse *resp = request->beginResponse(SD_MMC, path, "image/jpeg", true);
    if (!resp) {
        request->send(500, "text/plain; charset=utf-8", "nelze otevrit");
        return;
    }
    request->send(resp);
}

static void handleFiles(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();

    std::vector<String> names;
    File dir = SD_MMC.open("/photos");
    if (dir && dir.isDirectory()) {
        File entry = dir.openNextFile();
        int guard = 0;
        while (entry && guard++ < 3000) {
            if (!entry.isDirectory()) {
                names.push_back(String(entry.name()) + "|" + String((uint32_t)entry.size()));
            }
            entry.close();
            entry = dir.openNextFile();
        }
        dir.close();
    }
    std::sort(names.begin(), names.end(),
              [](const String &a, const String &b) { return a.compareTo(b) > 0; });

    String html = "<!doctype html><html lang=\"cs\"><head><meta charset=\"utf-8\">";
    html += "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">";
    html += "<title>Fototpast - fotky</title><style>";
    html += "body{font-family:system-ui,sans-serif;background:#111;color:#eee;padding:16px}";
    html += "a{color:#4da3ff}li{margin:6px 0}";
    html += "button{padding:10px 16px;border-radius:10px;border:1px solid #444;background:#2c2c2e;color:#fff;cursor:pointer;margin:8px 0}";
    html += "</style></head><body>";
    html += "<h2>Fotky na SD (" + String((unsigned)names.size()) + ")</h2>";
    html += "<button onclick=\"dlAll()\">Stahnout vse</button> <a href=\"/\">Zpet</a><ul>";
    for (auto &n : names) {
        int sep = n.indexOf('|');
        String name = n.substring(0, sep);
        String size = n.substring(sep + 1);
        html += "<li><a class=\"dl\" href=\"/download?f=/photos/";
        html += name;
        html += "\" download>";
        html += name;
        html += "</a> (" + size + " B)</li>";
    }
    if (names.empty()) {
        html += "<li>Zadne fotky.</li>";
    }
    html += "</ul><script>";
    html += "async function dlAll(){const as=[...document.querySelectorAll('a.dl')];";
    html += "for(const a of as){const x=document.createElement('a');x.href=a.href;x.download='';";
    html += "document.body.appendChild(x);x.click();x.remove();";
    html += "await new Promise(r=>setTimeout(r,1200));}}";
    html += "</script></body></html>";
    request->send(200, "text/html; charset=utf-8", html);
}

static void handleWifiOff(AsyncWebServerRequest *request) {
    request->send(200, "text/html; charset=utf-8",
                  "<!doctype html><meta charset=\"utf-8\"><h2>WiFi se vypina...</h2>"
                  "<p>Deska se odpoji a pokracuje v normalnim rezimu.</p>");
    ota_flash_request_stop();
}

static void handlePause(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
    int days = 7;
    if (request->hasParam("days")) {
        days = request->getParam("days")->value().toInt();
    }
    fototpast_pause_days(days);
    request->send(200, "text/plain; charset=utf-8", "OK");
}

static void handleResume(AsyncWebServerRequest *request) {
    user_connected = true;
    ota_flash_extend();
    fototpast_resume();
    request->send(200, "text/plain; charset=utf-8", "OK");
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
        server.on("/settime", HTTP_GET, handleSetTime);
        server.on("/light", HTTP_GET, handleLight);
        server.on("/capture", HTTP_GET, handleCapture);
        server.on("/jpg", HTTP_GET, handleJpg);
        server.on("/download", HTTP_GET, handleDownload);
        server.on("/files", HTTP_GET, handleFiles);
        server.on("/wifi-off", HTTP_GET, handleWifiOff);
        server.on("/pause", HTTP_GET, handlePause);
        server.on("/resume", HTTP_GET, handleResume);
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
