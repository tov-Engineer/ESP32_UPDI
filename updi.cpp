#include "updi.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"

namespace {
const uint32_t TIMEOUT_MS = 30;

// Высоковольтный вход (даташит ATtiny202/402, разд. «UPDI Enable with High-Voltage Override»)
const uint32_t HV_PULSE_US = 500;   // рекомендация даташита: 100 мкс…1 мс
const uint32_t HV_OFF_MS   = 20;    // питание выключено: разряд до <0,5 В при ≤ 100 мкФ
// Пауза t1 от включения питания до импульса. После системного сброса выход GPIO на PA0
// отключён не меньше 8,8 мс — в это окно и должен попасть импульс. Но при сбросе по питанию
// сам сброс длится ещё время старта SUT (фьюз SYSCFG1, до 64 мс, отсчитывает неточный
// генератор 32 кГц). Поэтому t1 перебирается с шагом 3 мс — меньше половины окна.
// Удачная пауза запоминается и в следующий раз пробуется первой.
const uint16_t HV_T1_FIRST_MS = 1, HV_T1_LAST_MS = 100, HV_T1_STEP_MS = 3;
// Защитный интервал программатора при смене направления (чип передавал -> мы передаём),
// Microchip рекомендует вставлять его и со стороны отладчика.
const uint32_t GUARD_BITS = 8;

const uint8_t SYNCH = 0x55;
const uint8_t ACK   = 0x40;

// Инструкции UPDI
const uint8_t LDS = 0x00, STS = 0x40, LD = 0x20, ST = 0x60;
const uint8_t LDCS = 0x80, STCS = 0xC0, REPEAT = 0xA0, KEY = 0xE0;
// Модификаторы
const uint8_t PTR_INC = 0x04, PTR_ADDR = 0x08;    // для LD/ST
const uint8_t ADDR16 = 0x04;                      // для LDS/STS
const uint8_t DATA8 = 0x00, DATA16 = 0x01;
const uint8_t KEY_SIB = 0x04, SIB_16BYTES = 0x01;

// Регистры CS (Control/Status) самого UPDI
const uint8_t CS_STATUSA = 0x00, CS_CTRLA = 0x02, CS_CTRLB = 0x03;
const uint8_t ASI_KEY_STATUS = 0x07, ASI_RESET_REQ = 0x08, ASI_SYS_STATUS = 0x0B;

// UPDI.CTRLA: IBDLY (бит 7) — межбайтовая задержка в ответах чипа;
// GTVAL (биты 2:0) — защитный интервал чипа перед ответом: 0 = 128 бит (по умолчанию),
// 4 = 8 бит. 128 бит — это ~1.1 мс перед каждым ACK, с 8 битами прошивка в разы быстрее.
const uint8_t CTRLA_VALUE    = (1 << 7) | 0x04;
const uint8_t CTRLB_CCDETDIS = 1 << 3;  // отключить детектор коллизий
const uint8_t CTRLB_UPDIDIS  = 1 << 2;  // отключить UPDI
const uint8_t KEY_CHIPERASE  = 1 << 3;
const uint8_t KEY_NVMPROG    = 1 << 4;
const uint8_t SYS_LOCKSTATUS = 1 << 0;
const uint8_t SYS_NVMPROG    = 1 << 3;
const uint8_t SYS_RSTSYS     = 1 << 5;
const uint8_t RESET_SIGNATURE = 0x59;

// NVMCTRL (версия 0)
const uint16_t NVM_CTRLA  = 0x1000;
const uint16_t NVM_STATUS = 0x1002;
const uint16_t NVM_DATA   = 0x1006;  // DATAL
const uint16_t NVM_ADDR   = 0x1008;  // ADDRL, ADDRH = +1
const uint8_t NVM_FBUSY = 1 << 0, NVM_EEBUSY = 1 << 1, NVM_WRERROR = 1 << 2;
const uint8_t CMD_WP = 0x01;    // записать страницу
const uint8_t CMD_ERWP = 0x03;  // стереть и записать страницу
const uint8_t CMD_PBC = 0x04;   // очистить буфер страницы
const uint8_t CMD_CHER = 0x05;  // стереть весь чип
const uint8_t CMD_WFU = 0x07;   // записать фьюз
}  // namespace

