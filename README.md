# xpa125b-lite

A small, modern controller for the Xiegu XPA125B amplifier on a WeMos D1 Mini (ESP8266): it keys the amp and sets its
band from the radio, as fast as the hardware allows, and shows on a web page how fast each switch was.

It's a cut-down rewrite of [xpa125b_controller](https://github.com/madpsy/xpa125b_controller) for the same board and
wiring, with two ways to follow the radio:

- **Hermes**: the Hermes-Lite 2's `FA…;` frequency frames on its UART set the band; PTT comes from the radio's TX line.
- **rigctl**: a Hamlib rigctld server (hl2trx's CAT port, `rigctld`, …) gives the frequency and PTT. With **hybrid**
  on, PTT comes from the TX line and rigctl gives only the frequency: the fastest and safest way.

plus **Manual** (band chosen on the page, PTT from the TX line) and **Off**. No MQTT, serial command set, other
amplifiers or radios: see the original for those.

## Wiring

The same board and pins as the original controller, so an existing one drops in. Only the amp's connector, the radio's
TX line and (for Hermes mode) its UART are used.

![Wiring: Hermes-Lite 2 EXTTR and DB1 to the D1 Mini, and the D1 Mini to the XPA125B ACC socket](images/wiring.svg)

### Connections

| From | To | Through | Needed for |
|---|---|---|---|
| D1 Mini **D1** (GPIO5) | XPA125B ACC **pin 2** (PTT in) | R4 → Q1 base; Q1 collector to pin 2, emitter to GND; R5 base to GND | always |
| D1 Mini **D2** (GPIO4) | XPA125B ACC **pin 3** (band voltage in) | R6 in series, C1 from pin 3 to GND | always |
| XPA125B ACC **pin 6** | GND | | always |
| Hermes-Lite **EXTTR** centre (low on TX) | D1 Mini **D3** (GPIO0) | DS1 in series, cathode (band) to EXTTR, anode to D3; R1 from D3 to 3V3 | Hermes, Manual and rigctl hybrid |
| Hermes-Lite **EXTTR** shell | GND | | as above |
| Hermes-Lite **DB1 pin 3** (TXD UART) | D1 Mini **D6** (GPIO12) | direct | Hermes mode |
| Hermes-Lite **DB1 pin 13** | GND | | Hermes mode |
| USB supply or computer | D1 Mini **USB** | | always (power and programming) |

D7 is the serial port's unused transmit pin: leave it unconnected. rigctl without hybrid needs only the amp side and
power: PTT and frequency then come over the network.

### Connectors

![Connectors: phono and 3.5 mm plugs to the Hermes-Lite 2, a 6-pin mini-DIN plug to the XPA125B, USB for power](images/connectors.svg)

The controller's three signal cables are wired into it permanently, with a plug on the end of each:

| Cable | Plug | Goes to | Pins |
|---|---|---|---|
| TX line | phono (RCA) | the Hermes-Lite's EXTTR phono socket | centre: TX line; shell: GND |
| UART | 3.5 mm stereo | a 3.5 mm stereo socket you fit to the Hermes-Lite | tip: DB1 pin 3; ring: not connected; sleeve: GND (DB1 pin 13) |
| Amp | 6-pin mini-DIN (the PS/2 type) | the XPA125B's ACC socket | 2: PTT; 3: band voltage; 6: GND |

The Hermes-Lite's rear panel hole marked `RF3` takes the 3.5 mm socket if it's unused. Plug and unplug the 3.5 mm cable
with the radio off: a jack can short tip to sleeve as it slides in. The amp's COMM socket is also 3.5 mm, but it's for
firmware updates: don't plug the UART cable into it.

The amp's ACC connector, all pins:

![XPA125B ACC 6-pin mini-DIN pinout: 1 not connected, 2 PTT in, 3 band voltage in, 4 ALC input, 5 not connected, 6 GND](images/acc-din.svg)

### Parts

| Part | Value | Job |
|---|---|---|
| D1 Mini | WeMos D1 Mini (ESP8266), or a clone | the controller |
| Q1 | 2N2222, or any small NPN (2N3904, BC547) | grounds the amp's PTT input |
| DS1 | BAT85 (or 1N5817) Schottky diode | stops the TX line feeding current into the board |
| R1 | 10 kΩ | holds D3 high in receive |
| R4 | 2.2 kΩ | Q1 base |
| R5 | 10 kΩ | keeps Q1 off while D1 isn't driven |
| R6 | 4.7 kΩ | band voltage filter |
| C1 | 470 nF ceramic (marked 474) | band voltage filter |
| cables | with a phono plug, a 3.5 mm stereo plug and a 6-pin mini-DIN plug | TX line, UART and amp |
| socket | 3.5 mm stereo, panel mount, with a lead to DB1 | the UART, on the Hermes-Lite |
| USB | cable and supply | power and programming |

### Why it's wired like this

- **PTT out (Q1, R4, R5)**: the amp's PTT input is grounded to transmit, and the XPA125B manual warns that 3.2 V or more
  on it permanently damages the amp's processor. Q1 only ever sinks the pin to ground and never drives a voltage onto
  it: never connect D1 straight to pin 2. D1 is undriven from power-up or reset until the firmware starts, and through a
  crash or the copy after a firmware update. R5 holds Q1 off then, so the amp stays in receive.
- **TX line in (DS1, R1)**: EXTTR is an open-collector output that the Hermes-Lite pulls low while it transmits. The D1 Mini
  already has a 10 kΩ pull-up on D3; R1 adds a second one for a firmer level next to RF. D3 is also the ESP8266's
  boot-mode pin: if it's low at power-up the board starts in flash mode and doesn't run. Power the board up with the
  radio in receive. DS1 lets the radio pull D3 low but blocks current the other way: without it, when the board has no
  power, R1 and the on-board pull-up load the TX line through the dead 3V3 rail, which could hold it low for anything
  else sharing it. R1 goes on the D3 side of DS1. Use a Schottky: its small drop keeps D3 at about 0.3 V on transmit,
  well under the ESP8266's 0.8 V low threshold, which an ordinary silicon diode (1N4148) wouldn't.
- **Hermes-Lite UART**: the gateware sends the `FA…;` frames on DB1 pin 3 at 9600 baud, as normal (not inverted) serial
  at 2.5 V logic, so it goes straight to D6. The AK4951 companion-board gateware builds send it inverted, which the
  firmware doesn't read. Some builds have the UART turned off (`hl2b5up_cicrx`, for one; `hl2b5up_main` has it on). If
  the page's Hermes frame count stays at 0 after you retune, check the gateware build and the pin.
- **Band voltage (R6, C1)**: D2 is 30 kHz PWM; R6 and C1 smooth it into the steady voltage the amp reads its band from.
  It settles in about 11 ms, well within the 100 ms the firmware waits after a band change before it allows keying, and
  the ripple is about 12 mV at most, against the 230 mV between the amp's bands. With the amp's own load, R6 sets the voltage
  the amp sees: if you change it, check the amp shows the right band on every band.
- **Grounds**: the D1 Mini, the Hermes-Lite and the amp share one ground. A poor ground shows up as the TX line
  glitching at high power.

The D1 Mini's USB socket powers it and programs it; nothing else is needed.

## PTT: how fast, and how it's kept safe

- **TX line**: the line's edge interrupt switches the amp itself, writing the GPIO set/clear registers directly, from
  flags the loop keeps current (keying allowed in this mode, band known, not locked out). Nothing of the loop, WiFi or
  the web server is in the path: keying takes a few microseconds, on the first edge.
- **Debounce without a stuck PTT**: a release is acted on once the line has stayed released for the debounce time
  (default 20 ms). It's timed by timer1, and when it's due the timer re-reads the line and unkeys if it's still
  released: a bounce or a glitch, even mid-over, keys again before then and the amp stays keyed (no chatter), while a
  real release can't be missed or wait on anything else. Every release edge re-arms it, so the last one counts. A
  key-on edge is never acted on late (that would switch the amp's relays with RF present). Backstops in the loop
  (none should ever act) finish a release that's overdue, release when the line is found released with nothing
  pending, and unkey if what keyed the amp no longer may.
- **TX → RX delay** (if set) is added to the hold, timed the same way (timer1, through the core's callback, shared
  with the band PWM).
- **rigctl**: one persistent TCP connection, Nagle off, WiFi power saving off. PTT is polled every 50 ms by default
  (one question in flight; a gap of 0 polls again the moment each reply arrives); frequency and mode are slipped in
  every 250 ms. Replies are framed by the
  question, so a late line can never be read as a PTT answer. A change keys the amp straight from the network callback.
  The first answer after connecting is only a baseline, so an over already in progress isn't keyed into half way.
- **Fail-safe**: if the rigctl link drops, goes silent or answers PTT with an error while rigctl has the amp keyed,
  the amp is unkeyed. A lost link also makes the band unknown until the frequency is read again.
- **Band**: TX is refused while the band is unknown (no frequency yet, one outside the amp's bands, or a change still
  waiting to be applied). The amp's band is never changed while it's keyed: a change waits until it lets go.
- **rigctl keying is late by nature**: PTT is seen up to one poll interval plus a round trip after the radio keys, so
  the amp's relays can switch after RF has started unless the radio delays its RF by more than that. Hybrid (PTT from
  the TX line) doesn't have this problem and is the safe way to run rigctl.
- **TX time limit** (default 300 s) unkeys the amp and locks it out (default 60 s); in rigctl mode the radio is also
  told to stop (`T 0`). The page shows the lockout and can clear it.

The web page lists every transition (and every refused or ignored one) with how fast the amp output switched:
for the TX line, from the interrupt handler starting to the output changing, by the CPU cycle counter, plus an
estimate (shown as such) for the chip entering the interrupt; for rigctl, from the reply arriving to the output
changing, with how late the radio's change could have been seen (the time since the previous poll plus half the round
trip). Min, average and max per source since boot. A scope on D3 and D1 gives the true end-to-end figure.

