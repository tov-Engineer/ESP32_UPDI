/*
  ESP32 UPDI программатор для tinyAVR 0/1/2-series (ATtiny402, ATtiny404 и т.п.)
  Веб-интерфейс: информация о чипе, запись .hex во Flash, редактор EEPROM.

  Подключение (целевой чип питается от 3.3 В!):

    ESP32 TX ──[ 1k…4.7k ]──┬──── UPDI  (ATtiny402: вывод 6, ATtiny404: вывод 10)
    ESP32 RX ───────────────┘
    ESP32 3V3 ─────────────────── VCC
    ESP32 GND ─────────────────── GND

                         TX       RX
    ESP32-C3 Super Mini  GPIO7    GPIO6     (плата "Nologo ESP32C3 Super Mini")
    ESP32 (WROOM)        GPIO17   GPIO16    (на WROVER эти пины заняты PSRAM)

  Ядро Arduino-ESP32 2.x или 3.x. Внешние библиотеки не нужны.
*/
#include <WiFi.h>
#include <WebServer.h>
#include "updi.h"
#include "web_page.h"

// ============================ Настройки ============================
const char* WIFI_SSID = "MyWiFi";      // ваша сеть; если подключиться не удастся,
const char* WIFI_PASS = "password";    // поднимется собственная точка доступа
const char* AP_SSID   = "ESP32-UPDI";
const char* AP_PASS   = "updi1234";    // не короче 8 символов

#if CONFIG_IDF_TARGET_ESP32C3
// Не берите GPIO20/21 (на них загрузчик выводит лог при старте — это мусор на линии UPDI)
// и GPIO2/8/9 (strapping-пины; на GPIO8 светодиод, на GPIO9 кнопка BOOT).
const int      UPDI_RX_PIN = 6;
const int      UPDI_TX_PIN = 7;
#else
const int      UPDI_RX_PIN = 16;
const int      UPDI_TX_PIN = 17;
#endif
const uint32_t UPDI_BAUD   = 115200;

// Высоковольтный модуль (docs/hv_updi_schematic.html). -1 — модуль не подключён.
#if CONFIG_IDF_TARGET_ESP32C3
const int      HV_EN_PIN   = 5;    // 1 = импульс 12 В на линию UPDI
const int      TGT_OFF_PIN = 4;    // 1 = питание ATtiny выключено
#else
const int      HV_EN_PIN   = -1;
const int      TGT_OFF_PIN = -1;
#endif
// ===================================================================

// Адреса в пространстве данных UPDI (tinyAVR 0/1/2-series)
const uint16_t ADDR_REVID     = 0x0F01;  // SYSCFG.REVID: 0 = ревизия A, 1 = B...
const uint16_t ADDR_SIGNATURE = 0x1100;
const uint16_t ADDR_FUSES     = 0x1280;
const uint16_t ADDR_EEPROM    = 0x1400;
const uint16_t ADDR_FLASH     = 0x8000;
const size_t   FUSE_COUNT     = 11;     // 0x1280..0x128A, последний — LOCKBIT

HardwareSerial updiSerial(1);
UPDI updi;
WebServer server(80);

// Сигнатуры tinyAVR 0/1/2-series (первый байт всегда 0x1E), сверено с avrdude.conf
struct ChipId { uint8_t s1, s2; const char* name; uint8_t series; };
const ChipId CHIPS[] = {
  {0x91, 0x23, "ATtiny202", 0}, {0x91, 0x22, "ATtiny204", 0},
  {0x92, 0x27, "ATtiny402", 0}, {0x92, 0x26, "ATtiny404", 0}, {0x92, 0x25, "ATtiny406", 0},
  {0x93, 0x25, "ATtiny804", 0}, {0x93, 0x24, "ATtiny806", 0}, {0x93, 0x23, "ATtiny807", 0},
  {0x94, 0x25, "ATtiny1604", 0}, {0x94, 0x24, "ATtiny1606", 0}, {0x94, 0x23, "ATtiny1607", 0},

  {0x91, 0x21, "ATtiny212", 1}, {0x91, 0x20, "ATtiny214", 1},
  {0x92, 0x23, "ATtiny412", 1}, {0x92, 0x22, "ATtiny414", 1}, {0x92, 0x21, "ATtiny416", 1},
  {0x92, 0x20, "ATtiny417", 1},
  {0x93, 0x22, "ATtiny814", 1}, {0x93, 0x21, "ATtiny816", 1}, {0x93, 0x20, "ATtiny817", 1},
  {0x94, 0x22, "ATtiny1614", 1}, {0x94, 0x21, "ATtiny1616", 1}, {0x94, 0x20, "ATtiny1617", 1},
  {0x95, 0x21, "ATtiny3216", 1}, {0x95, 0x22, "ATtiny3217", 1},

  {0x92, 0x2C, "ATtiny424", 2}, {0x92, 0x2B, "ATtiny426", 2}, {0x92, 0x2A, "ATtiny427", 2},
  {0x93, 0x29, "ATtiny824", 2}, {0x93, 0x28, "ATtiny826", 2}, {0x93, 0x27, "ATtiny827", 2},
  {0x94, 0x2A, "ATtiny1624", 2}, {0x94, 0x29, "ATtiny1626", 2}, {0x94, 0x28, "ATtiny1627", 2},
  {0x95, 0x28, "ATtiny3224", 2}, {0x95, 0x27, "ATtiny3226", 2}, {0x95, 0x26, "ATtiny3227", 2},
};

