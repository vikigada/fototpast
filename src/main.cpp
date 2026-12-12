/*
 * Fototpast v3 - noc/den rezim s deep sleep
 * =========================================
 *
 * Chovani:
 *   - DEN (7:00-20:00): tvrdy deep sleep. PIR NEMUZE probudit.
 *     Probudi ho az timer presne v 20:00.
 *   - NOC (20:00-7:00): deep sleep s probuzenim z PIR.
 *     Kazde ~2 minuty se probudi timer (tick) a zkontroluje cas.
 *     Pri pohybu (PIR) se spusti foceni: uvodni testovaci serie
 *     a pak se foti, dokud zvir neodejde (PIR ztichne).
 *
 * Cas:
 *   - Zdroj je RUCNI nastaveni pres seriovy port (prikaz 'settime').
 *   - Fotopast nema RTC s baterii. Cas se drzi v RTC pameti
 *     (prezije deep sleep) a pocita se jako
 *         epochBase + sleepAccumSec + millis()/1000.
 *   - Presny cas bez drejfu umi az externi RTC (DS3231) nebo NTP.
 *
 * Zapojeni:
 *   PIR  VCC -> 5V, GND -> GND, OUT -> GPIO1
 *   MOSFET signal -> GPIO21, GND -> GND (napajeni svetla samostatne)
 *
 * Deska: ESP32-S3-WROOM CAM (Freenove / klon) N16R8, kamera OV2640,
 *        SD karta pres SDMMC 1-bit (CLK 39 / CMD 38 / D0 40).
 *
 * Seriove prikazy (115200 baud):
 *   settime 2026-12-11 21:30:00   nastavi mistni cas
 *   time                          zobrazi odhad casu a rezim
 *   t                             spusti testovaci foceni
 *   l                             prepne svetlo
 *   sleep                         vynuti deep sleep
 *   help                          napoveda
 */

#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <SD_MMC.h>
#include <FS.h>
#include <esp_camera.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp32-hal-ledc.h>
#include <esp32-hal-rgb-led.h>
#include <soc/soc.h>
#include <soc/rtc_cntl_reg.h>
#include <soc/rtc.h>
#include <time.h>
#include <sys/time.h>
#include "esp_private/brownout.h"

#include "fototpast_ota_config.h"
#include "network_store.h"
#include "ota_flash.h"
#include "web_serial.h"
#include "fototpast_cli.h"
#include "telegram.h"

// ============================ KONFIGURACE ============================

// PIR cidlo
#define PIR_PIN              1
#define PIR_ACTIVE_HIGH      1     // HC-SR501: 1 = pohyb dava HIGH

// PWM MOSFET / svetlo
#define LIGHT_PIN            21
#define LIGHT_ACTIVE_HIGH    1     // 1 = HIGH rozsviti, 0 = LOW rozsviti
#define LIGHT_PWM_FREQ       5000
#define LIGHT_PWM_BITS       10
#define LIGHT_PWM_CHANNEL    1     // kanal 0 pouziva kamera (XCLK)
#define LIGHT_ON_PERCENT     100   // 0-100, 100 = plny vykon
#define LIGHT_WARMUP_MS      400   // nez se svetlo a expozice ustali

// Vestavena RGB LED (WS2812) na Freenove desce - jinak sviti zelena
#define RGB_LED_PIN          48

// Baterie pres napetovy delic na GPIO3
#define BATT_PIN             3
#define BATT_RATIO           2.0f  // delic 1:1 (R1=R2) -> 2.0; uprav podle zapojeni
#define BATT_MIN_V           3.3f  // napeti "0 %" (1S Li-ion); pro 2S dej 6.0
#define BATT_MAX_V           4.2f  // napeti "100 %" (1S Li-ion); pro 2S dej 8.4

// Casovy rezim (mistni cas)
#define NIGHT_START_HOUR     20    // 20:00
#define NIGHT_END_HOUR       7     // 07:00
#define TZ_STRING            "CET-1CEST,M3.5.0,M10.5.0/3"

// Nocni sezeni - foti dokud zvir neodejde
#define SESSION_INITIAL_BURST       3      // testovaci snimky hned po probuzeni
#define SESSION_BURST_INTERVAL_MS   400    // rozestup uvodni serie
#define SESSION_INTERVAL_MS         1000   // rozestup dalsich fotek
#define SESSION_PRESENCE_TIMEOUT_MS 8000   // PIR ztichne na 8 s -> zvir odesel
#define SESSION_MAX_MS              60000  // max delka sezeni (pojistka)
#define SESSION_MAX_PHOTOS          60     // max fotek v sezeni (pojistka)
#define SESSION_COOLDOWN_SEC        15     // pauza po serii, aby se to nezacyklilo

