# Testing the virtual null-modem COM ports

Primary purpose: **test ptx's serial backend on Windows** the same way ptx's
Linux tests validate framing and speeds with a virtual-but-real serial device:

* Linux host tests: PTY pair + termios (`ptx/tests/test_serial.c`) — baud,
  CRTSCTS, stop bits; PTYs normalise data bits/parity to 8N1.
* Linux guest tests: QEMU guest `serial8250` `/dev/ttyS1` via `stty`
  (`ptx/scripts/vm/uart-framing.py`) — real 7E1/7O1/8N1 framing read-back and
  round-trip; `uart-echo.py` + `tests/test_uart_echo.c` — typed text reaches the
  ptx screen.
* Windows equivalent (this project): two real COM ports wired by the driver —
  **one end for QEMU (or the loopback peer), one end for ptx** — so
  `GetCommState`/`SetCommState` DCB settings (7E1, 2 Mbps, RTS/CTS flags) are
  genuinely stored and reported by a Windows serial driver instead of being
  normalised away by a PTY.

ptx on Windows currently stubs serial out (`ms-windows/src/serial_win32.c`,
`PTX_HAVE_SERIAL=0`); the driver is the fixture needed to implement and
validate that Win32 `DCB` backend.

## Prerequisites (one-time)

1. `powershell -ExecutionPolicy Bypass -File scripts\build.ps1` (no admin):
   builds `build\package\{VirtualSerial2um.dll, virtualserial2um.inf, wudf.cat}`
   (signed) and `build\tools\{serial_echo, serial_ascii_test, link_test}.exe`.
2. `powershell -ExecutionPolicy Bypass -File scripts\install-pair.ps1`:
   pops up **UAC** (enter the admin password); trusts the cert, installs two
   `UMDF\VirtualSerial2um` instances, sets `PairName=cable0` / `PairSide` 0/1,
   restarts them, writes the COM mapping to `build\pair.txt`, e.g.:
   ```
   Side0Instance=UMDF\VirtualSerial2um\0000
   Side0Com=COM5          (QEMU / loopback-echo end)
   Side1Instance=UMDF\VirtualSerial2um\0001
   Side1Com=COM6          (ptx / test end)
   ```
3. Verify: `[System.IO.Ports.SerialPort]::GetPortNames()`, or
   `scripts\configure-pair.ps1 -List`.

Default port settings are **115200 baud, 8N1, no flow control**.

## Test A — without QEMU: loopback peer + ASCII send/verify

The two test programs (both default to 115200 8N1, no flow):

* `build\tools\serial_echo.exe <COMx> [--baud N] [--data 5..8] [--parity N|O|E|M|S] [--stop 1|1.5|2] [--flow none|rtscts] [--seconds N] [--quiet]`
  — background loopback: reads RX and writes it back to TX, like the QEMU end.
* `build\tools\serial_ascii_test.exe <COMx> ... [--repeat N] [--timeout MS]`
  — sends ASCII `0x20..0x7E` (95 bytes), reads the echoed bytes back and
  checks they match exactly; prints the DCB read-back first.