void UPDI::begin(HardwareSerial& serial, int uartNumber, int rxPin, int txPin, uint32_t baudRate) {
  ser = &serial;
  uartNum = uartNumber;
  baud = baudRate;
  guardUs = GUARD_BITS * 1000000UL / baud;
  ser->setRxBufferSize(1024);
  ser->begin(baud, SERIAL_8E2, rxPin, txPin);

  // Выше 57600 бод ядро ставит порог FIFO в 120 байт, и короткие ответы чипа попадают
  // в программу только по прерыванию таймаута приёма. Порог в 1 байт отдаёт каждый
  // байт сразу — меньше задержка на каждом ACK и ответе.
  ser->setRxFIFOFull(1);
}

bool UPDI::failRx(const char* what, size_t got, size_t want) {
  snprintf(errBuf, sizeof errBuf, "%s: получено %u из %u Б", what, unsigned(got), unsigned(want));
  err = errBuf;
  return false;
}

// ---------------------------------------------------------------- канальный уровень

// BREAK: линия в низком уровне дольше 24.6 мс — так UPDI сбрасывается при любой скорости.
// Скорость UART при этом не меняем: на ESP32-C3 (ядро 4.0) возврат с 300 бод через
// updateBaudRate() оставлял делитель от 300 бод, и UART навсегда застревал на ~9900 бод.
// Вместо этого на 30 мс инвертируем выход TX: свободная линия становится нулём.
void UPDI::sendBreak() {
  ser->flush();  // дождаться окончания передачи
  uart_set_line_inverse((uart_port_t)uartNum, UART_SIGNAL_TXD_INV);
  delay(30);
  uart_set_line_inverse((uart_port_t)uartNum, UART_SIGNAL_INV_DISABLE);
  delay(2);
  ser->flush(false);  // выбросить из приёмника мусор, принятый во время BREAK
  targetSpoke = false;
}

int UPDI::recv() {
  uint32_t t0 = millis();
  while (!ser->available()) {
    if (millis() - t0 > TIMEOUT_MS) return -1;
  }
  return ser->read();
}

// Приём байта, переданного самим чипом (не эха): запоминаем время для защитного интервала
int UPDI::recvTarget() {
  int c = recv();
  if (c >= 0) {
    lastRxUs = micros();
    targetSpoke = true;
  }
  return c;
}

void UPDI::waitGuard() {
  if (targetSpoke) {
    while (micros() - lastRxUs < guardUs) {}
    targetSpoke = false;
  }
}

// Линия общая: каждый отправленный байт тут же приходит обратно эхом.
// Эхо вычитываем и сверяем — заодно это проверка, что линия исправна.
bool UPDI::send(const uint8_t* d, size_t n) {
  waitGuard();
  ser->write(d, n);
  for (size_t i = 0; i < n; i++) {
    int c = recv();
    if (c < 0) return fail("нет эха на линии UPDI (проверьте RX, TX и резистор)");
    if (c != d[i]) return fail("эхо не совпало (коллизия на линии UPDI)");
  }
  return true;
}

bool UPDI::waitAck() {
  if (recvTarget() != ACK) return fail("нет ACK от целевого чипа");
  return true;
}

bool UPDI::stcs(uint8_t reg, uint8_t value) {
  const uint8_t f[] = {SYNCH, uint8_t(STCS | reg), value};
  return send(f, sizeof f);
}

int UPDI::ldcs(uint8_t reg) {
  const uint8_t f[] = {SYNCH, uint8_t(LDCS | reg)};
  if (!send(f, sizeof f)) return -1;
  int c = recvTarget();
  if (c < 0) failRx("целевой чип не отвечает (питание? вывод UPDI?)", 0, 1);
  return c;
}

int UPDI::lds8(uint16_t addr) {
  const uint8_t f[] = {SYNCH, LDS | ADDR16 | DATA8, uint8_t(addr), uint8_t(addr >> 8)};
  if (!send(f, sizeof f)) return -1;
  int c = recvTarget();
  if (c < 0) failRx("таймаут LDS", 0, 1);
  return c;
}

bool UPDI::sts8(uint16_t addr, uint8_t value) {
  const uint8_t f[] = {SYNCH, STS | ADDR16 | DATA8, uint8_t(addr), uint8_t(addr >> 8)};
  return send(f, sizeof f) && waitAck() && send(&value, 1) && waitAck();
}

bool UPDI::stPtr(uint16_t addr) {
  const uint8_t f[] = {SYNCH, ST | PTR_ADDR | DATA16, uint8_t(addr), uint8_t(addr >> 8)};
  return send(f, sizeof f) && waitAck();
}

// Следующая инструкция LD/ST выполнится count раз (1..256)
bool UPDI::repeat(size_t count) {
  const uint8_t f[] = {SYNCH, REPEAT, uint8_t(count - 1)};
  return send(f, sizeof f);
}