struct {
  uint8_t sig[3];
  const ChipId* chip;   // nullptr, если сигнатуры нет в таблице
  uint32_t flashSize;
  uint16_t pageSize;
  uint16_t eepromSize;
} target;

static uint8_t image[32768];   // образ прошивки, принятый из браузера
static size_t imageLen = 0;
static bool imageOverflow = false;

String lastErr;

// ------------------------------------------------------------ помощники

bool err(const String& msg) { lastErr = msg; return false; }
bool chk(bool ok) { if (!ok) lastErr = updi.lastError(); return ok; }

String toHex(const uint8_t* d, size_t n) {
  static const char* H = "0123456789ABCDEF";
  String s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; i++) { s += H[d[i] >> 4]; s += H[d[i] & 15]; }
  return s;
}

void reply(bool ok, const String& fields = "") {
  String j = String("{\"ok\":") + (ok ? "true" : "false");
  if (!ok) j += ",\"err\":\"" + lastErr + "\"";
  if (fields.length()) j += "," + fields;
  j += "}";
  server.send(200, "application/json", j);
}

// Размеры памяти по сигнатуре: второй байт кодирует объём Flash
// (0x91 = 2 КБ, 0x92 = 4 КБ, 0x93 = 8 КБ, 0x94 = 16 КБ, 0x95 = 32 КБ)
bool decodeTarget() {
  if (target.sig[0] != 0x1E) return err("неизвестная сигнатура " + toHex(target.sig, 3));
  uint8_t code = target.sig[1];
  if (code < 0x91 || code > 0x95) return err("неподдерживаемый объём Flash, сигнатура " + toHex(target.sig, 3));
  target.flashSize  = 1024UL << (code - 0x90);
  target.pageSize   = target.flashSize >= 32768 ? 128 : 64;
  target.eepromSize = target.flashSize <= 2048 ? 64 : (target.flashSize <= 8192 ? 128 : 256);

  target.chip = nullptr;
  for (const ChipId& c : CHIPS)
    if (c.s1 == target.sig[1] && c.s2 == target.sig[2]) { target.chip = &c; break; }
  return true;
}

String chipName() {
  return target.chip ? String(target.chip->name) : String("неизвестный tinyAVR");
}

// Ошибка, которую повтор не исправит (неверные данные запроса, заблокированный чип)
bool retryable = true;
int tries = 0;
bool fatal(const String& msg) { retryable = false; return err(msg); }

// Режим высоковольтного входа для текущего запроса: страница передаёт hv=1
bool useHV = false;

// Выполнить операцию с чипом до 3 раз; после каждой попытки чип отпускается.
// Неудачные попытки печатаются в монитор порта — по ним видно, где сбоит связь.
template <typename F>
bool withRetry(const char* what, F op) {
  retryable = true;
  useHV = server.arg("hv") == "1";
  tries = 1;
  if (!updi.targetPowered()) {
    lastErr = "питание ATtiny выключено — включите его кнопкой «Питание: вкл»";
    return false;
  }
  for (tries = 1; tries <= 3; tries++) {
    lastErr = "";
    bool ok = op();
    updi.leaveProgmode(useHV);  // после HV-входа — сброс по питанию, PA0 снова GPIO/RESET
    if (ok) return true;
    Serial.printf("[%s] попытка %d: %s\n", what, tries, lastErr.c_str());
    if (!retryable) break;
    delay(20);
  }
  if (tries > 3) tries = 3;
  return false;
}

