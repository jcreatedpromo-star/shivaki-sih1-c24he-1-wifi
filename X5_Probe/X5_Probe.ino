/*
  X5 Probe: определитель протокола разъёма X5 WIFI, Shivaki SIH1-C24HE-1.
  Кондиционером НЕ управляет, только спрашивает состояние.

  Arduino IDE: плата "ESP32 Dev Module" (пакет esp32 by Espressif Systems).
  Других библиотек не нужно.

  XY-K485 -> ESP32:  VCC-VIN, GND-GND, TXD-GPIO17 (TX2), RXD-GPIO16 (RX2)

  После прошивки: WiFi "X5-Probe", пароль shivaki123, страница http://192.168.4.1
  Тот же результат виден в Serial Monitor на скорости 115200.
*/
#include <WiFi.h>
#include <WebServer.h>
// Определитель протокола на разъёме X5 WIFI (Shivaki SIH1-C24HE-1).
// Только чтение: шлёт запрос состояния Hisense и Tuya heartbeat.
// Команд управления кондиционером здесь нет.
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace x5 {

using Bytes = std::vector<uint8_t>;

inline const Bytes &hisense_query() {
  static const Bytes q{0xF4, 0xF5, 0x00, 0x40, 0x0C, 0x00, 0x00, 0x01, 0x01, 0xFE, 0x01,
                       0x00, 0x00, 0x66, 0x00, 0x00, 0x00, 0x01, 0xB3, 0xF4, 0xFB};
  return q;
}
inline const Bytes &tuya_heartbeat() {
  static const Bytes q{0x55, 0xAA, 0x00, 0x00, 0x00, 0x00, 0xFF};
  return q;
}

inline std::string hex(const Bytes &b, size_t max = 200) {
  std::string s;
  char t[4];
  for (size_t i = 0; i < b.size() && i < max; i++) {
    snprintf(t, sizeof(t), "%02X ", b[i]);
    s += t;
  }
  return s;
}

struct Result {
  bool hisense{false}, echo{false}, tuya{false};
  Bytes frame;  // последний верный ответ Hisense, удвоенные F4 уже убраны
};

// F4 F5 ... F4 FB; внутренние F4 удвоены; сумма байтов [2 .. size-5], старший байт первым.
inline void find_hisense(const Bytes &raw, Result &r) {
  for (size_t i = 0; i + 1 < raw.size(); i++) {
    if (raw[i] != 0xF4 || raw[i + 1] != 0xF5) continue;
    Bytes f{0xF4, 0xF5};
    bool done = false;
    size_t p = i + 2;
    while (p < raw.size()) {
      if (raw[p] != 0xF4) { f.push_back(raw[p++]); continue; }
      if (p + 1 >= raw.size()) break;
      if (raw[p + 1] == 0xF4) { f.push_back(0xF4); p += 2; continue; }
      if (raw[p + 1] == 0xFB) { f.push_back(0xF4); f.push_back(0xFB); done = true; }
      break;
    }
    if (!done || f.size() < 9 || f.size() != size_t(f[4]) + 9) continue;
    uint16_t sum = 0;
    for (size_t k = 2; k + 4 < f.size(); k++) sum += f[k];
    if (sum != ((f[f.size() - 4] << 8) | f[f.size() - 3])) continue;
    if (f[2] == 0x01) { r.hisense = true; r.frame = f; }
    else if (f[2] == 0x00) r.echo = true;  // наш собственный запрос
    i = p + 1;
  }
}

// 55 AA ver cmd lenH lenL data sum
inline void find_tuya(const Bytes &raw, Result &r) {
  for (size_t i = 0; i + 6 < raw.size(); i++) {
    if (raw[i] != 0x55 || raw[i + 1] != 0xAA) continue;
    size_t len = (raw[i + 4] << 8) | raw[i + 5];
    if (len > 1024 || i + 7 + len > raw.size()) continue;
    uint8_t sum = 0;
    for (size_t k = i; k < i + 6 + len; k++) sum += raw[k];
    if (sum != raw[i + 6 + len]) continue;
    if (raw[i + 2] == 0 && raw[i + 3] == 0 && len == 0) r.echo = true;
    else r.tuya = true;
  }
}

class Probe {
 public:
  enum State { IDLE, LISTEN, HISENSE, TUYA, DONE };
  std::string verdict{"Нажмите «Start»"};
  std::string last_hex{"-"};

  void start(uint32_t now) {
    raw_.clear(); r_ = Result(); last_hex = "-";
    state_ = LISTEN; t_ = now; n_ = 0;
    verdict = "1/3: слушаю линию 5 секунд";
  }
  bool running() const { return state_ != IDLE && state_ != DONE; }
  void on_byte(uint8_t b) {
    if (running() && raw_.size() < 4096) raw_.push_back(b);
  }
  // Возвращает байты, которые надо отправить сейчас, или пустой вектор.
  Bytes tick(uint32_t now) {
    if (!running()) return {};
    if (now - t_ < (state_ == LISTEN ? 5000u : 1000u)) return {};
    find_hisense(raw_, r_);
    find_tuya(raw_, r_);
    if (r_.hisense || r_.tuya) { finish_(); return {}; }
    if (state_ == LISTEN) { state_ = HISENSE; n_ = 0; }
    if (state_ == HISENSE) {
      if (n_ < 6) return ask_(now, "2/3: спрашиваю как Hisense", hisense_query());
      state_ = TUYA; n_ = 0;
    }
    if (n_ < 4) return ask_(now, "3/3: спрашиваю как Tuya", tuya_heartbeat());
    finish_();
    return {};
  }

 private:
  State state_{IDLE};
  uint32_t t_{0};
  int n_{0};
  Bytes raw_;
  Result r_;

  Bytes ask_(uint32_t now, const char *text, const Bytes &q) {
    t_ = now; n_++; verdict = text;
    return q;
  }
  void finish_() {
    state_ = DONE;
    last_hex = raw_.empty() ? "пусто" : hex(r_.hisense ? r_.frame : raw_);
    if (r_.hisense) {
      char t[200];
      const Bytes &f = r_.frame;
      if (f.size() >= 82 && f[13] == 0x66)
        snprintf(t, sizeof(t), "HISENSE, кадр %u байт. В комнате %u °C, задано %u °C",
                 (unsigned) f.size(), f[20], f[19]);
      else
        snprintf(t, sizeof(t), "HISENSE, но кадр необычный (%u байт). Пришлите HEX", (unsigned) f.size());
      verdict = t;
    } else if (r_.tuya) verdict = "TUYA. Пришлите HEX, нужна другая прошивка";
    else if (raw_.empty()) verdict = "ТИШИНА. Проверьте GND и питание, потом поменяйте местами A и B";
    else if (r_.echo) verdict = "Адаптер работает, кондиционер молчит. Поменяйте местами A и B";
    else verdict = "Есть байты, но протокол не узнан. Поменяйте A и B; если не помогло, пришлите HEX";
  }
};

inline Probe &probe() { static Probe p; return p; }

}  // namespace x5

