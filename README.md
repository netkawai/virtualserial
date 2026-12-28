# VirtualSerial2 → UMDF 2 virtual null-modem cable

Primary purpose: a **test fixture for ptx's serial backend on Windows**.
On Linux, ptx validates framing (7E1/7O1/8N1), baud rates (up to 2 Mbps) and
RTS/CTS with a PTY pair (`tests/test_serial.c`) and a QEMU guest `serial8250`
`/dev/ttyS1` driven by `stty` (`scripts/vm/uart-framing.py`, `uart-echo.py`).
A Linux PTY normalises data bits/parity to 8N1, so those tests need a device
that keeps real settings. On Windows, ptx's serial backend is currently stubbed
(`ms-windows/src/serial_win32.c`); this driver provides the **virtual yet real
COM port** needed to implement and test it (DCB round-trip, 7E1, 2 Mbps,
RTS/CTS flags).

Microsoft's MIT-licensed **VirtualSerial2** UMDF 2 sample is extended into a
**virtual null-modem cable driver** that creates a *pair* of COM ports:

```
QEMU  --serial COM5  ──►  COM5  (driver instance, PairSide=0)
                               │
                     data pipe (duplex, always present)
                               │
ptx / terminal software ──► COM6  (driver instance, PairSide=1)

optional control pipe (message mode, created ONLY when HW flow control
is enabled via SET_HANDFLOW): DTR/RTS/break/baud/line format state
```

* Default port settings: **115200 baud, 8N1, no flow control** (DTR/RTS
  asserted, no handshaking).
* QEMU attaches to one port with its Windows host-serial chardev
  (`-chardev serial,path=COM5,id=ser0 -serial chardev:ser0`, or `-serial COM5`).
* ptx (`--serial COM6`, `[serial] data-bits=7, parity=even, stop-bits=1, ...`)
  or terminal software opens the other port.
* Two internal named pipes per pair:
  * `\\.\pipe\VirtualSerial2_<PairName>_data` — duplex byte stream (always).
  * `\\.\pipe\VirtualSerial2_<PairName>_ctrl` — duplex message-mode control
    records, created/opened **only when hardware flow control is enabled**
    (RTS/CTS/DSR/DCD handshake bits in `SERIAL_HANDFLOW`). It cross-wires
    peer DTR → DSR/DCD and peer RTS → CTS like a null-modem cable.
* The driver stays **UMDF 2** (UMDF 2.15, built into Windows 10 1809+ / Windows 11).
  No kernel-mode code. Limitations: [docs/05-limitations.md](docs/05-limitations.md).

## Scripts (run from repo root)

| Script | Admin? | Purpose |
| --- | --- | --- |
| `scripts\build.ps1` | no | Build driver + test tools with the portable toolchain; stamp INF, `Inf2Cat`, create/reuse self-signed cert, sign catalog + DLL |
| `scripts\install-pair.ps1` | **UAC popup** | Trust cert, `devcon install` twice, set `PairName`/`PairSide`, restart, print COM mapping → `build\pair.txt` |
| `scripts\uninstall-pair.ps1` | **UAC popup** | Remove both devices, driver package, cert |
| `scripts\configure-pair.ps1` | **UAC popup** for changes | `-List`; change `-PairName`, `-Side0Com`, `-Side1Com`, `-LinkRetryMs` |
| `scripts\test-pair.ps1` | no | Start `serial_echo.exe` on Side 0 in background, run `serial_ascii_test.exe` on Side 1, compare |

## Test tools (`build\tools`)

* `serial_echo.exe <COMx> [--baud N] [--data 5..8] [--parity N|O|E|M|S] [--stop 1|1.5|2] [--flow none|rtscts] [--seconds N] [--quiet]`
  — background loopback (RX→TX), like the QEMU end.
* `serial_ascii_test.exe <COMx> ... [--repeat N] [--timeout MS]`
  — sends ASCII `0x20..0x7E` (95 bytes), reads back and verifies exact match.
* `link_test.exe` — standalone test of the two-pipe link (both ends in one
  process; data both ways, 100 KB transfer, control pipe on/off). No driver
  install needed.

Example (after install; COM names from `build\pair.txt`):

```powershell
powershell -ExecutionPolicy Bypass -File scripts\test-pair.ps1
powershell -ExecutionPolicy Bypass -File scripts\test-pair.ps1 -Data 7 -Parity E -Stop 1 -Baud 115200
```

## Current status

| Area | Status |
| --- | --- |
| Portable toolchain (MSVC 14.44 + SDK 26100 + WDK 26100) | **Done**, no admin — `docs/00-environment.md` |
| Driver code (pairing, two-pipe link, serial IOCTLs, 7E1 masking, modem lines) | **Implemented**, builds and signs |
| `link_test.exe` (data + dynamic control pipe) | **PASS** |
| Install via UAC (`install-pair.ps1`) | **Done** — COM3 (Side 0) ↔ COM4 (Side 1), pair `cable0` |
| `test-pair.ps1` matrix: 8N1/7E1/7O1, 9600–2 Mbps, RTS/CTS | **PASS** (3× MATCH each) |
| `.NET SerialPort` 7E1 + 7-bit masking (0xFF→0x7F) | **PASS** |
| QEMU guest 7E1 test | not run yet (QEMU not installed); see `docs/04-testing.md` |

## Documentation

| Document | Contents |
| --- | --- |
| [docs/00-environment.md](docs/00-environment.md) | Machine, no-admin portable toolchain, build/package/sign recipe |
| [docs/01-architecture.md](docs/01-architecture.md) | Implemented architecture, files, link design, install layout |
| [docs/03-qemu-serial-notes.md](docs/03-qemu-serial-notes.md) | QEMU Windows host-serial behavior (from source) |
| [docs/04-testing.md](docs/04-testing.md) | Test plans with/without QEMU, ptx 7E1 matrix |
| [docs/05-limitations.md](docs/05-limitations.md) | UMDF 2 and virtual-cable limitations |
| [docs/06-project-state.md](docs/06-project-state.md) | Working memory: paths, verified facts, decisions, next steps |
| [docs/07-usage.md](docs/07-usage.md) | **How to use and check the pair**: which COM is server/client, tests, ptx/QEMU/terminal usage, diagnostics, config changes |

## Repository layout

```
driver/     adapted UMDF 2 driver (based on Microsoft VirtualSerial2, MIT)
tests/      serial_echo, serial_ascii_test, link_test
scripts/    build / install / uninstall / configure / test
docs/       environment, architecture, QEMU notes, testing, limitations, state
```

## License

MIT-0 (MIT No Attribution) — see [LICENSE](LICENSE).

`driver/` is derived from Microsoft's VirtualSerial2 sample (MIT License) and retains the original copyright headers in those source files.
