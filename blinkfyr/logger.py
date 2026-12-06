#!/usr/bin/env python3
"""
blinkfyr - Unified Master Clock Sync & Live PC Event Logger
https://github.com/rlwilmin-byte/blinkfyr

Features:
1. Profile & Sub-Mode Awareness:
   - Tracks active firmware profile (`UV_DUTY` default or `AUDIOMOTH`) and sub-mode
     (`3-MIN` or `15-SEC` for UV_DUTY; `30-MIN` for AUDIOMOTH).
   - Switch profiles anytime from the terminal (`m`, `u`, `a`); Arduino saves the
     selected profile in EEPROM across reboots and power cycles.
2. Always-On PC Wall-Clock Synchronization & Auto-Reconnect:
   - Synchronizes Arduino's drift-free fallback timer on every connection, every
     reconnection after USB unplug/replug, every mode switch, and every 60 seconds.
   - Triggers exact wall-clock transitions via `'p'`:
     * UV_DUTY (3-MIN):  :00, :03, :06, ..., :57
     * UV_DUTY (15-SEC): :00, :15, :30, :45
     * AUDIOMOTH:        :00:00 and :30:00
3. Sub-Millisecond CSV Logging (`blinkfyr_log.csv`):
   - Logs every event edge with PC wall-clock timestamp (`YYYY-MM-DD HH:MM:SS.mmm`).

Usage:
    pip install pyserial
    python3 logger.py [optional_port] [optional_output_file.csv]
"""

import csv
import datetime
import os
import sys
import threading
import time

try:
    import serial
    import serial.tools.list_ports
except ImportError:
    print("\n[ERROR] 'pyserial' is not installed.")
    print("Please install it by running:\n    pip install pyserial\n")
    sys.exit(1)


BAUD_RATE = 115200
SYNC_REFRESH_INTERVAL_SEC = 60.0
RECONNECT_POLL_SEC = 2.0
BOOTLOADER_WAIT_SEC = 1.8
FALLBACK_CUSHION_MS = 150

RESET_RESYNC_EVENTS = {
    "BOOT_INIT",
    "SCRIPT_STARTUP",
    "SERIAL_PROFILE_UV",
    "SERIAL_PROFILE_AUDIOMOTH",
    "SERIAL_PROFILE_TOGGLE",
    "BUTTON_TOGGLE",
    "SERIAL_SUBMODE_TOGGLE",
}


KNOWN_USB_VIDS = {0x2341, 0x2A03, 0x1A86, 0x0403, 0x10C4}


def find_arduino_port():
    """Attempts to auto-detect a connected Arduino / USB Serial device across Linux, macOS, and Windows."""
    ports = list(serial.tools.list_ports.comports())
    if not ports:
        return None

    for p in ports:
        meta = " ".join(
            str(x or "") for x in (p.description, p.hwid, p.manufacturer, p.product)
        ).lower()
        if p.vid in KNOWN_USB_VIDS or any(
            kw in meta for kw in ("arduino", "ch340", "ftdi", "cp210", "usb serial", "usbmodem", "usbserial")
        ):
            return p.device

    for p in ports:
        dev = p.device or ""
        if any(prefix in dev for prefix in ("/dev/ttyACM", "/dev/ttyUSB", "/dev/cu.usbmodem", "/dev/cu.usbserial")):
            return p.device

    real_ports = [p for p in ports if (p.hwid or "").lower() != "n/a"]
    if len(real_ports) == 1:
        return real_ports[0].device
    return None


def parse_event_line(line):
    """
    Parses blinkfyr structured telemetry formatted as:
    STATE: ON | PROFILE: UV_DUTY | MODE: 3-MIN | STEP: 0/0 | UPTIME_MS: 0 | EVENT: BOOT_INIT
    """
    data = {}
    for part in line.split("|"):
        if ":" in part:
            k, v = part.split(":", 1)
            data[k.strip().upper()] = v.strip()
    return data


