# Fototpast

Ostrý firmware pro **ESP32-S3 CAM s SD kartou** jako fotopast:
PIR detekuje pohyb → rozsvítí světlo přes PWM MOSFET → uloží sérii 5 fotek na SD.

## Chování

1. Po zapnutí je **30 s PIR warmup** (HC-SR501 potřebuje ~30–60 s na stabilizaci).
2. PIR na GPIO1 detekuje pohyb.
3. Zapne se světlo na GPIO21 (PWM MOSFET).
4. Po 400 ms (ustálení světla a expozice) se uloží **5 fotek** na SD, interval 400 ms.
5. Světlo se vypne a následuje **1 s cooldown**.
6. Pak je zařízení zase připravené.

Fotky se ukládají do `/photos`:
- s NTP (připojená WiFi): `20261211_173045_01.jpg` … `_05.jpg`
- bez NTP: `IMG_00001.jpg` …

## Zapojení

| Signál | ESP32-S3 | Poznámka |
| --- | --- | --- |
| PIR OUT | **GPIO1** | HC-SR501 výstup je 3,3 V |
| PIR VCC | 5 V | PIR napájej z 5 V, ne z 3,3 V |
| PIR GND | GND | |
| MOSFET signál | **GPIO21** | PWM 5 kHz, 10 bit |
| MOSFET GND | GND | |

**Důležité k MOSFETu:** pokud světlo svítí už při bootu, znamená to, že vstup
modulu „visí“ nebo je modul aktivní v nule. V kódu je GPIO21 nastavené co
nejdřív do vypnutého stavu. Pokud světlo svítí i po nahrání:

1. změň `LIGHT_ACTIVE_HIGH` v `src/main.cpp` z `1` na `0` (nebo naopak),
2. ideálně přidej na vstup MOSFET modulu **10k odpor proti GND** — podrží ho
   vypnutý i během bootu, kdy GPIO ještě není inicializované.

Světlo napájej z **samostatného zdroje** se společnou zemí. Nezapínej výkonové
světlo přímo z 3,3 V desky.

## Webové rozhraní

Po připojení k WiFi: `http://fototpast.local` nebo IP ze sériového monitoru.

Když se WiFi nepřipojí, najede nouzové AP:

- SSID: **`Fototpast`**
- heslo: **`fototpast`**
- adresa: **`http://192.168.4.1`**

| URL | Funkce |
| --- | --- |
| `/` | náhled kamery + tlačítka |
| `/stream` | MJPEG stream |
| `/jpg` | jeden snapshot |
| `/capture` | jedna fotka na SD |
| `/trigger` | ručně spustit sérii 5 fotek |
| `/light?on=1` | světlo na 60 s (test) |
| `/light?on=0` | světlo vypnout |
| `/files` | seznam fotek na SD |
| `/download?f=/photos/...` | stažení fotky |
| `/status` | JSON stav (PIR, světlo, režim, SD, IP) |

## Sériové příkazy (115200)

Když nemáš po ruce web:

- **`t`** — spustí testovací sérii 5 fotek
- **`l`** — zapne/vypne světlo (test, samo vypne po 60 s)

Každých 30 s se vypisuje stavový řádek:

```
Stav: idle | PIR=0 | svetlo=0 | fotek=23 | freeHeap=212908
```

## Rychlý start

1. Otevři projekt ve VS Code s rozšířením **PlatformIO**.
2. V `src/main.cpp` uprav WiFi:
   ```cpp
   #define WIFI_SSID "NazevTveSite"
   #define WIFI_PASS "TvojeHeslo"
   ```
3. Nahraj:
   ```bash
   ~/.platformio/penv/bin/pio run -t upload
   ```
   nebo tlačítko **Upload** v PlatformIO.
4. Sériový monitor na **115200 baud**.

## Konfigurace v `src/main.cpp`

| Makro | Význam |
| --- | --- |
| `PIR_PIN` | GPIO PIR (výchozí 1) |
| `PIR_ACTIVE_HIGH` | 1 = pohyb dává HIGH |
| `LIGHT_PIN` | GPIO MOSFET (výchozí 21) |
| `LIGHT_ACTIVE_HIGH` | 1 = HIGH rozsvítí, 0 = LOW rozsvítí |
| `LIGHT_ON_PERCENT` | výkon světla 0–100 |
| `LIGHT_WARMUP_MS` | zpoždění před focením po rozsvícení (400 ms) |
| `PHOTO_COUNT` | počet fotek v sérii (5) |
| `PHOTO_INTERVAL_MS` | rozestup fotek (400 ms) |
| `PIR_WARMUP_MS` | warmup PIR po startu |
| `PIR_COOLDOWN_MS` | pauza po sérii (výchozí 1000 ms) |
| `CAM_FRAMESIZE` | rozlišení (VGA) |
| `CAM_JPEG_QUALITY` | kvalita JPEG (12) |
| `CAM_JPEG_BUFFER` | velikost JPEG bufferu (128 KB) |

## Řešení problémů

### `ESP_ERR_NOT_SUPPORTED` / „Detected camera not supported“

Kamera není připojená nebo je špatně zasunutý kamerový pásek. Zkontroluj
konektor a resetuj desku. Ověřeno: po správném zapojení se vypíše
`Kamera OK, sensor PID=0x26`.

### Kamera vrací NULL / `FB-OVF`

Musí být nastavené `config.jpeg_quality` (např. 12) a dostatečný
`config.jpeg_buffer_size` (128 KB). S kvalitou 0 jsou JPEG framy větší než
buffer a kamera je zahazuje.

### Světlo svítí pořád

- Špatná polarita MOSFET modulu → přepni `LIGHT_ACTIVE_HIGH`.
- Chybí pulldown 10k na vstupu MOSFETu.
- Pokud svítí jen během série a pak zhasne, je vše správně.

### PIR má velké zpoždění

Zpoždění může být ze tří míst:

1. **Warmup po zapnutí** – prvních 30–45 s PIR stabilizuje. To je normální,
   fotopast nech zapnutou.
2. **Software cooldown** – v kódu je `PIR_COOLDOWN_MS` (nyní 1 s). Zmenši na
   `0`, pokud chceš úplně bez pauzy.
3. **Trimry na HC-SR501**:
   - **Tx** (čas sepnutí) – otoč úplně doleva na minimum (~2,5 s).
   - **Sx** (citlivost/dosah) – nastav podle potřeby.
   - Propojka **H** = opakované spouštění, **L** = jedno spuštění a pak
     dlouhá pauza. Pro fotopast nastav **H**.

U HC-SR501 je navíc pevná **blokovací doba ~2,5 s** po každém sepnutí. To je
důvod, proč druhé spuštění přijde až po ~2,5–3 s. Software to neovlivní.

Pro opravdu rychlou reakci na zvěř je lepší **mikrovlnný radar RCWL-0516**
(reaguje v milisekundách, není citlivý na teplotu) nebo infra závora.
PIR je fajn na člověka, ale má své fyzikální zpoždění.

Pokud máš jiný PIR modul (AM312, mini PIR), trimry nemá a pauzu řeší jen
software přes `PIR_COOLDOWN_MS`.

### Deska se resetuje při rozsvícení světla

Světlo bere moc proudu ze stejného zdroje. Napájej světlo samostatně se
společnou zemí. Brownout je v kódu vypnutý, ale podpětí může způsobit
nestabilitu.

### SD karta

Musí být **FAT32**. Fotky jsou v `/photos`.