static const int PIN_RX = 16;
static const int PIN_TX = 17;

WebServer server(80);
std::string shown_verdict, shown_hex;

static const char PAGE[] PROGMEM = R"HTML(<!doctype html><html lang="ru"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>X5 Probe</title>
<style>body{font:18px sans-serif;max-width:640px;margin:24px auto;padding:0 16px}
button{font-size:20px;padding:14px 28px;width:100%}#h{font:15px monospace;word-break:break-word}</style></head>
<body><h2>X5 Probe</h2><button onclick="fetch('/start',{method:'POST'}).then(load)">Start</button>
<h3>Result</h3><p id="r">...</p><h3>HEX</h3><p id="h">-</p>
<script>function load(){fetch('/state').then(x=>x.text()).then(t=>{const p=t.split('\n');
r.textContent=p[0];h.textContent=p[1]}).catch(()=>{})}setInterval(load,1000);load()</script></body></html>)HTML";

void setup() {
  Serial.begin(115200);
  Serial2.setRxBufferSize(1024);
  Serial2.begin(9600, SERIAL_8N1, PIN_RX, PIN_TX);

  WiFi.mode(WIFI_AP);
  WiFi.softAP("X5-Probe", "shivaki123");
  Serial.print("WiFi: X5-Probe, http://");
  Serial.println(WiFi.softAPIP());

  server.on("/", HTTP_GET, []() { server.send_P(200, "text/html; charset=utf-8", PAGE); });
  server.on("/start", HTTP_POST, []() {
    x5::probe().start(millis());
    server.send(200, "text/plain", "ok");
  });
  server.on("/state", HTTP_GET, []() {
    std::string s = x5::probe().verdict + "\n" + x5::probe().last_hex;
    server.send(200, "text/plain; charset=utf-8", s.c_str());
  });
  server.begin();
}

void loop() {
  server.handleClient();
  auto &p = x5::probe();
  while (Serial2.available()) p.on_byte(Serial2.read());
  auto tx = p.tick(millis());
  if (!tx.empty()) Serial2.write(tx.data(), tx.size());
  if (p.verdict != shown_verdict) { shown_verdict = p.verdict; Serial.println(shown_verdict.c_str()); }
  if (p.last_hex != shown_hex) { shown_hex = p.last_hex; Serial.print("HEX: "); Serial.println(shown_hex.c_str()); }
  delay(2);
}