bool UPDI::key(const char* k) {
  uint8_t f[10] = {SYNCH, KEY};
  for (int i = 0; i < 8; i++) f[2 + i] = k[7 - i];  // ключ передаётся задом наперёд
  return send(f, sizeof f);
}

void UPDI::resetTarget() {
  stcs(ASI_RESET_REQ, RESET_SIGNATURE);
  stcs(ASI_RESET_REQ, 0x00);
}

// Запись n байт (n чётное, до 512) словами через указатель с автоинкрементом
bool UPDI::writeWords(uint16_t addr, const uint8_t* d, size_t n) {
  if (!stPtr(addr) || !repeat(n / 2)) return false;
  const uint8_t f[] = {SYNCH, ST | PTR_INC | DATA16, d[0], d[1]};
  if (!send(f, sizeof f) || !waitAck()) return false;
  for (size_t i = 2; i < n; i += 2) {
    if (!send(d + i, 2) || !waitAck()) return false;
  }
  return true;
}

// ---------------------------------------------------------------- сессия

bool UPDI::connect(int attempts) {
  err = "";
  isLocked = false;

  // Защита от повторения бага со скоростью: фактическая скорость UART должна быть заданной
  uint32_t real = ser->baudRate();
  if (real < baud * 97 / 100 || real > baud * 103 / 100) {
    snprintf(errBuf, sizeof errBuf, "UART ESP32 работает на %u бод вместо %u", unsigned(real), unsigned(baud));
    err = errBuf;
    return false;
  }

  for (int attempt = 0; attempt < attempts; attempt++) {
    sendBreak();
    sendBreak();  // двойной BREAK гарантированно сбрасывает UPDI из любого состояния
    if (stcs(CS_CTRLB, CTRLB_CCDETDIS) && stcs(CS_CTRLA, CTRLA_VALUE)) {
      int st = ldcs(CS_STATUSA);
      if (st > 0 && (st >> 4) != 0) return true;
      if (st >= 0) fail("неверный ответ UPDI.STATUSA");
    }
    delay(5);
  }
  return false;
}

// ---------------------------------------------------------------- высоковольтный вход

void UPDI::beginHV(int hvEnPin, int tgtOffPin) {
  hvEn = hvEnPin;
  tgtOff = tgtOffPin;
  if (hvEn >= 0) { pinMode(hvEn, OUTPUT); digitalWrite(hvEn, LOW); }
  if (tgtOff >= 0) { pinMode(tgtOff, OUTPUT); digitalWrite(tgtOff, LOW); }  // ATtiny включена
}

// Пока ATtiny без питания, линия держится в нуле (инверсия TX): иначе ток через встроенный
// диод Q1 и защитный диод PA0 подпитает ATtiny, и сброса по питанию не будет.
void UPDI::targetPowerOff() {
  if (tgtOff < 0) return;
  ser->flush();
  uart_set_line_inverse((uart_port_t)uartNum, UART_SIGNAL_TXD_INV);
  digitalWrite(tgtOff, HIGH);
  powered = false;
}

void UPDI::targetPowerOn() {
  if (tgtOff < 0) return;
  uart_set_line_inverse((uart_port_t)uartNum, UART_SIGNAL_INV_DISABLE);  // линия в покое = 1
  digitalWrite(tgtOff, LOW);
  powered = true;
}

// Импульс 12 В. TX в это время обязан быть единицей: при нуле Q1 откроется и прижмёт линию.
// Прерывания на время импульса запрещены, чтобы Wi-Fi не растянул его дольше 1 мс.
void UPDI::hvPulse() {
  static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
  ser->flush();
  portENTER_CRITICAL(&mux);
  gpio_set_level((gpio_num_t)hvEn, 1);
  esp_rom_delay_us(HV_PULSE_US);
  gpio_set_level((gpio_num_t)hvEn, 0);
  portEXIT_CRITICAL(&mux);
}

// Одна попытка: сброс по питанию, пауза t1, импульс, одна попытка обычного входа.
// После импульса PA0 работает как UPDI до следующего сброса по питанию; первый BREAK
// из connect() — это и есть «прижать линию к нулю» после импульса.
bool UPDI::hvTry(uint16_t t1) {
  hvT1 = t1;
  targetPowerOff();
  delay(HV_OFF_MS);
  targetPowerOn();
  delay(t1);
  hvPulse();
  return connect(1);
}