String triesField() { return "\"tries\":" + String(tries); }

// Подключиться, войти в режим программирования, прочитать сигнатуру.
// allowUnlock: если чип заблокирован, снять блокировку через Chip Erase.
// sib: если задан, туда читается System Information Block.
bool openTarget(bool allowUnlock, char* sib = nullptr) {
  if (useHV) {
    if (!updi.hasHV()) return fatal("высоковольтный модуль не настроен: задайте HV_EN_PIN и TGT_OFF_PIN");
    // Перебор t1 уже сделал десятки попыток — повторять его целиком нет смысла
    if (!updi.connectHV()) return fatal(updi.lastError());
  } else if (!updi.connect()) {
    lastErr = String(updi.lastError()) +
              (updi.hasHV() ? "; если PA0 переведён фьюзом в GPIO или RESET, включите «Высоковольтный вход»" : "");
    return false;
  }
  if (sib && !chk(updi.readSIB(sib))) return false;
  if (!updi.enterProgmode()) {
    if (!updi.locked()) return chk(false);
    if (!allowUnlock) return fatal(String(updi.lastError()) + "; снять блокировку можно только Chip Erase");
    if (!chk(updi.unlockByChipErase()) || !chk(updi.enterProgmode())) return false;
  }
  return chk(updi.read(ADDR_SIGNATURE, target.sig, 3)) && decodeTarget();
}

bool allFF(const uint8_t* d, size_t n) {
  for (size_t i = 0; i < n; i++) if (d[i] != 0xFF) return false;
  return true;
}

// ------------------------------------------------------------ обработчики HTTP

void handleRoot() {
  server.send_P(200, "text/html; charset=utf-8", PAGE_HTML);
}

void handleInfo() {
  char sib[17] = "?";
  uint8_t fuses[FUSE_COUNT];
  uint8_t revid = 0;
  bool ok = withRetry("info", [&] {
    return openTarget(false, sib) && chk(updi.read(ADDR_FUSES, fuses, FUSE_COUNT)) &&
           chk(updi.read(ADDR_REVID, &revid, 1));
  });

  String f = triesField() + ",\"sib\":\"" + String(sib) + "\"";
  if (ok) {
    f += ",\"name\":\"" + chipName() + "\"";
    f += ",\"series\":" + String(target.chip ? int(target.chip->series) : -1);
    f += ",\"rev\":\"" + String(char('A' + revid)) + "\"";
    f += ",\"sig\":\"" + toHex(target.sig, 3) + "\"";
    f += ",\"flash\":" + String(target.flashSize);
    f += ",\"page\":" + String(target.pageSize);
    f += ",\"eeprom\":" + String(target.eepromSize);
    f += ",\"fuses\":\"" + toHex(fuses, FUSE_COUNT) + "\"";
    if (useHV) f += ",\"t1\":" + String(updi.hvDelayMs());
  }
  reply(ok, f);
}

// Приём двоичного образа (multipart/form-data) — вызывается кусками
void handleFlashUpload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    imageLen = 0;
    imageOverflow = false;
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (imageLen + up.currentSize > sizeof(image)) {
      imageOverflow = true;
    } else {
      memcpy(image + imageLen, up.buf, up.currentSize);
      imageLen += up.currentSize;
    }
  }
}