// Deep sleep
#define NIGHT_TICK_SEC        120   // kazde 2 minuty kontrola casu v noci
#define BOOT_WINDOW_MS        15000 // okno pri zapnuti pro seriove prikazy

// Kamera - vyssi kvalita
#define CAM_FRAMESIZE         FRAMESIZE_HD     // 1280x720
#define CAM_JPEG_QUALITY      12
#define CAM_JPEG_BUFFER       (256 * 1024)

// ========================= PINY KAMERY / SD =========================
#define PWDN_GPIO_NUM  -1
#define RESET_GPIO_NUM -1
#define XCLK_GPIO_NUM  15
#define SIOD_GPIO_NUM  4
#define SIOC_GPIO_NUM  5
#define Y9_GPIO_NUM    16
#define Y8_GPIO_NUM    17
#define Y7_GPIO_NUM    18
#define Y6_GPIO_NUM    12
#define Y5_GPIO_NUM    10
#define Y4_GPIO_NUM    8
#define Y3_GPIO_NUM    9
#define Y2_GPIO_NUM    11
#define VSYNC_GPIO_NUM 6
#define HREF_GPIO_NUM  7
#define PCLK_GPIO_NUM  13

#define SD_MMC_CLK 39
#define SD_MMC_CMD 38
#define SD_MMC_D0  40

// ============================ RTC STAV ==============================
// RTC_DATA_ATTR prezije deep sleep (ne prezije odpojeni napajeni).
RTC_DATA_ATTR time_t   epochBase      = 0;   // 0 = cas neni nastaven
RTC_DATA_ATTR uint64_t epochBaseRtc   = 0;   // RTC citac pri nastaveni casu
RTC_DATA_ATTR uint32_t timeMagic      = 0;   // verze modelu casu
RTC_DATA_ATTR uint32_t rtcPhotoCounter = 0;  // poradi fotek
RTC_DATA_ATTR uint32_t counterMagic   = 0;   // platnost citace
RTC_DATA_ATTR time_t   lastSessionEndEpoch = 0;  // cas konce posledni serie

#define COUNTER_MAGIC 0xC0FFEE1u
#define TIME_MAGIC    0x7E57C0DEu

// ============================ STAV ==================================
static bool camReady = false;
static bool sdReady = false;
static bool lightOn = false;
static SemaphoreHandle_t photoMutex = nullptr;
static uint32_t bootMs = 0;
static String lastPhotoPath;

// ============================ POMOCNE ===============================

static void printCamError(esp_err_t err) {
  Console.printf("Kamera: chyba 0x%04X (%s)\n", err, esp_err_to_name(err));
}

// Frekvence RTC slow clocku (bezi i v deep sleep).
static uint32_t rtcHz() {
  uint32_t hz = rtc_clk_slow_freq_get_hz();
  return hz ? hz : 150000;
}

// Odhad aktualniho casu (epoch). 0 = cas neni nastaven.
// RTC citac bezi i behem deep sleep, takze cas mezi probuzenimi neuskakuje.
static time_t nowEpoch() {
  if (epochBase == 0) {
    return 0;
  }
  uint64_t delta = rtc_time_get() - epochBaseRtc;
  return (time_t)((int64_t)epochBase + (int64_t)(delta / rtcHz()));
}

static void syncSystemTime() {
  time_t e = nowEpoch();
  if (e > 0) {
    struct timeval tv;
    tv.tv_sec = e;
    tv.tv_usec = 0;
    settimeofday(&tv, nullptr);
  }
}

// Synchronizace casu z NTP (kdyz jsme pripojeni k WiFi).
void fototpast_sync_ntp() {
  Console.println("NTP: synchronizuji cas...");
  configTzTime(TZ_STRING, "pool.ntp.org", "time.nist.gov");
  uint32_t start = millis();
  while (time(nullptr) < 1600000000 && millis() - start < 6000) {
    delay(100);
  }
  time_t t = time(nullptr);
  if (t > 1600000000) {
    epochBase = t;
    epochBaseRtc = rtc_time_get();
    timeMagic = TIME_MAGIC;
    syncSystemTime();
    char buf[64];
    struct tm lt;
    localtime_r(&t, &lt);
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &lt);
    Console.printf("NTP OK: %s\n", buf);
  } else {
    Console.println("NTP: cas se nepodarilo ziskat");
  }
}

static bool isNightNow() {
  time_t e = nowEpoch();
  if (e == 0) {
    return true;  // cas neni -> chovej se jako noc (radeji fotit)
  }
  struct tm lt;
  localtime_r(&e, &lt);
  int h = lt.tm_hour;
  return (h >= NIGHT_START_HOUR || h < NIGHT_END_HOUR);
}