One command:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\test-pair.ps1
# 7E1:
powershell -ExecutionPolicy Bypass -File scripts\test-pair.ps1 -Data 7 -Parity E -Stop 1 -Baud 115200
# RTS/CTS flow control:
powershell -ExecutionPolicy Bypass -File scripts\test-pair.ps1 -Flow rtscts
```

Or manually (two terminals):

```powershell
build\tools\serial_echo.exe COM5 --seconds 30 --quiet
build\tools\serial_ascii_test.exe COM6 --repeat 3
```

Expected output of `serial_ascii_test.exe`:
```
\\.\COM6: baud=115200 data=8 parity=N stop=1 flow=none
repeat 1/3: sent 95 bytes 0x20..0x7E, received 95 bytes: MATCH
...
```
and `PAIR_TEST_PASS` from `test-pair.ps1`.

Additional checks to run with the same tools / `link_test.exe`:
* `build\tools\link_test.exe` — standalone two-pipe link test (no driver
  install needed): data both ways, 100 KB transfer, control pipe enabled only
  when flow control is turned on.
* DCB matrix: `--baud` 9600/115200/230400/921600/1000000/2000000; formats
  8N1, 7E1, 7O1, 7N1, 5/6-bit, 1.5/2 stop; `--flow rtscts` (round-trips
  `fOutxCtsFlow` + `fRtsControl=HANDSHAKE` ↔ `SERIAL_CTS_HANDSHAKE |
  SERIAL_RTS_HANDSHAKE`).
* 7-bit masking: in 7E1, sending `0xFF` should arrive as `0x7F` (the echo
  program masks on TX and the receiver masks on RX).
* Flow-control channel: with `--flow rtscts` on both ends the control pipe
  connects; `GetCommModemStatus` reflects peer DTR/RTS (DSR/RLCD from DTR,
  CTS from RTS). With flow control off (default) no control pipe exists and
  CTS/DSR/RLSD are asserted while the data link is connected.

## Test B — with QEMU: guest serial8250 ↔ COM5 ↔ cable ↔ COM6 ↔ ptx

1. Start QEMU with COM2 (guest `/dev/ttyS1`) attached to the host COM port of
   the QEMU end:
   ```powershell
   qemu-system-x86_64.exe `
     -chardev serial,path=COM5,id=ser0 -serial chardev:ser0 `
     ... guest config (COM1 console on its own chardev) ...
   ```
   (legacy `-serial COM5` also works; COM10+ needs `\\.\COM10`).
   QEMU shows the **COM5 Properties dialog**: choose the line format/speed to
   test (e.g. 115200, 7 data bits, even parity, 1 stop bit). QEMU does not
   propagate later guest `stty` changes to the host COM port, so this dialog
   choice is the host-side DCB.
2. In the guest configure `/dev/ttyS1` to the same framing:
   ```sh
   stty -F /dev/ttyS1 115200 cs7 parenb -parodd -crtscts
   stty -F /dev/ttyS1 -a        # verify cs7 parenb -parodd
   ```
   and run the guest loopback (equivalent of ptx `scripts/vm/uart-echo.py`).
3. On the host open **COM6** with ptx (once its Windows serial backend exists):
   ```ini
   [serial]
   path = COM6
   baud = 115200
   data-bits = 7
   parity = even
   stop-bits = 1
   hardware-flow = none
   ```
   ```powershell
   ptx --serial COM6 --config .\7e1.ini
   ptx --serial-info COM6 --config .\7e1.ini   # must report 7 / even / 1 / 115200
   ```
   Type text: COM6 → driver → COM5 → QEMU → guest ttyS1 loopback → back to the
   ptx screen (mirrors `tests/test_uart_echo.c`).
4. Framing matrix (mirrors `scripts/vm/uart-framing.py`):
   9600 and 115200 × {8N1, 7E1, 7O1} × {no flow, RTS/CTS}. Guest `stty`
   read-back proves the guest serial8250 keeps the framing; the Windows side
   proves `GetCommState`/`--serial-info` keeps it on the COM port; data bytes
   round-trip end to end.
5. 2,000,000 baud: the QEMU guest `serial8250` rejects 2 Mbps (per ptx notes),
   so cover 2 Mbps on the host side only (Test A / `--serial-info`).

## Test C — configuration changes

```powershell
scripts\configure-pair.ps1 -List
scripts\configure-pair.ps1 -PairName cable1
scripts\configure-pair.ps1 -Side0Com COM7 -Side1Com COM8   # swap/reassign ends
scripts\configure-pair.ps1 -LinkRetryMs 500
```
Changes pop UAC (registry + device restart) and rewrite `build\pair.txt`.

## Uninstall

```powershell
powershell -ExecutionPolicy Bypass -File scripts\uninstall-pair.ps1
```
(pops UAC; removes both devices, driver package best-effort, and the cert from
LocalMachine Root/TrustedPublisher).

## Admin-free status

| Check | Status |
| --- | --- |
| Compile driver with portable MSVC/SDK/WDK | verified |
| Stamp INF / Inf2Cat / self-signed sign | verified |
| `link_test.exe` (data + dynamic control pipe) | verified PASS |
| Install two paired devices + trust cert | via `install-pair.ps1` UAC |
| COMx 7E1 DCB round-trip + ASCII echo | via `test-pair.ps1` |
| QEMU host-serial dialog / guest 7E1 test | requires QEMU + guest image |
