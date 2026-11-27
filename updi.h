#pragma once
#include <Arduino.h>

// Минимальный драйвер UPDI для tinyAVR 0/1/2-series (контроллер NVMCTRL версии 0):
// ATtiny202/402/204/404/212/412/214/414/.../1614/3216, ATtiny424/824/1624/3224 и т.п.
//
// Все адреса — в пространстве данных UPDI:
//   0x1000 NVMCTRL, 0x1100 сигнатура, 0x1280 фьюзы, 0x1400 EEPROM, 0x8000 Flash
class UPDI {
public:
  void begin(HardwareSerial& serial, int uartNum, int rxPin, int txPin, uint32_t baud = 115200);

  // Высоковольтный модуль (схема docs/hv_updi_schematic.html). Пин -1 — модуля нет.
  //   hvEnPin:   1 = импульс 12 В на линию UPDI
  //   tgtOffPin: 1 = питание ATtiny выключено и разряжено
  void beginHV(int hvEnPin, int tgtOffPin);
  bool hasHV() const { return hvEn >= 0 && tgtOff >= 0; }

  // Ручное управление питанием ATtiny (ключ Q3/Q4). Пока питание выключено,
  // линия UPDI держится в нуле, чтобы ATtiny не подпитывалась через PA0.
  bool hasPowerSwitch() const { return tgtOff >= 0; }
  void setTargetPower(bool on) { if (on) targetPowerOn(); else targetPowerOff(); }
  bool targetPowered() const { return powered; }

  bool connect(int attempts = 3);    // BREAK, настройка UPDI, проверка ответа
  bool connectHV();                  // сброс по питанию + импульс 12 В, затем connect()
  uint16_t hvDelayMs() const { return hvT1; }   // пауза t1, при которой вход удался

  bool readSIB(char out[17]);        // System Information Block, напр. "tinyAVR P:0D:0-3"
  bool enterProgmode();              // ключ "NVMProg " + сброс чипа
  bool unlockByChipErase();          // ключ "NVMErase" — снимает LOCKBIT, стирает всё
  // Сброс и отключение UPDI, программа чипа запускается. powerCycle — ещё и сброс
  // по питанию: после высоковольтного входа только он возвращает PA0 роль GPIO/RESET.
  void leaveProgmode(bool powerCycle = false);

  bool read(uint16_t addr, uint8_t* buf, size_t n);

  bool chipErase();                  // Flash + EEPROM (EEPROM сохраняется, если EESAVE=1)
  bool writeFlashPage(uint16_t addr, const uint8_t* data, size_t n, bool eraseFirst);
  bool writeEepromByte(uint16_t addr, uint8_t value);
  bool writeFuse(uint16_t addr, uint8_t value);   // addr = 0x1280 + номер фьюза

  bool locked() const { return isLocked; }
  const char* lastError() const { return err; }

private:
  HardwareSerial* ser = nullptr;
  int uartNum = 1;
  uint32_t baud = 115200;
  uint32_t guardUs = 0;        // пауза после ответа чипа перед нашей передачей
  uint32_t lastRxUs = 0;       // когда пришёл последний байт от чипа
  bool targetSpoke = false;    // последним по линии передавал чип
  int hvEn = -1, tgtOff = -1;  // пины высоковольтного модуля
  bool powered = true;         // питание ATtiny включено
  uint16_t hvT1 = 0;
  uint16_t hvGoodT1 = 0;       // последняя удачная пауза t1, пробуется первой
  const char* err = "";
  char errBuf[256];            // кириллица в UTF-8 — 2 байта на букву
  bool isLocked = false;

  bool fail(const char* msg) { err = msg; return false; }
  bool failRx(const char* what, size_t got, size_t want);

  // канальный уровень
  void sendBreak();
  int  recv();
  int  recvTarget();
  bool send(const uint8_t* d, size_t n);
  bool waitAck();
  bool stcs(uint8_t reg, uint8_t value);
  int  ldcs(uint8_t reg);
  int  lds8(uint16_t addr);
  bool sts8(uint16_t addr, uint8_t value);
  bool stPtr(uint16_t addr);
  bool repeat(size_t count);
  bool writeWords(uint16_t addr, const uint8_t* d, size_t n);
  bool key(const char* k);
  void resetTarget();
  void waitGuard();
  void targetPowerOff();
  void targetPowerOn();
  void hvPulse();
  bool hvTry(uint16_t t1);
  int  hvProbe(uint16_t t1);

  // NVMCTRL
  bool nvmWaitReady(uint32_t timeoutMs);
  bool nvmCommand(uint8_t cmd);
};