static uint32_t secondsUntilHour(int targetHour) {
  time_t e = nowEpoch();
  if (e == 0) {
    return 3600;
  }
  struct tm lt;
  localtime_r(&e, &lt);
  int nowSec = lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec;
  int targetSec = targetHour * 3600;
  int diff = targetSec - nowSec;
  if (diff <= 0) {
    diff += 24 * 3600;
  }
  return (uint32_t)diff;
}

static Preferences pausePrefs;
static uint32_t pauseUntil = 0;

static void loadPause() {
  pausePrefs.begin("cfg", false);
  pauseUntil = pausePrefs.getULong("pauseUntil", 0);
}

static void savePause(uint32_t v) {
  pauseUntil = v;
  pausePrefs.putULong("pauseUntil", v);
}

static bool isMaintenancePaused() {
  time_t e = nowEpoch();
  return (e > 0 && pauseUntil > 0 && (uint32_t)e < pauseUntil);
}

// sekundy do dalsiho okna: den spi do 20:00 (noc), 07:00 je Telegram okno
static uint32_t secondsUntilNextWindow() {
  return secondsUntilHour(NIGHT_START_HOUR);
}

void fototpast_pause_days(int days) {
  time_t e = nowEpoch();
  if (e <= 0 || days <= 0) return;
  savePause((uint32_t)e + (uint32_t)days * 86400u);
}

void fototpast_resume() {
  savePause(0);
}

uint32_t fototpast_pause_until() {
  return pauseUntil;
}

bool fototpast_is_paused() {
  return isMaintenancePaused();
}

time_t fototpast_now_epoch() {
  return nowEpoch();
}

bool fototpast_is_night() {
  return isNightNow();
}

uint32_t fototpast_photo_counter() {
  return rtcPhotoCounter;
}

float fototpast_battery_voltage() {
  return (analogReadMilliVolts(BATT_PIN) * BATT_RATIO) / 1000.0f;
}

int fototpast_battery_percent() {
  float v = fototpast_battery_voltage();
  if (v <= BATT_MIN_V) return 0;
  if (v >= BATT_MAX_V) return 100;
  return (int)((v - BATT_MIN_V) * 100.0f / (BATT_MAX_V - BATT_MIN_V));
}

// Precte cely textovy soubor (readString() na teto SD vraci prazdno).
String fototpast_read_file(const char *path) {
  String out;
  File f = SD_MMC.open(path, FILE_READ);
  if (!f) return out;
  uint8_t buf[256];
  int n;
  while ((n = f.read(buf, sizeof(buf) - 1)) > 0) {
    buf[n] = 0;
    out += (char *)buf;
  }
  f.close();
  return out;
}

// ============================ KAMERA ================================

static bool cameraTry(framesize_t fs, size_t bufSize, uint8_t fbCount) {
  camera_config_t config;
  memset(&config, 0, sizeof(config));

  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer   = LEDC_TIMER_0;

  config.pin_d0  = Y2_GPIO_NUM;
  config.pin_d1  = Y3_GPIO_NUM;
  config.pin_d2  = Y4_GPIO_NUM;
  config.pin_d3  = Y5_GPIO_NUM;
  config.pin_d4  = Y6_GPIO_NUM;
  config.pin_d5  = Y7_GPIO_NUM;
  config.pin_d6  = Y8_GPIO_NUM;
  config.pin_d7  = Y9_GPIO_NUM;
  config.pin_xclk     = XCLK_GPIO_NUM;
  config.pin_pclk     = PCLK_GPIO_NUM;
  config.pin_vsync    = VSYNC_GPIO_NUM;
  config.pin_href     = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn     = PWDN_GPIO_NUM;
  config.pin_reset    = RESET_GPIO_NUM;

  config.xclk_freq_hz    = 20000000;
  config.pixel_format    = PIXFORMAT_JPEG;
  config.frame_size      = fs;
  config.jpeg_quality    = CAM_JPEG_QUALITY;
  config.jpeg_buffer_size = bufSize;
  config.grab_mode       = CAMERA_GRAB_LATEST;
  config.fb_location     = CAMERA_FB_IN_PSRAM;
  config.fb_count        = fbCount;

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    printCamError(err);
    return false;
  }

  sensor_t *s = esp_camera_sensor_get();
  if (s) {
    Console.printf("Kamera OK, sensor PID=0x%02X\n", s->id.PID);
  }
  return true;
}

static bool initCamera() {
  Console.printf("Kamera: start (HD 1280x720, buffer %u kB)\n",
                (unsigned)(CAM_JPEG_BUFFER / 1024));
  if (cameraTry(CAM_FRAMESIZE, CAM_JPEG_BUFFER, 2)) {
    return true;
  }
  Console.println("Kamera: zkousim SVGA 800x600...");
  if (cameraTry(FRAMESIZE_SVGA, 192 * 1024, 2)) {
    return true;
  }
  Console.println("Kamera: zkousim QVGA 320x240...");
  return cameraTry(FRAMESIZE_QVGA, 64 * 1024, 1);
}