def get_interval_seconds(profile, submode):
    """Returns the schedule period in seconds for the active profile and sub-mode."""
    if (profile or "").upper() == "AUDIOMOTH":
        return 1800
    if (submode or "").upper() == "15-SEC":
        return 15
    return 180


def get_next_boundary(interval_sec, now=None, min_lead_sec=0.05):
    """
    Calculates the next exact wall-clock boundary for `interval_sec` (15, 180, or 1800)
    anchored to the top of the current hour.
    """
    if now is None:
        now = datetime.datetime.now()
    hour_start = now.replace(minute=0, second=0, microsecond=0)
    elapsed_sec = (now - hour_start).total_seconds()
    steps = int((elapsed_sec + min_lead_sec) // interval_sec) + 1
    return hour_start + datetime.timedelta(seconds=steps * interval_sec)


def get_ms_until(target, now=None):
    """Returns milliseconds remaining until `target` datetime."""
    if now is None:
        now = datetime.datetime.now()
    delta = (target - now).total_seconds()
    return max(0, int(delta * 1000))


def get_mode_switch_lead_sec(interval_sec):
    """Avoid cutting off a newly entered state if a wall-clock boundary is <2-5s away."""
    return min(5.0, interval_sec * 0.3)


def send_sync_command(ser, ms_remaining, interval_ms):
    """
    Sends `SYNC:<ms>` to phase-lock the Arduino's fallback timer.
    Adds a small cushion while connected so the PC's exact wall-clock `'p'` trigger
    always arrives just before the internal fallback timer.
    """
    target_ms = min(interval_ms + 1000, max(1, ms_remaining + FALLBACK_CUSHION_MS))
    msg = f"SYNC:{target_ms}\n"
    ser.write(msg.encode("ascii"))
    ser.flush()
    return target_ms


def format_timestamp(dt):
    return dt.strftime("%Y-%m-%d %H:%M:%S.%f")[:-3]


def print_banner(csv_filename, fixed_port):
    port_desc = fixed_port if fixed_port else "Auto-detect"
    print("\n================================================================")
    print("  blinkfyr Unified Master Clock Sync & Live Event Logger")
    print(f"  Port: {port_desc} | Baud: {BAUD_RATE}")
    print(f"  CSV Log: {os.path.abspath(csv_filename)}")
    print("  Auto-Reconnect & PC Time-Sync: ENABLED (syncs on every connect)")
    print("  Profiles (persisted in Arduino EEPROM):")
    print("    - UV_DUTY (default): 3-MIN or 15-SEC ON/OFF LepiLED duty cycle")
    print("    - AUDIOMOTH:         30-MIN heartbeat + manual camera/audio mark")
    print("  Interactive Commands (type letter + Enter):")
    print("    'm' -> Toggle profile (UV_DUTY <-> AUDIOMOTH)")
    print("    'u' -> Switch to UV_DUTY profile")
    print("    'a' -> Switch to AUDIOMOTH profile")
    print("    't' -> UV_DUTY: toggle 3-MIN <-> 15-SEC | AUDIOMOTH: double beep")
    print("    'b' -> Manual double short beep")
    print("    'p' -> Force immediate periodic trigger & resync")
    print("    'r' -> Re-trigger startup sequence for current profile")
    print("    's' -> Force immediate PC wall-clock SYNC packet")
    print("    '?' -> Query board profile, mode, sync state, and uptime")
    print("    'q' or Ctrl+C -> Clean exit")
    print("================================================================\n")


def keyboard_input_loop(shared, stop_event):
    """Background thread reading interactive terminal commands."""
    while not stop_event.is_set():
        try:
            user_input = sys.stdin.readline()
            if not user_input:
                break
            cmd = user_input.strip()
            if not cmd:
                continue

            lower = cmd.lower()
            if lower in ("q", "quit", "exit"):
                print("[INFO] Clean exit requested via keyboard.")
                stop_event.set()
                break

            char_cmd = lower[0]
            with shared["lock"]:
                ser = shared["ser"]
                if ser is None:
                    print("  [!] Not currently connected to blinkfyr; waiting to reconnect...")
                    continue

                try:
                    if char_cmd == "m":
                        ser.write(b"m")
                        ser.flush()
                        print("  --> Sent profile toggle ('m') [UV_DUTY <-> AUDIOMOTH]")
                    elif char_cmd == "u":
                        ser.write(b"u")
                        ser.flush()
                        print("  --> Sent switch to UV_DUTY profile ('u')")
                    elif char_cmd == "a":
                        ser.write(b"a")
                        ser.flush()
                        print("  --> Sent switch to AUDIOMOTH profile ('a')")
                    elif char_cmd == "t":
                        ser.write(b"t")
                        ser.flush()
                        print("  --> Sent sub-mode / manual toggle ('t')")
                    elif char_cmd == "b":
                        ser.write(b"b")
                        ser.flush()
                        print("  --> Sent manual double beep ('b')")
                    elif char_cmd in ("p", "f"):
                        ser.write(b"f")
                        ser.flush()
                        interval_sec = shared["interval_sec"]
                        target = get_next_boundary(
                            interval_sec,
                            min_lead_sec=get_mode_switch_lead_sec(interval_sec),
                        )
                        shared["target_boundary"] = target
                        ms = get_ms_until(target)
                        send_sync_command(ser, ms, interval_sec * 1000)
                        shared["last_sync_mono"] = time.monotonic()
                        print(f"  --> Forced immediate trigger & re-synced next boundary ({target.strftime('%H:%M:%S')})")
                    elif char_cmd == "r":
                        ser.write(b"r")
                        ser.flush()
                        print("  --> Sent startup sequence re-trigger ('r')")
                    elif char_cmd == "s":
                        interval_sec = shared["interval_sec"]
                        target = get_next_boundary(interval_sec)
                        shared["target_boundary"] = target
                        ms = get_ms_until(target)
                        sent_ms = send_sync_command(ser, ms, interval_sec * 1000)
                        shared["last_sync_mono"] = time.monotonic()
                        print(f"  --> Sent forced SYNC:{sent_ms}ms (next boundary: {target.strftime('%H:%M:%S')})")
                    elif char_cmd == "?":
                        ser.write(b"?")
                        ser.flush()
                        print("  --> Sent status query ('?')")
                    else:
                        print(f"  [!] Unknown command '{cmd}'. Valid commands: m, u, a, t, b, p, r, s, ?, q")
                except (serial.SerialException, OSError) as exc:
                    print(f"  [!] Serial write failed: {exc}")
        except Exception:
            break


def open_and_sync_connection(fixed_port, shared):
    """Attempts to open the serial port, wait for Uno boot, and request state for PC sync."""
    port = fixed_port or find_arduino_port()
    if not port:
        return None, None

    print(f"[{format_timestamp(datetime.datetime.now())}] Connecting to blinkfyr on {port} @ {BAUD_RATE} baud...")
    try:
        ser = serial.Serial(port, BAUD_RATE, timeout=0.1)
    except (serial.SerialException, OSError) as exc:
        print(f"[{format_timestamp(datetime.datetime.now())}] [WARN] Could not open {port}: {exc}")
        return None, None

    # Wait for Arduino Uno DTR auto-reset / bootloader
    time.sleep(BOOTLOADER_WAIT_SEC)

    with shared["lock"]:
        shared["ser"] = ser
        shared["needs_initial_sync"] = True
        try:
            # If no boot banner/BOOT_INIT arrived on DTR reset, query active profile
            if ser.in_waiting == 0:
                ser.write(b"?")
                ser.flush()
        except (serial.SerialException, OSError):
            try:
                ser.close()
            except Exception:
                pass
            shared["ser"] = None
            shared["needs_initial_sync"] = False
            return None, None

    print(f"[{format_timestamp(datetime.datetime.now())}] Connected on {port}. Waiting for board telemetry to lock PC time-sync...")
    return ser, port


def close_connection(shared):
    with shared["lock"]:
        ser = shared["ser"]
        shared["ser"] = None
        if ser is not None:
            try:
                ser.close()
            except Exception:
                pass


def main():
    fixed_port = sys.argv[1] if len(sys.argv) > 1 and not sys.argv[1].endswith(".csv") else None
    csv_filename = sys.argv[2] if len(sys.argv) > 2 else (
        sys.argv[1] if len(sys.argv) > 1 and sys.argv[1].endswith(".csv") else "blinkfyr_log.csv"
    )

    file_exists = os.path.exists(csv_filename)
    csv_file = open(csv_filename, mode="a", newline="", encoding="utf-8")
    csv_writer = csv.writer(csv_file)

    if not file_exists:
        csv_writer.writerow([
            "PC_Timestamp",
            "State",
            "Profile",
            "Mode_or_Pattern",
            "Step",
            "Arduino_Uptime_ms",
            "Event_Reason",
            "Raw_Message",
        ])
        csv_file.flush()

    print_banner(csv_filename, fixed_port)

    shared = {
        "ser": None,
        "lock": threading.Lock(),
        "profile": "UV_DUTY",
        "submode": "3-MIN",
        "interval_sec": 180,
        "target_boundary": get_next_boundary(180),
        "last_sync_mono": time.monotonic(),
        "needs_initial_sync": False,
    }

    stop_event = threading.Event()
    input_thread = threading.Thread(target=keyboard_input_loop, args=(shared, stop_event), daemon=True)
    input_thread.start()

    waiting_notice_printed = False

    try:
        while not stop_event.is_set():
            if shared["ser"] is None:
                ser, _ = open_and_sync_connection(fixed_port, shared)
                if ser is None:
                    if not waiting_notice_printed:
                        target_hint = fixed_port or "auto-detected Arduino port"
                        print(f"[{format_timestamp(datetime.datetime.now())}] Waiting for blinkfyr ({target_hint})...")
                        waiting_notice_printed = True
                    time.sleep(RECONNECT_POLL_SEC)
                    continue
                waiting_notice_printed = False

            now_pc = datetime.datetime.now()
            now_mono = time.monotonic()

            # 1. Check wall-clock boundary and send periodic 60s phase-sync nudges
            try:
                with shared["lock"]:
                    ser = shared["ser"]
                    if ser is not None:
                        interval_sec = shared["interval_sec"]
                        target = shared["target_boundary"]

                        if now_pc >= target:
                            ser.write(b"p")
                            ser.flush()
                            next_target = get_next_boundary(interval_sec, now_pc, min_lead_sec=1.0)
                            shared["target_boundary"] = next_target
                            ms_to_next = get_ms_until(next_target, now_pc)
                            send_sync_command(ser, ms_to_next, interval_sec * 1000)
                            shared["last_sync_mono"] = now_mono
                            print(
                                f"[{format_timestamp(now_pc)}] [MASTER PC CLOCK] --> "
                                f"TRIGGERED ({shared['profile']}:{shared['submode']}) | "
                                f"Next: {next_target.strftime('%H:%M:%S')}"
                            )
                        elif now_mono - shared["last_sync_mono"] >= SYNC_REFRESH_INTERVAL_SEC:
                            ms_to_next = get_ms_until(target, now_pc)
                            send_sync_command(ser, ms_to_next, interval_sec * 1000)
                            shared["last_sync_mono"] = now_mono
            except (serial.SerialException, OSError) as exc:
                print(f"[{format_timestamp(now_pc)}] [WARN] Serial disconnected ({exc}) — will auto-reconnect & resync.")
                close_connection(shared)
                time.sleep(RECONNECT_POLL_SEC)
                continue

            # 2. Read incoming serial telemetry from Arduino
            try:
                ser = shared["ser"]
                if ser is None:
                    continue
                line_bytes = ser.readline()
            except (serial.SerialException, OSError) as exc:
                print(f"[{format_timestamp(datetime.datetime.now())}] [WARN] Serial disconnected ({exc}) — will auto-reconnect & resync.")
                close_connection(shared)
                time.sleep(RECONNECT_POLL_SEC)
                continue

            if not line_bytes:
                continue

            line = line_bytes.decode("utf-8", errors="replace").strip()
            if not line:
                continue

            now_pc = datetime.datetime.now()
            pc_timestamp = format_timestamp(now_pc)

            if "STATE:" in line and "UPTIME_MS:" in line:
                parsed = parse_event_line(line)
                state = parsed.get("STATE", "UNKNOWN")
                profile = parsed.get("PROFILE", shared["profile"])
                mode_or_pattern = parsed.get("MODE", parsed.get("PATTERN", "N/A"))
                step = parsed.get("STEP", "0/0")
                uptime = parsed.get("UPTIME_MS", "0")
                reason = parsed.get("EVENT", "EVENT")

                # Update tracked schedule and resync when profile/submode or boot state changes
                with shared["lock"]:
                    prev_interval = shared["interval_sec"]
                    prev_profile = shared["profile"]
                    shared["profile"] = profile
                    if profile == "UV_DUTY":
                        shared["submode"] = mode_or_pattern if mode_or_pattern in ("3-MIN", "15-SEC") else "3-MIN"
                    else:
                        shared["submode"] = "30-MIN"

                    new_interval = get_interval_seconds(shared["profile"], shared["submode"])
                    shared["interval_sec"] = new_interval

                    schedule_changed = (new_interval != prev_interval) or (profile != prev_profile)
                    status_needs_sync = (reason == "STATUS_QUERY") and shared.get("needs_initial_sync", False)
                    should_resync = (reason != "PC_PHASE_SYNC") and (
                        schedule_changed or (reason in RESET_RESYNC_EVENTS) or status_needs_sync
                    )

                    if should_resync and shared["ser"] is not None:
                        lead_sec = get_mode_switch_lead_sec(new_interval) if reason in RESET_RESYNC_EVENTS else 0.1
                        new_target = get_next_boundary(new_interval, now_pc, min_lead_sec=lead_sec)
                        shared["target_boundary"] = new_target
                        ms_rem = get_ms_until(new_target, now_pc)
                        try:
                            send_sync_command(shared["ser"], ms_rem, new_interval * 1000)
                            shared["last_sync_mono"] = time.monotonic()
                            shared["needs_initial_sync"] = False
                            print(
                                f"[{pc_timestamp}] [PC SYNC] Locked {profile} ({shared['submode']}) "
                                f"-> next boundary {new_target.strftime('%H:%M:%S')} ({ms_rem / 1000.0:.1f}s)"
                            )
                        except (serial.SerialException, OSError):
                            pass

                state_colored = (
                    f"\033[1;32m{state:3s}\033[0m" if state.strip() == "ON" else f"\033[1;31m{state:3s}\033[0m"
                )
                try:
                    uptime_sec = f"{int(uptime) / 1000.0:8.3f}s"
                except ValueError:
                    uptime_sec = f"{uptime}ms"

                print(
                    f"[{pc_timestamp}] {profile:9s} | Out: {state_colored} | "
                    f"Mode: {mode_or_pattern:6s} | Step: {step:3s} | Uptime: {uptime_sec} | Event: {reason}"
                )

                csv_writer.writerow([
                    pc_timestamp,
                    state,
                    profile,
                    mode_or_pattern,
                    step,
                    uptime,
                    reason,
                    line,
                ])
                csv_file.flush()
            else:
                if line.startswith("[INFO]"):
                    print(f"[{pc_timestamp}] {line}")
                else:
                    print(f"[{pc_timestamp}] [INFO] {line}")

    except KeyboardInterrupt:
        print("\n\nStopping logger. All events saved to CSV.")
    finally:
        stop_event.set()
        close_connection(shared)
        csv_file.close()
        print("Serial port closed cleanly. Goodbye!\n")


if __name__ == "__main__":
    main()
