# blinkfyr Unified Firmware & PC Master Clock Logger

Single consolidated Arduino firmware ([`blinkfyr.ino`](blinkfyr.ino)) and Python companion ([`logger.py`](logger.py)) supporting both **UV LepiLED Duty-Cycling** and **AudioMoth + Camera Time-Sync Beaconing**, with EEPROM profile persistence and automatic PC wall-clock synchronization.

---

## Operating Profiles

The active profile is stored in Arduino **EEPROM** so it persists across resets, USB serial connections, and power cycles. **Factory default is `UV_DUTY`.**

| Feature | `UV_DUTY` *(Default)* | `AUDIOMOTH` |
| :--- | :--- | :--- |
| **Output Behavior** | Alternates switched 12V DC output (Pin 8) + Pin 13 LED continuously ON ↔ OFF | Output + LED + 4.0 kHz piezo fire *simultaneously* during pulses; OFF between pulses |
| **Sub-Modes** | `3-MIN` (default on entry) or `15-SEC` | `30-MIN` periodic heartbeat + on-demand marks |
| **Boot / Profile Entry** | Starts **ON** in `3-MIN` + 3x 1.0s chirps (0.5s pause) | Starts **OFF**, emits **TRIPLE** pulse (3x 1.0s ON / 1.0s OFF) |
| **Periodic Event** | Toggles ON ↔ OFF every 3 min (`:00, :03, :06, ...`) or 15 sec (`:00, :15, :30, :45`) | Emits **SINGLE** 1.0s pulse every 30 min (`:00:00` and `:30:00`) |
| **Physical Button (Pin 2)** | Toggles `3-MIN` ↔ `15-SEC`, resets to ON, plays confirmation chirps (`3x 1.0s` or `5x 120ms`) | Emits **DOUBLE** short pulse (`250ms ON, 200ms OFF, 250ms ON`) without disturbing the 30-min grid |

---

## PC Wall-Clock Synchronization & Auto-Reconnect

When running `python3 logger.py`:
1. **Sync on Every Connect & Reconnect**: On startup (and automatically if the USB cable is unplugged and plugged back in), `logger.py` queries the active EEPROM profile (`?`), calculates the exact remaining milliseconds until the next wall-clock boundary, and sends `SYNC:<ms>` to phase-lock the Arduino's drift-free fallback timer.
2. **Master Wall-Clock Triggering**: While connected, `logger.py` triggers transitions via `'p'` at exact wall-clock boundaries (`:00:00`/`:30:00` for `AUDIOMOTH`, `:00/:03/:06...` for `UV_DUTY 3-MIN`, `:00/:15/:30/:45` for `UV_DUTY 15-SEC`) and refreshes `SYNC:<ms>` every 60 seconds (plus immediately on any mode/profile change) to eliminate ceramic resonator drift.
3. **Seamless Field Fallback**: Unplugging the USB cable leaves the Arduino running autonomously on its phase-locked, drift-free `millis()` schedule.

---

## Quickstart

### 1. Flash the Firmware
1. Open [`blinkfyr.ino`](blinkfyr.ino) in the Arduino IDE.
2. Select **Board: Arduino Uno** and your serial port, then click **Upload**.

### 2. Run the Python Logger & Terminal Controller
```bash
# One-time dependency install
pip install pyserial

# Auto-detect port and log to blinkfyr_log.csv
python3 logger.py

# Or specify port and/or custom CSV output file
python3 logger.py /dev/ttyACM0 field_session.csv   # Linux
python3 logger.py COM3 field_session.csv           # Windows
```

---

## Interactive Terminal Commands

While `logger.py` is running (or via Arduino Serial Monitor at `115200` baud), type a command and press **Enter**:

| Command | Action |
| :--- | :--- |
| `m` | Toggle profile (`UV_DUTY` ↔ `AUDIOMOTH`, saved in EEPROM) |
| `u` | Switch to `UV_DUTY` profile (saved in EEPROM) |
| `a` | Switch to `AUDIOMOTH` profile (saved in EEPROM) |
| `t` | In `UV_DUTY`: toggle `3-MIN` ↔ `15-SEC`. In `AUDIOMOTH`: manual **DOUBLE** beep |
| `b` | Manual **DOUBLE** short beep (coupled output+buzzer in `AUDIOMOTH`, buzzer-only chirp in `UV_DUTY`) |
| `p` | Force immediate periodic transition/pulse and re-sync schedule |
| `r` | Re-trigger startup sequence for current profile |
| `s` | Force immediate PC wall-clock `SYNC:<ms>` packet |
| `?` | Query active profile, sub-mode, PC sync status, and remaining fallback ms |
| `q` / `Ctrl+C` | Flush CSV and exit cleanly |

---

## Example CSV Output (`blinkfyr_log.csv`)

```csv
PC_Timestamp,State,Profile,Mode_or_Pattern,Step,Arduino_Uptime_ms,Event_Reason,Raw_Message
2026-12-03 10:40:00.014,ON,UV_DUTY,3-MIN,0/0,12,BOOT_INIT,STATE: ON  | PROFILE: UV_DUTY | MODE: 3-MIN | STEP: 0/0 | UPTIME_MS: 12 | EVENT: BOOT_INIT
2026-12-03 10:42:00.003,OFF,UV_DUTY,3-MIN,0/0,120001,PC_TRIGGER,STATE: OFF | PROFILE: UV_DUTY | MODE: 3-MIN | STEP: 0/0 | UPTIME_MS: 120001 | EVENT: PC_TRIGGER
2026-12-03 10:42:15.200,ON,AUDIOMOTH,TRIPLE,1/5,135198,SERIAL_PROFILE_AUDIOMOTH,STATE: ON  | PROFILE: AUDIOMOTH | MODE: TRIPLE | STEP: 1/5 | UPTIME_MS: 135198 | EVENT: SERIAL_PROFILE_AUDIOMOTH
```