void handleFlash() {
  bool doErase  = server.arg("erase") == "1";
  bool doVerify = server.arg("verify") == "1";
  uint32_t t0 = millis();
  size_t written = 0;

  if (imageOverflow || imageLen == 0) {
    lastErr = imageOverflow ? "файл слишком большой" : "пустой образ";
    imageLen = 0;
    return reply(false);
  }

  // Повтор безопасен: страница либо стирается и пишется заново (ERWP), либо весь чип
  // стирается в начале попытки.
  bool ok = withRetry("flash", [&] {
    written = 0;
    if (!openTarget(doErase)) return false;
    if (imageLen > target.flashSize)
      return fatal("образ (" + String(imageLen) + " Б) больше Flash (" + String(target.flashSize) + " Б)");
    if (doErase && !chk(updi.chipErase())) return false;

    const size_t page = target.pageSize;
    const size_t len = (imageLen + page - 1) / page * page;  // добиваем до целой страницы
    memset(image + imageLen, 0xFF, len - imageLen);

    for (size_t off = 0; off < len; off += page) {
      if (doErase && allFF(image + off, page)) continue;  // после стирания там и так 0xFF
      if (!chk(updi.writeFlashPage(ADDR_FLASH + off, image + off, page, !doErase))) return false;
      written += page;
    }

    if (doVerify) {
      uint8_t buf[128];
      for (size_t off = 0; off < len; off += page) {
        if (!chk(updi.read(ADDR_FLASH + off, buf, page))) return false;
        for (size_t i = 0; i < page; i++)
          if (buf[i] != image[off + i]) return err("ошибка проверки по адресу 0x" + String(off + i, HEX));
      }
    }
    return true;
  });
  imageLen = 0;

  String msg = chipName() + ": записано " + String(written) + " Б за " + String(millis() - t0) + " мс" +
               (doVerify ? ", проверка пройдена" : "");
  reply(ok, triesField() + ",\"msg\":\"" + msg + "\"");
}

void handleErase() {
  bool ok = withRetry("erase", [] { return openTarget(true) && chk(updi.chipErase()); });
  reply(ok, triesField());
}

void handleEepromRead() {
  uint8_t buf[256];
  bool ok = withRetry("eeprom-read", [&] {
    return openTarget(false) && chk(updi.read(ADDR_EEPROM, buf, target.eepromSize));
  });
  reply(ok, triesField() + (ok ? ",\"data\":\"" + toHex(buf, target.eepromSize) + "\"" : String()));
}

// Разбор аргумента w=0A=FF,1B=00,...  (адрес=значение, hex). Возвращает число пар или -1.
int parsePairs(uint8_t* addr, uint8_t* val, size_t maxN) {
  String w = server.arg("w");
  const char* p = w.c_str();
  size_t n = 0;
  while (*p) {
    char* e;
    long a = strtol(p, &e, 16);
    if (e == p || *e != '=') return err("неверный формат запроса"), -1;
    p = e + 1;
    long v = strtol(p, &e, 16);
    if (e == p || a < 0 || a > 255 || v < 0 || v > 255 || n >= maxN) return err("неверный формат запроса"), -1;
    addr[n] = uint8_t(a);
    val[n++] = uint8_t(v);
    p = (*e == ',') ? e + 1 : e;
  }
  return int(n);
}

void handleEepromWrite() {
  uint8_t addr[256], val[256];
  int parsed = parsePairs(addr, val, 256);
  if (parsed < 0) return reply(false);
  size_t n = size_t(parsed);
  bool ok;

  // Повтор безопасен: запись тех же значений в те же ячейки ничего не портит
  ok = withRetry("eeprom-write", [&] {
    if (!openTarget(false)) return false;
    for (size_t i = 0; i < n; i++) {
      if (addr[i] >= target.eepromSize) return fatal("адрес 0x" + String(addr[i], HEX) + " вне EEPROM");
      if (!chk(updi.writeEepromByte(ADDR_EEPROM + addr[i], val[i]))) return false;
    }
    return true;
  });
  reply(ok, triesField() + ",\"msg\":\"Записано ячеек: " + String(n) + "\"");
}

// Питание ATtiny: GET — состояние, POST on=1/0 — включить/выключить
void handlePower() {
  if (!updi.hasPowerSwitch()) {
    server.send(200, "application/json", "{\"ok\":true,\"present\":false}");
    return;
  }
  if (server.method() == HTTP_POST) {
    bool on = server.arg("on") == "1";
    updi.setTargetPower(on);
    Serial.printf("[power] питание ATtiny %s\n", on ? "включено" : "выключено");
  }
  server.send(200, "application/json",
              String("{\"ok\":true,\"present\":true,\"on\":") + (updi.targetPowered() ? "true" : "false") + "}");
}

