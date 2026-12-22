// xpa125b-lite: an XPA125B amplifier controller for a WeMos D1 Mini (ESP8266).
//
// Two ways to follow the radio:
//   Hermes  the Hermes-Lite 2's FA frames on its UART (D6) set the band; PTT from the radio's TX line (D3)
//   rigctl  a Hamlib rigctld server (hl2trx, rigctld, ...) gives frequency and PTT; with hybrid on, PTT comes from
//           the TX line and rigctl gives only the frequency
// plus Manual (band chosen on the web page, PTT from the TX line) and Off.
//
// Wiring (unchanged from the original controller): D1 amp PTT out, D2 band voltage (PWM), D3 TX line in (active
// low), D6/D7 Hermes-Lite UART. Settings live on the board's flash (LittleFS), set from the web page.
//
// The code: ptt.* (the fast PTT path), rigctl.*, settings.*, app.* (modes, band, WiFi), web.* and web/index.html,
// logic.* (the pure parts, unit tested on the host by test/run.sh).

#include "app.h"

void setup() { app::setup(); }

void loop() { app::loop(); }