// ============================ SD KARTA ==============================

static bool initSD() {
  SD_MMC.setPins(SD_MMC_CLK, SD_MMC_CMD, SD_MMC_D0);

  bool mounted = false;
  for (int attempt = 1; attempt <= 5; attempt++) {
    // po probuzeni dat karte cas na power-up
    delay(attempt == 1 ? 150 : 500);
    if (SD_MMC.begin("/sdcard", true, false, SDMMC_FREQ_DEFAULT, 5)) {
      mounted = true;
      break;
    }
    Console.printf("SD: pokus %d selhal, zkousim znovu...\n", attempt);
    SD_MMC.end();  // pokud mount selhal, je to no-op
    delay(200);
  }

  if (!mounted) {
    Console.println("SD: kartu se nepodarilo namountovat");
    return false;
  }

  uint8_t type = SD_MMC.cardType();
  if (type == CARD_NONE) {
    Console.println("SD: zadna karta");
    SD_MMC.end();
    return false;
  }

  Console.printf("SD OK: typ=%u, velikost=%llu MB\n",
                type, SD_MMC.cardSize() / (1024ULL * 1024ULL));

  if (!SD_MMC.exists("/photos")) {
    SD_MMC.mkdir("/photos");
  }
  return true;
}

static void initPhotoCounter() {
  if (counterMagic == COUNTER_MAGIC) {
    return;
  }
  // Neskenovat SD (na pomale/nespolehlive karte to muze viset).
  rtcPhotoCounter = (uint32_t)(rtc_time_get() % 90000u) + 1000u;
  counterMagic = COUNTER_MAGIC;
}

// ============================ SVETLO ================================

static void setLight(bool on) {
  uint32_t maxDuty = (1u << LIGHT_PWM_BITS) - 1;
  uint32_t duty = on ? (maxDuty * LIGHT_ON_PERCENT / 100) : 0;
  if (!LIGHT_ACTIVE_HIGH) {
    duty = maxDuty - duty;
  }
  ledcWrite(LIGHT_PIN, duty);
  if (on != lightOn) {
    lightOn = on;
    Console.printf("[%lu ms] Svetlo: %s\n", (unsigned long)millis(), on ? "ON" : "OFF");
  }
}

// ============================ RGB LED ===============================

// WS2812 na GPIO48: poslat cernou (zhasnout) a pin drzet dole.
// Bez toho LED po resetu chytne sum a sviti (casto zelena).
static void rgbLedOff() {
  gpio_hold_dis((gpio_num_t)RGB_LED_PIN);
  neopixelWrite(RGB_LED_PIN, 0, 0, 0);
  pinMode(RGB_LED_PIN, OUTPUT);
  digitalWrite(RGB_LED_PIN, LOW);
}

// ============================ PIR ===================================

static bool pirActive() {
  int v = digitalRead(PIR_PIN);
  return PIR_ACTIVE_HIGH ? (v == HIGH) : (v == LOW);
}

static void waitForPirLow(uint32_t timeoutMs) {
  uint32_t start = millis();
  while (pirActive() && millis() - start < timeoutMs) {
    delay(50);
  }
}

// ============================ FOTKY =================================

static void makePhotoPath(char *out, size_t outLen) {
  do {
    snprintf(out, outLen, "/photos/IMG_%05lu.jpg", (unsigned long)rtcPhotoCounter);
    rtcPhotoCounter++;
  } while (SD_MMC.exists(out));
}