// Результат одной попытки: 0 — чип не ответил, 1 — ответил и не заблокирован,
// 2 — ответил, но LOCKSTATUS = 1. Импульс, пришедший во время стартового сброса (SUT),
// включает UPDI раньше, чем чип загрузит фьюзы, и чип выглядит заблокированным, хотя это
// не так: даташит требует подавать импульс только после выхода из сброса.
int UPDI::hvProbe(uint16_t t1) {
  if (!hvTry(t1)) return 0;
  int s = ldcs(ASI_SYS_STATUS);
  if (s < 0) return 0;
  return (s & SYS_LOCKSTATUS) ? 2 : 1;
}

bool UPDI::connectHV() {
  if (!hasHV()) return fail("высоковольтный модуль не настроен (пины HV_EN и TGT_OFF)");
  if (hvGoodT1 && hvProbe(hvGoodT1) == 1) return true;

  uint16_t lockedT1 = 0;   // первая пауза, при которой чип ответил, но как заблокированный
  for (uint16_t t1 = HV_T1_FIRST_MS; t1 <= HV_T1_LAST_MS; t1 += HV_T1_STEP_MS) {
    if (t1 == hvGoodT1) continue;
    int r = hvProbe(t1);
    if (r == 1) {
      hvGoodT1 = t1;
      Serial.printf("[hv] вход удался при t1 = %u мс\n", unsigned(t1));
      return true;
    }
    if (r == 2 && !lockedT1) {
      lockedT1 = t1;
      Serial.printf("[hv] t1 = %u мс: чип отвечает как заблокированный, ищу паузу дальше\n", unsigned(t1));
    }
  }
  hvGoodT1 = 0;

  // Незаблокированного входа нет. Если чип отвечал хоть при какой-то паузе, входим с ней:
  // либо он действительно заблокирован, либо окно после сброса недостижимо — в обоих
  // случаях остаётся Chip Erase, а он работает и при таком входе.
  if (lockedT1 && hvTry(lockedT1)) {
    Serial.printf("[hv] вход только при t1 = %u мс, чип выглядит заблокированным\n", unsigned(lockedT1));
    return true;
  }
  hvT1 = 0;
  return fail("высоковольтный вход не удался ни при одной паузе t1 = 1…100 мс");
}

bool UPDI::readSIB(char out[17]) {
  const uint8_t f[] = {SYNCH, KEY | KEY_SIB | SIB_16BYTES};
  if (!send(f, sizeof f)) return false;
  for (int i = 0; i < 16; i++) {
    int c = recvTarget();
    if (c < 0) return failRx("таймаут чтения SIB", i, 16);
    out[i] = (c >= 0x20 && c < 0x7F && c != '"' && c != '\\') ? char(c) : '.';
  }
  out[16] = 0;
  return true;
}

bool UPDI::enterProgmode() {
  int s = ldcs(ASI_SYS_STATUS);
  if (s < 0) return false;
  if (s & SYS_NVMPROG) return true;  // уже в режиме программирования

  // После сброса по питанию чип ещё выдерживает время старта SUT (до 64 мс). При
  // высоковольтном входе импульс приходит именно в это время, поэтому сначала
  // дожидаемся выхода из сброса: пока он идёт, LOCKSTATUS может читаться единицей.
  uint32_t t0 = millis();
  while (s & SYS_RSTSYS) {
    if (millis() - t0 > 200) break;
    delay(1);
    s = ldcs(ASI_SYS_STATUS);
    if (s < 0) return false;
  }
  const int sBefore = s;

  if (!key("NVMProg ")) return false;
  int ks = ldcs(ASI_KEY_STATUS);
  if (ks < 0) return false;
  if (!(ks & KEY_NVMPROG)) {
    snprintf(errBuf, sizeof errBuf, "ключ NVMProg не принят (SYS_STATUS 0x%02X, KEY_STATUS 0x%02X)", sBefore, ks);
    err = errBuf;
    return false;
  }

  resetTarget();

  // После сброса ждём бит NVMPROG
  t0 = millis();
  for (;;) {
    s = ldcs(ASI_SYS_STATUS);
    if (s < 0) return false;
    if ((s & SYS_NVMPROG) && !(s & SYS_RSTSYS)) return true;
    if (millis() - t0 > 300) {
      // В сообщение — сырые регистры: до ключа, KEY_STATUS и после сброса
      if ((s & SYS_LOCKSTATUS) && !(s & SYS_RSTSYS)) {
        isLocked = true;
        snprintf(errBuf, sizeof errBuf,
                 "чип заблокирован (LOCKBIT), нужен Chip Erase (SYS_STATUS 0x%02X -> 0x%02X, KEY_STATUS 0x%02X)",
                 sBefore, s, ks);
      } else {
        snprintf(errBuf, sizeof errBuf,
                 "не удалось войти в режим программирования (SYS_STATUS 0x%02X -> 0x%02X, KEY_STATUS 0x%02X)",
                 sBefore, s, ks);
      }
      err = errBuf;
      return false;
    }
    delay(1);
  }
}

