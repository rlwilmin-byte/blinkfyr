# blinkfyr

A simple DIY Arduino-controlled switch and sync beeper for field gear (cameras, AudioMoths, 12V IR floodlights, and UV bug lights).

![blinkfyr Prototype Enclosure](docs/images/prototype_enclosure.jpg)

---

## What is this?

**blinkfyr** (*Swedish for "blinking beacon / lighthouse"*) is a small, hacky DIY project built around an Arduino Uno, a power MOSFET, an optocoupler, and a piezo beeper. 

It was originally built to synchronize an **AudioMoth** ultrasound recorder with an infrared wildlife camera, but it works as a general-purpose programmable switch for any 9V–15V DC gear you want to automate in the field (like a customizable Christmas light timer for ecological experiments).

---

## Why build it?

1. **Time-syncing different recorders**:
   Audio recorders and trail cameras usually drift out of sync over time, and getting GPS time under heavy tree cover can be tough or power-hungry. By flashing an IR light and beeping a loud chirp at the exact same instant, your cameras (video frame flash) and AudioMoths (audio spectrogram mark) get identical time markers so you can line up files later.
2. **Switching heavy 12V DC loads**:
   Standard Arduino pins only put out 5V and max out at 20–40 mA. To run 12V gear like an IR illuminator (~0.4A) or a high-power UV insect attractor (like a Gunnar Brehm LepiLED, ~1.1A), you need a MOSFET switch.
3. **Why the optocoupler?**:
   Common MOSFETs like the `IRF520` need ~10V on their gate to fully turn on. If you drive them straight from a 5V Arduino pin, the MOSFET only partially opens. That might work for small loads, but when running heavier gear (like the LepiLED), the voltage drops across the MOSFET and starves the load, causing the light's internal driver to rapidly blink/strobe. Adding a cheap `LTV-4N35` optocoupler lets the 5V Arduino pin switch the full 12V supply rail right into the MOSFET gate so it opens all the way with zero flickering.

---

## Unified Firmware & Companion Logger

All functionality is consolidated into a single firmware sketch and companion Python logger in [`blinkfyr/`](blinkfyr/):

- **Firmware**: [`blinkfyr/blinkfyr.ino`](blinkfyr/blinkfyr.ino)
- **PC Master Sync & Logger**: [`blinkfyr/logger.py`](blinkfyr/logger.py)
- **Full Command & Profile Guide**: [`blinkfyr/README.md`](blinkfyr/README.md)

### Switchable Operating Profiles (Saved in EEPROM)

You can switch between profiles anytime from the `logger.py` terminal (`m`, `u`, or `a`), and the Arduino remembers the selected profile across reboots and power cycles:

1. **`UV_DUTY` — UV LepiLED Attractor Duty-Cycler *(Default)***:
   * Alternates switched 12V DC output ON ↔ OFF continuously, starting in **ON**.
   * **3-minute sub-mode** (default on entry): 3 min ON / 3 min OFF (`3x 1.0s` confirmation chirps).
   * **15-second sub-mode** (`t` or Pin 2 button): 15s ON / 15s OFF (`5x 120ms` confirmation chirps).
   * Silent during steady ON/OFF periods so cameras visually track exact transitions on the IR floodlamp.
2. **`AUDIOMOTH` — Camera & AudioMoth Time-Sync Beacon**:
   * Simultaneously flashes the 12V DC output (IR floodlamp / LED) and sounds the 4.0 kHz piezo buzzer with an unambiguous pulse hierarchy:
     * **3 Long Beeps (`3x 1.0s`)** on startup/profile switch ($T=0$ calibration).
     * **1 Long Beep (`1x 1.0s`)** every **30 minutes** (drift-free periodic heartbeat).
     * **2 Short Beeps (`2x 250ms`)** on Pin 2 button press or `'b'`/`'t'` serial command (on-demand mark without disrupting the 30-min grid).

### Always-On PC Time Sync & Auto-Reconnect
* Running `python3 blinkfyr/logger.py` automatically detects the Arduino, syncs its drift-free fallback clock to the PC's wall-clock schedule on every connect and USB reconnect, refreshes phase sync every 60 seconds, triggers exact wall-clock transitions (`:00/:03/:06...`, `:00/:15/:30/:45`, or `:00:00/:30:00`), and logs every event edge with millisecond PC timestamps to `blinkfyr_log.csv`.
* Unplugging the PC leaves the board running autonomously in the field, phase-locked to the last PC sync.

---

## Circuit Schematic