static bool captureOnePhoto() {
  if (!camReady || !sdReady) {
    return false;
  }
  if (photoMutex == nullptr) {
    photoMutex = xSemaphoreCreateMutex();
  }
  if (photoMutex == nullptr || xSemaphoreTake(photoMutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
    Console.println("Fotka: casovy limit zamku");
    return false;
  }

  bool ok = false;
  camera_fb_t *fb = esp_camera_fb_get();
  if (fb != nullptr && fb->len > 0) {
    char path[96];
    makePhotoPath(path, sizeof(path));

    File f = SD_MMC.open(path, FILE_WRITE);
    if (f) {
      size_t written = f.write(fb->buf, fb->len);
      f.close();
      if (written == fb->len) {
        ok = true;
        lastPhotoPath = path;
        // zapis do indexu (read+rewrite)
        String manifest = fototpast_read_file("/photos/list.txt");
        manifest += path;
        manifest += "\n";
        File wf = SD_MMC.open("/photos/list.txt", FILE_WRITE);
        if (wf) {
          wf.print(manifest);
          wf.close();
        }
        Console.printf("[%lu ms] Fotka: %s (%u B)\n",
                      (unsigned long)millis(), path, (unsigned)written);
      } else {
        Console.printf("Fotka: neuplny zapis (%u/%u)\n",
                      (unsigned)written, (unsigned)fb->len);
      }
    } else {
      Console.printf("Fotka: nelze otevrit %s\n", path);
    }
  } else {
    Console.println("Fotka: kamera nevydala frame");
  }

  if (fb != nullptr) {
    esp_camera_fb_return(fb);
  }
  xSemaphoreGive(photoMutex);
  return ok;
}

// ============================ API PRO WEB ==========================

void fototpast_set_time(time_t e) {
  if (e <= 0) return;
  epochBase = e;
  epochBaseRtc = rtc_time_get();
  timeMagic = TIME_MAGIC;
  syncSystemTime();
}

void fototpast_set_light(bool on) {
  static bool attached = false;
  if (!attached) {
    ledcAttachChannel(LIGHT_PIN, LIGHT_PWM_FREQ, LIGHT_PWM_BITS, LIGHT_PWM_CHANNEL);
    attached = true;
  }
  setLight(on);
}

bool fototpast_ensure_camera() {
  if (!sdReady) {
    sdReady = initSD();
    if (sdReady) {
      initPhotoCounter();
    }
  }
  if (!camReady) {
    camReady = initCamera();
  }
  return camReady;
}

bool fototpast_camera_ready() {
  return camReady && sdReady;
}

bool fototpast_capture(char *out, size_t outLen) {
  if (!fototpast_camera_ready()) {
    return false;
  }
  if (!captureOnePhoto()) {
    return false;
  }
  if (out && outLen) {
    snprintf(out, outLen, "%s", lastPhotoPath.c_str());
  }
  return true;
}

// ============================ SEZENI FOCENI =========================

static void runPhotoSession(const char *reason) {
  Console.printf("\n[%lu ms] === Sezeni foceni (%s) ===\n", (unsigned long)millis(), reason);

  // SD mount first (kamera pak bere vic proudu)
  if (!sdReady) {
    sdReady = initSD();
    if (sdReady) {
      initPhotoCounter();
    }
  }
  if (!camReady) {
    camReady = initCamera();
  }
  if (!camReady || !sdReady) {
    Console.println("Sezeni: kamera nebo SD nedostupne, koncim");
    return;
  }

  syncSystemTime();
  ledcAttachChannel(LIGHT_PIN, LIGHT_PWM_FREQ, LIGHT_PWM_BITS, LIGHT_PWM_CHANNEL);
  setLight(true);
  delay(LIGHT_WARMUP_MS);

  uint32_t start = millis();
  uint32_t lastMotion = millis();
  int photos = 0;
  uint32_t nextPhoto = 0;

  // uvodni testovaci serie - aby bylo hned neco zachyceno
  for (int i = 0; i < SESSION_INITIAL_BURST; i++) {
    captureOnePhoto();
    photos++;
    delay(SESSION_BURST_INTERVAL_MS);
  }

  // fotit, dokud zvir neodejde
  while (true) {
    uint32_t now = millis();

    if (pirActive()) {
      lastMotion = now;
    }
    if (now - lastMotion > SESSION_PRESENCE_TIMEOUT_MS) {
      Console.println("Sezeni: PIR ztichl, zvir odesel");
      break;
    }
    if (now - start > SESSION_MAX_MS) {
      Console.println("Sezeni: casovy limit");
      break;
    }
    if (photos >= SESSION_MAX_PHOTOS) {
      Console.println("Sezeni: limit fotek");
      break;
    }

    bool active = pirActive() || (now - lastMotion < 2000);
    if (active && (int32_t)(now - nextPhoto) >= 0) {
      captureOnePhoto();
      photos++;
      nextPhoto = now + SESSION_INTERVAL_MS;
    }
    delay(20);
  }

  setLight(false);
  lastSessionEndEpoch = nowEpoch();
  Console.printf("[%lu ms] Sezeni hotovo: %d fotek\n", (unsigned long)millis(), photos);
}

// ============================ DEEP SLEEP ============================

// Tvrdy deep sleep (den). PIR ho NEMUZE probudit, probudi ho jen timer.
static void enterDeepSleep(uint32_t seconds) {
  setLight(false);

  // uvolnit kameru a SD, nez usneme
  if (camReady) {
    esp_camera_deinit();
    camReady = false;
  }
  if (sdReady) {
    SD_MMC.end();
    sdReady = false;
  }

  esp_sleep_enable_timer_wakeup((uint64_t)seconds * 1000000ULL);
  // zadny GPIO/EXT1 wake -> PIR nemuze probudit

  Console.printf("[%lu ms] Spanek: %lu s | cas=%.0f\n",
                (unsigned long)millis(), (unsigned long)seconds, (double)nowEpoch());
  Serial.flush();

  // zhasnout RGB a podrzet pin dole i behem deep sleepu
  rgbLedOff();
  gpio_hold_en((gpio_num_t)RGB_LED_PIN);
  gpio_deep_sleep_hold_en();

  esp_deep_sleep_start();

  // sem se uz nikdy nedostaneme
  while (true) {
    delay(1000);
  }
}

// ============================ SERIOVE PRIKAZY =======================

static void runAlwaysOn();      // forward
static void proceedAfterWake(); // forward

static void handleSerialLine(String line) {
  line.trim();
  if (line.length() == 0) {
    return;
  }

  if (line.startsWith("settime")) {
    int y, mo, d, h, mi, s;
    if (sscanf(line.c_str(), "settime %d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &s) == 6) {
      struct tm t;
      memset(&t, 0, sizeof(t));
      t.tm_year = y - 1900;
      t.tm_mon  = mo - 1;
      t.tm_mday = d;
      t.tm_hour = h;
      t.tm_min  = mi;
      t.tm_sec  = s;
      t.tm_isdst = -1;
      time_t e = mktime(&t);
      if (e <= 0) {
        Console.println("settime: neplatne datum/cas");
        return;
      }
      epochBase = e;
      epochBaseRtc = rtc_time_get();
      timeMagic = TIME_MAGIC;
      syncSystemTime();
      char buf[64];
      struct tm lt;
      localtime_r(&e, &lt);
      strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &lt);
      Console.printf("Cas nastaven: %s | rezim: %s\n", buf, isNightNow() ? "NOC" : "DEN");
    } else {
      Console.println("Spatny format. Pouziti: settime 2026-12-11 21:30:00");
    }
    return;
  }

  if (line == "time") {
    time_t e = nowEpoch();
    if (e == 0) {
      Console.println("Cas neni nastaven. Pouzij: settime 2026-12-11 21:30:00");
    } else {
      char buf[64];
      struct tm lt;
      localtime_r(&e, &lt);
      strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &lt);
      Console.printf("Cas: %s | rezim: %s | PIR: %d | dalsi fotka: %lu\n",
                    buf, isNightNow() ? "NOC" : "DEN", pirActive() ? 1 : 0,
                    (unsigned long)rtcPhotoCounter);
    }
    return;
  }

  if (line == "t") {
    Console.println("Serial: testovaci foceni");
    runPhotoSession("manual");
    return;
  }

  if (line == "l") {
    setLight(!lightOn);
    Console.printf("Serial: svetlo %s\n", lightOn ? "ON" : "OFF");
    return;
  }

  if (line == "sleep") {
    Console.println("Serial: vynuceny deep sleep");
    enterDeepSleep(NIGHT_TICK_SEC);
    return;
  }

  if (line.startsWith("wifi")) {
    String rest = line.substring(4);
    rest.trim();
    if (rest == "scan") {
      Console.println("Skenuji WiFi site (2,4 GHz)...");
      WiFi.mode(WIFI_STA);
      WiFi.disconnect();
      int n = WiFi.scanNetworks();
      for (int i = 0; i < n; i++) {
        Console.printf("  %2d. %-32s ch=%d rssi=%d %s\n",
                       i + 1, WiFi.SSID(i).c_str(), WiFi.channel(i), WiFi.RSSI(i),
                       WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "open" : "zabezpecena");
      }
      WiFi.scanDelete();
      WiFi.mode(WIFI_OFF);
      return;
    }
    if (rest == "list") {
      uint8_t n = number_of_networks();
      Console.printf("Ulozene WiFi site: %u\n", n);
      for (uint8_t i = 0; i < n; i++) {
        wifi_id w;
        select_network(i, w);
        Console.printf("  %u. %s\n", i + 1, w.ssid);
      }
      if (n == 0) {
        Console.println("  (zadna - pridej: wifi add <ssid> <heslo>)");
      }
      return;
    }
    if (rest.startsWith("add ")) {
      String args = rest.substring(4);
      int sp = args.lastIndexOf(' ');
      if (sp <= 0) {
        Console.println("Pouzij: wifi add <ssid> <heslo>");
        return;
      }
      String ssid = args.substring(0, sp);
      String pass = args.substring(sp + 1);
      if (add_network(ssid.c_str(), pass.c_str())) {
        Console.printf("WiFi ulozeno: %s\n", ssid.c_str());
      }
      return;
    }
    if (rest.startsWith("remove ")) {
      int n = rest.substring(7).toInt();
      if (n >= 1 && remove_network(n - 1)) {
        Console.printf("WiFi %d odstraneno\n", n);
      }
      return;
    }
    if (rest == "clear") {
      clear_networks();
      Console.println("WiFi seznam vymazan");
      return;
    }
    Console.println("wifi list | wifi add <ssid> <heslo> | wifi remove <n> | wifi clear");
    return;
  }

  if (line.startsWith("ota")) {
    String rest = line.substring(3);
    rest.trim();
    if (rest == "check") {
      ota_flash_check();
    } else if (rest == "stop") {
      ota_flash_request_stop();
      Console.println("OTA: vypinam WiFi");
    } else {
      Console.println("ota check | ota stop");
    }
    return;
  }

  if (line == "webserial end" || line == "wifi off") {
    ota_flash_request_stop();
    Console.println("Vypinam WiFi...");
    return;
  }

  if (line.startsWith("pause")) {
    String rest = line.substring(5);
    rest.trim();
    int d = rest.toInt();
    if (d <= 0) d = 7;
    fototpast_pause_days(d);
    Console.printf("Planovana okna pozastavena na %d dni (setri baterii)\n", d);
    return;
  }

  if (line == "resume") {
    fototpast_resume();
    Console.println("Planovana okna obnovena");
    return;
  }

  if (line == "version" || line == "ver") {
    Console.printf("Firmware: %s\n", FW_VERSION);
    return;
  }

  if (line.startsWith("tg")) {
    String rest = line.substring(2);
    rest.trim();
    if (rest.startsWith("set ")) {
      String args = rest.substring(4);
      int sp = args.indexOf(' ');
      if (sp <= 0) {
        Console.println("Pouzij: tg set <token> <chatid>");
        return;
      }
      String tok = args.substring(0, sp);
      String chat = args.substring(sp + 1);
      chat.trim();
      tg_set(tok.c_str(), chat.c_str());
      return;
    }
    if (rest == "send") {
      Console.println("TG: odesilam...");
      int n = tg_send_pending();
      Console.printf("TG: odeslano %d\n", n);
      return;
    }
    if (rest == "status") {
      Console.printf("TG: %s\n", tg_configured() ? "nastaveno" : "neni nastaveno");
      return;
    }
    Console.println("tg set <token> <chatid> | tg send | tg status");
    return;
  }

  if (line == "help") {
    Console.println("Prikazy:");
    Console.println("  settime 2026-12-11 21:30:00  nastavi mistni cas");
    Console.println("  time                         zobrazi cas a rezim");
    Console.println("  t                            testovaci foceni");
    Console.println("  l                            prepne svetlo");
    Console.println("  sleep                        vynuti deep sleep");
    Console.println("  wifi list|add|remove|clear|scan");
    Console.println("  ota check | ota stop");
    Console.println("  version                      verze firmwaru");
    Console.println("  pause <dny>                  pozastavi planovana okna (baterie)");
    Console.println("  resume                       obnovi planovana okna");
    Console.println("  help                         tato napoveda");
    return;
  }

  Console.printf("Neznamy prikaz: %s (napoveda: help)\n", line.c_str());
}