bool UPDI::unlockByChipErase() {
  if (!key("NVMErase")) return false;
  int ks = ldcs(ASI_KEY_STATUS);
  if (ks < 0) return false;
  if (!(ks & KEY_CHIPERASE)) {
    snprintf(errBuf, sizeof errBuf, "ключ NVMErase не принят (KEY_STATUS 0x%02X)", ks);
    err = errBuf;
    return false;
  }

  resetTarget();

  uint32_t t0 = millis();
  for (;;) {
    int s = ldcs(ASI_SYS_STATUS);
    if (s < 0) return false;
    if (!(s & (SYS_LOCKSTATUS | SYS_RSTSYS))) break;
    if (millis() - t0 > 500) {
      snprintf(errBuf, sizeof errBuf, "Chip Erase не снял блокировку (SYS_STATUS 0x%02X)", s);
      err = errBuf;
      return false;
    }
    delay(1);
  }
  isLocked = false;
  return true;
}

void UPDI::leaveProgmode(bool powerCycle) {
  resetTarget();
  stcs(CS_CTRLB, CTRLB_UPDIDIS | CTRLB_CCDETDIS);
  if (powerCycle && hasHV()) {
    targetPowerOff();
    delay(HV_OFF_MS);
    targetPowerOn();
  }
}

bool UPDI::read(uint16_t addr, uint8_t* buf, size_t n) {
  while (n) {
    size_t m = n > 256 ? 256 : n;
    if (!stPtr(addr) || !repeat(m)) return false;
    const uint8_t f[] = {SYNCH, LD | PTR_INC | DATA8};
    if (!send(f, sizeof f)) return false;
    for (size_t i = 0; i < m; i++) {
      int c = recvTarget();
      if (c < 0) return failRx("таймаут чтения памяти", i, m);
      buf[i] = uint8_t(c);
    }
    addr += m;
    buf += m;
    n -= m;
  }
  return true;
}

// ---------------------------------------------------------------- NVMCTRL v0

bool UPDI::nvmWaitReady(uint32_t timeoutMs) {
  uint32_t t0 = millis();
  for (;;) {
    int s = lds8(NVM_STATUS);
    if (s < 0) return false;
    if (s & NVM_WRERROR) return fail("NVMCTRL: ошибка записи (WRERROR)");
    if (!(s & (NVM_FBUSY | NVM_EEBUSY))) return true;
    if (millis() - t0 > timeoutMs) return fail("NVMCTRL: таймаут ожидания");
  }
}

bool UPDI::nvmCommand(uint8_t cmd) {
  return sts8(NVM_CTRLA, cmd);
}

bool UPDI::chipErase() {
  return nvmWaitReady(100) && nvmCommand(CMD_CHER) && nvmWaitReady(1000);
}

// Страница: очистить буфер -> заполнить буфер -> команда записи
bool UPDI::writeFlashPage(uint16_t addr, const uint8_t* data, size_t n, bool eraseFirst) {
  return nvmWaitReady(100) && nvmCommand(CMD_PBC) && nvmWaitReady(100) &&
         writeWords(addr, data, n) &&
         nvmCommand(eraseFirst ? CMD_ERWP : CMD_WP) && nvmWaitReady(100);
}

// В EEPROM стираются и пишутся только байты, загруженные в буфер страницы,
// поэтому соседние ячейки не меняются.
bool UPDI::writeEepromByte(uint16_t addr, uint8_t value) {
  return nvmWaitReady(100) && nvmCommand(CMD_PBC) && nvmWaitReady(100) &&
         sts8(addr, value) &&
         nvmCommand(CMD_ERWP) && nvmWaitReady(100);
}

// Фьюз пишется через NVMCTRL: адрес -> ADDR, значение -> DATA, команда WFU.
// Новое значение начинает действовать после сброса чипа.
bool UPDI::writeFuse(uint16_t addr, uint8_t value) {
  return nvmWaitReady(100) &&
         sts8(NVM_ADDR, uint8_t(addr)) && sts8(NVM_ADDR + 1, uint8_t(addr >> 8)) &&
         sts8(NVM_DATA, value) &&
         nvmCommand(CMD_WFU) && nvmWaitReady(100);
}