## Settings

Everything is set from the web page and kept on the board's flash in one JSON file (LittleFS `/settings.json`). It's
written atomically (a temporary file renamed over the old one), so a power cut mid-save keeps the previous settings.
Nothing user-specific is compiled in. Mode, hybrid and the manual band are saved when changed on the main page, so
they survive a restart.

- **First start, or WiFi unreachable for 20 s**: the board starts an open access point `xpa125b-setup`; join it and
  open <http://192.168.4.1> to enter your WiFi. It goes away by itself two minutes after the board is back on your
  network with nobody connected to it.
- On your network the board is at `http://xpa125b.local` (the hostname is a setting).
- **Over USB serial** (115200 baud), a line of settings JSON is applied and saved as the page does, e.g.
  `{"wifi_ssid":"MyNet","wifi_password":"…","mode":"rigctl","rigctl_host":"192.168.1.20"}`. `status` prints the
  live status.
- **Backup and restore** on the settings page: the backup leaves out the passwords, and a restore keeps the board's.
- **Admin password** (optional): when set, changes, settings and firmware uploads need it (HTTP basic auth, user
  `admin`). Without one, anyone on your network can change them, as with the original controller.
- **Factory reset** on the settings page erases the settings.

## API

| | |
|---|---|
| `GET /api/state` | live status (JSON) |
| `GET /api/history` | recent transitions |
| `POST /api/control` | `{"mode":"hermes"\|"rigctl"\|"manual"\|"none", "hybrid":bool, "manual_band":20, "clear_lockout":true, "reset_stats":true}` |
| `GET /api/settings`, `POST /api/settings` | settings (passwords are write-only) |
| `GET /api/backup` | settings as a file |
| `POST /api/update` | firmware upload (multipart, field `firmware`) |
| `POST /api/reboot`, `POST /api/factory-reset` | |
| `ws://…/ws` | live status and transitions |