static void pollSerial() {
  static String buf;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (buf.length()) {
        handleSerialLine(buf);
        buf = "";
      }
    } else if (buf.length() < 200) {
      buf += c;
    }
  }
}

// Prikazy z USB serialu i web serialu
void fototpast_cli(const char *line) {
  handleSerialLine(String(line));
}

void fototpast_poll_serial() {
  pollSerial();
}

// ============================ REZIMY ================================

// Spolecna smycka: bdi a cti PIR primo (digitalni pin s pulldownem).
// stopWhenDay=true = rano se ukonci a prejde do denniho spanku.
// maxMs>0 = po teto dobe se vrati (pro always-on retry).
static void pollPirLoop(bool stopWhenDay, uint32_t maxMs = 0) {
  if (!sdReady) {
    sdReady = initSD();
    if (sdReady) {
      initPhotoCounter();
    }
  }
  if (!camReady) {
    camReady = initCamera();
  }
  if (camReady && sdReady) {
    ledcAttachChannel(LIGHT_PIN, LIGHT_PWM_FREQ, LIGHT_PWM_BITS, LIGHT_PWM_CHANNEL);
  }
  setLight(false);

  bool lastPir = false;
  uint32_t lastTimeCheck = millis();
  uint32_t loopStart = millis();

  Console.printf("%s: bdim a ctu PIR primo (kamera %s, SD %s)\n",
                stopWhenDay ? "NOC" : "ALWAYS-ON",
                camReady ? "OK" : "CHYBA", sdReady ? "OK" : "CHYBA");

  while (true) {
    pollSerial();

    if (maxMs > 0 && millis() - loopStart > maxMs) {
      break;
    }

    // v always-on rezimu: jakmile je cas nastaven, prepni se
    if (!stopWhenDay && epochBase != 0) {
      Console.println("Cas nastaven -> prechazim do noc/den rezimu");
      return;
    }

    // v noci kazdych 5 s kontrola, jestli uz neni den
    if (stopWhenDay && millis() - lastTimeCheck >= 5000) {
      lastTimeCheck = millis();
      if (!isNightNow()) {
        Console.println("NOC: prisel den, koncim bdeni");
        break;
      }
    }

    bool p = pirActive();
    if (p && !lastPir) {
      runPhotoSession(stopWhenDay ? "PIR-noc" : "PIR-alwayson");
    }
    lastPir = p;

    delay(20);
  }
}

