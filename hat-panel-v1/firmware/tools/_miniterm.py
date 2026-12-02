#!/usr/bin/env python3
"""
Serial monitor for the panel (ESP32-S3 behind a USB-UART bridge), same as
the driver's tools/_miniterm.py: quit with Ctrl-], menu with Ctrl-T.

  1. Opens the port with DTR=False and RTS=False *before* open(), so the
     auto-reset circuit does not latch the chip into download mode.
  2. Pulses RTS once after open() to reset the chip into run mode, so the
     log starts at boot (--no-reset attaches without a reset).
  3. --log FILE: everything received is also written to FILE (crash
     backtraces of a boot loop scroll away too fast to copy by hand).

Invoked through tools/monitor.sh - not meant to be called by hand.
"""
import argparse
import sys
import time

import serial
from serial.tools import miniterm
from serial.tools.miniterm import Miniterm, Transform, key_description


def main() -> int:
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("port")
    parser.add_argument("baud", nargs="?", type=int, default=115200)
    parser.add_argument("--no-reset", action="store_true")
    parser.add_argument("--log", default=None)
    args = parser.parse_args()

    filters = ["default"]
    log = None
    if args.log:
        log = open(args.log, "a", encoding="utf-8", errors="replace")

        class LogRx(Transform):
            def rx(self, text):
                log.write(text)
                log.flush()
                return text

        miniterm.TRANSFORMATIONS["logrx"] = LogRx
        filters.append("logrx")

    s = serial.Serial()
    s.port = args.port
    s.baudrate = args.baud
    s.timeout = 0
    s.dtr = False
    s.rts = False
    s.open()

    if not args.no_reset:
        s.dtr = False
        s.rts = True
        time.sleep(0.1)
        s.rts = False

    term = Miniterm(s, echo=False, eol="lf", filters=filters)
    term.exit_character = chr(0x1D)   # Ctrl-]
    term.menu_character = chr(0x14)   # Ctrl-T
    term.raw = False                  # keep the "lf" EOL filter (no staircase)
    term.set_rx_encoding("utf-8")
    term.set_tx_encoding("utf-8")

    sys.stderr.write(f"--- {args.port}  {args.baud},N,8,1\n")
    sys.stderr.write(f"--- exit: {key_description(term.exit_character)}\n")
    if args.log:
        sys.stderr.write(f"--- log: {args.log}\n")
    sys.stderr.flush()

    term.start()
    try:
        term.join(True)
    except KeyboardInterrupt:
        pass
    except serial.SerialException as e:
        sys.stderr.write(f"\n--- serial port lost: {e}\n")
    finally:
        try:
            term.close()
        except Exception:
            pass
        if log:
            log.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