## Build

Latest versions of everything: Arduino ESP8266 core 3.1.2 and, from the Library Manager, ArduinoJson 7,
ESP Async WebServer and ESP Async TCP (the maintained ESP32Async versions).

```sh
brew install arduino-cli
arduino-cli config init
arduino-cli config add board_manager.additional_urls https://arduino.esp8266.com/stable/package_esp8266com_index.json
arduino-cli core update-index
arduino-cli core install esp8266:esp8266
arduino-cli lib install ArduinoJson "ESP Async WebServer" "ESP Async TCP"

./build.sh                                  # web page, unit tests, firmware in build/
./build.sh --upload /dev/cu.usbserial-10    # and flash it over USB
```

In the Arduino IDE: board **LOLIN(WEMOS) D1 mini (clone)**, CPU frequency **160 MHz**, open `xpa125b-lite.ino`
(the folder name must match). After editing `web/index.html`, run `python3 tools/embed_web.py` (build.sh does it).

On Apple Silicon the ESP8266 toolchain is Intel-only: install Rosetta (`softwareupdate --install-rosetta`). Flash at
230400 baud or below (faster corrupts through the CH340 on macOS), and plug the board into the Mac directly rather
than through a dock. Later updates can go over WiFi from the settings page.

Unit tests for the pure logic (frequency to band, the FA parser, rigctl reply framing, the PTT gate, the TX limit) run
on the host: `./test/run.sh`.

## Licence

GNU General Public License v3.0: see [LICENSE](LICENSE).