// Noc: bdi, rano (07:00) otevri okno a prejdi do denniho spanku.
static void runNightMode() {
  pollPirLoop(true);
  if (!isMaintenancePaused()) {
    ota_flash_run_blocking(OTA_WINDOW_MS);
  }
  enterDeepSleep(secondsUntilNextWindow());
}

// Bez casu: bdi a fot na kazdy PIR, dokud uzivatel nenastavi cas.
// Kazdych ~10 min zkusi WiFi + NTP, aby cas dostal sam.
static void runAlwaysOn() {
  Console.println("ALWAYS-ON: cas neni nastaven. Zkousim NTP kazdych ~10 min.");
  while (true) {
    ota_flash_run_blocking(OTA_WINDOW_MS);
    if (epochBase != 0) {
      proceedAfterWake();  // cas ziskan -> normalni rezim (nikdy se nevrati)
    }
    pollPirLoop(false, 600000);  // 10 min PIR, pak znovu NTP
  }
}

static void proceedAfterWake() {
  if (epochBase == 0) {
    runAlwaysOn();  // nikdy se nevrati
  }
  if (isNightNow()) {
    runNightMode();
  } else {
    enterDeepSleep(secondsUntilNextWindow());
  }
}

// ============================ SETUP / LOOP ==========================

void setup() {
  bootMs = millis();

  // 0) zhasnout vestavenou RGB LED (WS2812) - jinak sviti zelena
  rgbLedOff();

  // 1) co nejdriv dostat MOSFET do vypnuteho stavu
  pinMode(LIGHT_PIN, OUTPUT);
  digitalWrite(LIGHT_PIN, LIGHT_ACTIVE_HIGH ? LOW : HIGH);

  // 2) PIR vstup s pulldownem
  pinMode(PIR_PIN, INPUT_PULLDOWN);

  // 2b) baterie pres delic
  analogSetPinAttenuation(BATT_PIN, ADC_11db);

  // 3) brownout reset - deska ma napajeci spicky pri startu kamery
  esp_brownout_disable();
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);

  setenv("TZ", TZ_STRING, 1);
  tzset();

  Serial.begin(115200);
  delay(200);

  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();

  Console.println("\n=== Fototpast v3 (noc/den) ===");
  Console.printf("Probuzeni: ");
  if (cause == ESP_SLEEP_WAKEUP_TIMER) {
    Console.println("timer");
  } else if (cause == ESP_SLEEP_WAKEUP_UNDEFINED) {
    Console.println("zapnuti/reset");
  } else {
    Console.printf("jine (%d)\n", (int)cause);
  }
  Console.printf("RTC: epochBase=%ld, rtcHz=%lu\n",
                (long)epochBase, (unsigned long)rtcHz());

  if (timeMagic != TIME_MAGIC) {
    // novy model casu / stara verze firmwaru -> cas je neplatny
    epochBase = 0;
    epochBaseRtc = 0;
  }

  syncSystemTime();

  load_networks();
  loadPause();
  ota_flash_begin();

  bool powerOn = (cause == ESP_SLEEP_WAKEUP_UNDEFINED);

  if (powerOn) {
    // zapnuti / reset -> boot okno pro seriove prikazy
    Console.printf("Boot okno %lu s - prikazy: settime ... | wifi add <ssid> <heslo> | ota check | help\n",
                  (unsigned long)(BOOT_WINDOW_MS / 1000));
    uint32_t winStart = millis();
    while (millis() - winStart < BOOT_WINDOW_MS) {
      pollSerial();
      delay(20);
    }
  }

  // web/OTA okno jen pri zapnuti (na nabijecce lze drzet hodiny)
  if (powerOn) {
    ota_flash_run_blocking(OTA_WINDOW_MS);
  }

  proceedAfterWake();

  // sem se normalne nedostaneme
  while (true) {
    delay(1000);
  }
}

void loop() {
  // setup() nikdy nevrati (vzdy usneme nebo bezime always-on)
  delay(1000);
}