// Какие фьюзы можно менять. Пустая строка — можно, иначе причина запрета.
// Номер = смещение от 0x1280: 0 WDTCFG, 1 BODCFG, 2 OSCCFG, 4 TCD0CFG, 5 SYSCFG0,
// 6 SYSCFG1, 7 APPEND, 8 BOOTEND. 3 и 9 — резерв, 10 — LOCKBIT (не трогаем).
String fuseProblem(uint8_t idx, uint8_t v, bool allowPinChange) {
  switch (idx) {
    case 0: case 1: case 2: case 6: case 7: case 8:
      return "";
    case 4:
      return (target.chip && target.chip->series == 1) ? "" : "TCD0CFG есть только у tinyAVR 1-series";
    case 5: {
      // RSTPINCFG (биты 3:2): 0 GPIO, 1 UPDI, 2 RESET, 3 резерв. GPIO и RESET отключают
      // UPDI: дальше прошить чип можно только высоковольтным входом. Поэтому такое значение
      // принимается только в режиме HV и с явным подтверждением на странице (rst=1).
      uint8_t pin = (v >> 2) & 3;
      if (pin == 1) return "";
      if (pin == 3) return "SYSCFG0: RSTPINCFG = 3 — резервное значение";
      if (!allowPinChange)
        return "SYSCFG0: перевести PA0 в GPIO или RESET можно только в режиме «Высоковольтный вход» с подтверждением";
      return "";
    }
    default:
      return "фьюз +" + String(idx) + " менять нельзя (резерв или LOCKBIT)";
  }
}

// Тело запроса: w=номер=значение,...  (hex)
void handleFuseWrite() {
  uint8_t idx[FUSE_COUNT], val[FUSE_COUNT];
  int parsed = parsePairs(idx, val, FUSE_COUNT);
  if (parsed < 0) return reply(false);
  size_t n = size_t(parsed);
  if (n == 0) { lastErr = "нет фьюзов для записи"; return reply(false); }

  // erase=1: если чип заблокирован, снять блокировку через Chip Erase (Flash и EEPROM
  // стираются) и записать фьюзы в той же сессии — так восстанавливается чип, к которому
  // иначе не подступиться.
  bool allowErase = server.arg("erase") == "1";

  // Повтор безопасен: фьюз просто перезаписывается тем же значением
  bool ok = withRetry("fuses", [&] {
    if (!openTarget(allowErase)) return false;
    bool allowPinChange = useHV && updi.hasHV() && server.arg("rst") == "1";
    for (size_t i = 0; i < n; i++) {
      String problem = fuseProblem(idx[i], val[i], allowPinChange);
      if (problem.length()) return fatal(problem);
    }
    for (size_t i = 0; i < n; i++)
      if (!chk(updi.writeFuse(ADDR_FUSES + idx[i], val[i]))) return false;

    // Проверка: читаем фьюзы обратно
    uint8_t now[FUSE_COUNT];
    if (!chk(updi.read(ADDR_FUSES, now, FUSE_COUNT))) return false;
    for (size_t i = 0; i < n; i++)
      if (now[idx[i]] != val[i])
        return err("фьюз +" + String(idx[i]) + " не записался: прочитано 0x" + String(now[idx[i]], HEX));
    return true;
  });
  reply(ok, triesField() + ",\"msg\":\"Записано фьюзов: " + String(n) + ", чип перезапущен с новыми значениями\"");
}

// ------------------------------------------------------------ setup / loop

void setup() {
  Serial.begin(115200);
  updi.begin(updiSerial, 1, UPDI_RX_PIN, UPDI_TX_PIN, UPDI_BAUD);
  updi.beginHV(HV_EN_PIN, TGT_OFF_PIN);

  WiFi.mode(WIFI_STA);
#if CONFIG_IDF_TARGET_ESP32C3
  // У многих C3 Super Mini неудачная антенна: на полной мощности Wi-Fi не подключается
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
#endif
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("Подключение к Wi-Fi");
  for (int i = 0; i < 20 && WiFi.status() != WL_CONNECTED; i++) { delay(500); Serial.print('.'); }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("Откройте http://" + WiFi.localIP().toString());
  } else {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS);
    Serial.println("Точка доступа " + String(AP_SSID) + ", откройте http://" + WiFi.softAPIP().toString());
  }

  server.on("/", HTTP_GET, handleRoot);
  server.on("/info", HTTP_GET, handleInfo);
  server.on("/flash", HTTP_POST, handleFlash, handleFlashUpload);
  server.on("/erase", HTTP_POST, handleErase);  server.on("/eeprom", HTTP_GET, handleEepromRead);
  server.on("/eeprom", HTTP_POST, handleEepromWrite);
  server.on("/fuses", HTTP_POST, handleFuseWrite);
  server.on("/power", HTTP_ANY, handlePower);
  server.begin();
}

void loop() {
  server.handleClient();
}
