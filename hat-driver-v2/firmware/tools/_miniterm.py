#!/usr/bin/env python3
"""
Serial monitor for ESP32-P4 boards using native USB-Serial-JTAG.

Equivalent to `pyserial-miniterm` but:
  1. Opens the port with DTR=False and RTS=False *before* the actual
     open() call. The CLI tool sets them only after open(), which
     momentarily asserts both lines and latches the chip's IO0 strap
     to download mode if it happens to be in ROM bootloader at the
     time (i.e. immediately after a flash).
  2. By default, pulses RTS after open() to reset the chip into run
     mode. macOS IOKit briefly toggles DTR during the open() syscall
     before pyserial can apply our settings, so the chip can land in
     download mode anyway. A clean post-open reset (with DTR=False =
     IO0 high = run strap) recovers from that. The reset goes through
     the USB-Serial-JTAG peripheral's internal reset path, which keeps
     USB enumerated — unlike the physical EN button.

Pass --no-reset to skip the post-open reset (useful for attaching to
a running chip without disturbing it).

Invoked indirectly through tools/monitor.sh — not meant to be called
by hand.
"""
import argparse
import sys
import time

import serial
from serial.tools.miniterm import Miniterm, key_description


def main() -> int:
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("port")
    parser.add_argument("baud", nargs="?", type=int, default=115200)
    parser.add_argument("--no-reset", action="store_true",
                        help="don't pulse RTS after open()")
    args = parser.parse_args()

    s = serial.Serial()
    s.port = args.port
    s.baudrate = args.baud
    s.timeout = 0
    s.dtr = False
    s.rts = False
    s.open()

    if not args.no_reset:
        # Reset chip into run mode: DTR=False keeps IO0 high (run strap),
        # pulse RTS low->high->low to reset. Done at the pyserial level
        # (TIOCMSET) so USB-Serial-JTAG peripheral stays enumerated.
        s.dtr = False
        s.rts = True
        time.sleep(0.1)
        s.rts = False

    term = Miniterm(s, echo=False, eol="lf", filters=["default"])
    term.exit_character = chr(0x1D)   # Ctrl-]
    term.menu_character = chr(0x14)   # Ctrl-T
    # Not raw: with raw output the "lf" EOL filter is bypassed, ESP-IDF's
    # bare "\n" line ends reach the terminal untranslated and lines
    # staircase across the screen. Ctrl-C is still sent to the chip; quit
    # with Ctrl-] (printed at start).
    term.raw = False
    term.set_rx_encoding("utf-8")
    term.set_tx_encoding("utf-8")

    sys.stderr.write(f"--- {args.port}  {args.baud},N,8,1\n")
    sys.stderr.write(f"--- exit: {key_description(term.exit_character)}\n")
    sys.stderr.flush()

    term.start()
    try:
        term.join(True)
    except KeyboardInterrupt:
        pass
    except serial.SerialException as e:
        sys.stderr.write(f"\n--- serial port lost: {e}\n")
        sys.stderr.write("--- (chip may have rebooted or USB re-enumerated)\n")
    finally:
        try:
            term.close()
        except Exception:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
