#pragma once
#include <Arduino.h>

// Индикатор на WS2812B (на плате — DD1, данные с GPIO2 через R2 220).
// Работает через neopixelWrite() из ядра ESP32 (RMT), внешних библиотек не нужно.
// Яркость ограничена ~25 %: канал не поднимается выше 64, иначе светодиод слепит.
//
// Состояния и рисунок:
//   BOOT        жёлтое мигание 1 Гц — идёт подключение к Wi-Fi
//   READY       зелёный ровно — готов, есть Wi-Fi
//   AP          фиолетовый ровно — готов, поднята своя точка доступа
//   TARGET_OFF  янтарный импульс раз в 2 с — питание цели выключено
//   BUSY        цвет текущей операции, ровно
//   PROGRESS    синий → зелёный по проценту записи Flash
//   ERASE       красное мигание 3 Гц — опасная операция
//   SUCCESS     зелёная вспышка 0,2 с, затем базовое состояние
//   ERROR       красный до следующей операции
//
// Кадр WS2812B занимает ~0,3 мс и блокирует вызов. Поэтому состояние применяется
// сразу при смене (события приходят из обработчиков), а tick() в loop() нужен
// только для мигания и для возврата из SUCCESS.
class Led {
 public:
  void begin(int pin) {
    pin_ = pin;
    if (pin_ >= 0) { last_[0] = last_[1] = last_[2] = 255; apply(); }
  }

  void boot() { set(BOOT); }
  void ready(bool ap) { set(ap ? AP : READY); }
  void targetOff() { set(TARGET_OFF); }
  void erase() { set(ERASE); }
  void ok() { stamp_ = millis(); set(SUCCESS); }
  void fail() { set(ERROR); }

  void busy(uint8_t r, uint8_t g, uint8_t b) {
    op_[0] = r; op_[1] = g; op_[2] = b;
    set(BUSY);
  }

  void progress(uint8_t percent) {
    pct_ = percent > 100 ? 100 : percent;
    set(PROGRESS);
  }

  void tick() {
    if (pin_ < 0) return;
    if (st_ == SUCCESS && millis() - stamp_ >= 200) st_ = base_;
    apply();
  }

 private:
  enum State : uint8_t { OFF, BOOT, READY, AP, TARGET_OFF, BUSY, PROGRESS, ERASE, SUCCESS, ERROR };

  static uint8_t mix(uint8_t from, uint8_t to, uint8_t pct) {
    return uint8_t(int(from) + (int(to) - int(from)) * int(pct) / 100);
  }

  void set(State s) {
    st_ = s;
    if (s == BOOT || s == READY || s == AP || s == TARGET_OFF) base_ = s;
    apply();
  }

  void apply() {
    if (pin_ < 0) return;
    const uint32_t now = millis();
    uint8_t r = 0, g = 0, b = 0;
    bool on = true;
    switch (st_) {
      case OFF: break;
      case BOOT:       on = (now % 1000) < 500; r = 48; g = 32; break;
      case READY:      g = 40; break;
      case AP:         r = 28; b = 48; break;
      case TARGET_OFF: on = (now % 2000) < 200; r = 40; g = 20; break;
      case BUSY:       r = op_[0]; g = op_[1]; b = op_[2]; break;
      case PROGRESS:   g = mix(16, 64, pct_); b = mix(64, 0, pct_); break;
      case ERASE:      on = (now % 333) < 166; r = 64; break;
      case SUCCESS:    g = 64; break;
      case ERROR:      r = 64; break;
    }
    write(on ? r : 0, on ? g : 0, on ? b : 0);
  }

  void write(uint8_t r, uint8_t g, uint8_t b) {
    if (r == last_[0] && g == last_[1] && b == last_[2]) return;
    last_[0] = r; last_[1] = g; last_[2] = b;
    neopixelWrite(pin_, r, g, b);
  }

  int pin_ = -1;
  State st_ = OFF, base_ = READY;
  uint8_t op_[3] = {0, 0, 0};
  uint8_t pct_ = 0;
  uint32_t stamp_ = 0;
  uint8_t last_[3] = {255, 255, 255};
};