![blinkfyr Schematic](docs/images/schematic.png)

### Key connections:
* **Arduino Pin 8**: Sends 5V signal through a 560Ω resistor to the optocoupler input (Pins 1 & 2).
* **Optocoupler Pin 5**: Connected to +12V power rail.
* **Optocoupler Pin 4**: Outputs switched 12V through a 220Ω resistor to the `IRF520` MOSFET gate.
* **MOSFET Gate**: Pulled down to GND with a 10kΩ resistor so it stays off when Pin 8 is LOW.
* **MOSFET Drain**: Switches the negative side of the DC output jack.
* **Flyback Diode (1N4004)**: Placed across the DC output (band to +12V) to clamp inductive spikes.
* **Drain LED**: A small indicator LED with a 1kΩ resistor wired between +12V and Drain so you can see when the switch is active.
* **Piezo Sounder (PKM22EPP-40)**: Driven on Arduino Pin 9 with `tone(9, 4000)`. 4.0 kHz is its resonant frequency, so it gives maximum volume with very little current.
* **Pushbutton**: Wired between Arduino Pin 2 and GND using Arduino's built-in `INPUT_PULLUP`.

*Detailed schematic notes can be found in [docs/SCHEMATIC.md](docs/SCHEMATIC.md).*

---

## Perfboard Layout

The prototype was soldered on a standard Jaycar HP9556 experimenter board. Because looking at copper traces on the back while inserting parts on the front gets confusing, here are both sides drawn out side-by-side:

![blinkfyr Board Layout](docs/images/board_layout_both_sides.png)

*Step-by-step soldering checklist and multimeter checks are in [docs/BOARD_LAYOUT.md](docs/BOARD_LAYOUT.md).*

---

## Parts List

| Part | Value / Model | Purpose |
| :--- | :--- | :--- |
| **Microcontroller** | Arduino Uno | Runs the timing logic (powered via `VIN` from 9V–15V). |
| **MOSFET** | IRF520 (N-Channel, TO-220) | Switches the ground side of your 12V gear. |
| **Optocoupler** | LTV-4N35 (6-pin DIP) | Uses 5V from Pin 8 to switch 12V onto the MOSFET gate. |
| **Piezo Buzzer** | PKM22EPP-40 (Murata passive) | 4.0 kHz acoustic sync tone. |
| **Flyback Diode** | 1N4004 | Clamps kickback from inductive loads / long wires. |
| **Indicator LED** | Standard 3mm/5mm Green LED | Lights up whenever the MOSFET drain is conducting. |
| **Tactile Button** | Standard 6x6mm momentary button | Manual trigger & mode switching. |
| **Resistor R_in** | 560 Ω (or 1.0 kΩ) | Limits current into optocoupler LED (~7 mA). |
| **Resistor R_gate**| 220 Ω | Gate damping resistor. |
| **Resistor R_pd** | 10 kΩ | Pull-down resistor on gate to keep it off when idle. |
| **Resistor R_led** | 1.0 kΩ | Current limiter for indicator LED on 12V rail. |
| **Power Jacks** | 2.1mm DC barrel jacks | Power input and switched DC output. |
| **Perfboard** | Jaycar HP9556 (or similar) | Prototyping board. |

*Full component inventory and resistor color bands are in [docs/BOM.md](docs/BOM.md).*

---

## Quickstart

1. Flash [`blinkfyr/blinkfyr.ino`](blinkfyr/blinkfyr.ino) to your Arduino Uno using the Arduino IDE.
2. Wire up the board according to the [layout guide](docs/BOARD_LAYOUT.md) and check your connections with a multimeter before plugging into power.
3. *(Optional)* Run `python3 blinkfyr/logger.py` on your PC to sync the clock, toggle between `UV_DUTY` (default) and `AUDIOMOTH` profiles via terminal commands (`m`, `u`, `a`), and log millisecond timestamps to CSV.
4. Plug in 9V–15V DC power (bench PSU, 12V battery, etc.) into the power input jack.
5. Plug your 12V loads (IR illuminator, UV light, etc.) into the switched DC output jack.

*(Tip: If using a security IR floodlamp that has a built-in daylight sensor dome on the front, stick a piece of black electrical tape over it so it fires in bright rooms during testing!)*

---

## Acknowledgments

Developed with pair-programming assistance from **Google DeepMind's Antigravity (Gemini)** for circuit troubleshooting, schematic generation, and firmware drafting.

---

## License

[MIT License](LICENSE) — Feel free to use, modify, or adapt this for your own projects!
