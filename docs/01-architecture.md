# Architecture (implemented)

UMDF 2 virtual null-modem cable: two root-enumerated device instances of the
same driver, each a normal Ports-class COM port, linked by user-mode named
pipes inside `WUDFHost.exe`.

```
QEMU (-chardev serial,path=COMx) ──► COMx  instance A  PairSide=0 (server)
                                          │
                     \\.\pipe\VirtualSerial2_<PairName>_data   (duplex byte, always)
                     \\.\pipe\VirtualSerial2_<PairName>_ctrl   (message, only when HW flow control on)
                                          │
ptx / terminal / serial_echo.exe ──► COMy  instance B  PairSide=1 (client)
```

## Defaults

* **115200 baud, 8N1, no flow control** (DTR/RTS asserted, no handshaking).
* RX ring buffer 16 KB; default DCB in INF matches (115200 8N1, no flow).
* Registry config (per instance, under `Device Parameters`):
  * `PairName` (REG_SZ, default `cable0`) — both instances must match.
  * `PairSide` (REG_DWORD, 0 = QEMU/echo/server end, 1 = test/client end).
  * `LinkRetryMs` (optional, default 200 ms).

## Files

| File | Role |
| --- | --- |
| `driver/driver.c` | `DriverEntry`, `EvtDeviceAdd` (unchanged flow) |
| `driver/device.c/.h` | Device defaults, `PortName` → COM symbolic link + `SERIALCOMM`, registry config, PnP `EvtDeviceReleaseHardware` stops the link, cleanup |
| `driver/queue.c/.h` | Queues, RX ring, locking, read/write, wait mask, full serial IOCTL set |
| `driver/link.c/.h` | Data + optional control named pipes, overlapped I/O, reconnect, control messages |
| `driver/ringbuffer.c/.h` | SPSC byte ring + `RingBufferReset` |
| `driver/serial.h` | Serial IOCTLs/structs/constants (UMDF-safe copies) |
| `driver/ComPort/virtualserial2um.inx` | INF: Class=Ports, UMDF 2.15, `PortSubClass=01`, pairing defaults, serialui + default DCB |
| `tests/serial_echo.c` | Background RX→TX loopback (QEMU end) |
| `tests/serial_ascii_test.c` | Sends ASCII 0x20..0x7E (95 bytes), verifies echo |
| `tests/link_test.c` | Standalone two-pipe link test (no driver install) |
| `scripts/build.ps1` | Portable build + stamp + Inf2Cat + self-signed sign |
| `scripts/install-pair.ps1` | UAC: trust cert, install 2 instances, pair, restart, write `build\pair.txt` |
| `scripts/configure-pair.ps1` | UAC for changes: list, PairName, Side0/Side1 COM, LinkRetryMs |
| `scripts/uninstall-pair.ps1` | UAC: remove devices, package, cert |
| `scripts/test-pair.ps1` | Runs echo + ASCII test using `build\pair.txt` |

## Link (two named pipes)

* **Data pipe** `..._data`: duplex byte mode, overlapped, 64 KB buffers,
  `FILE_FLAG_FIRST_PIPE_INSTANCE`, SDDL DACL `D:(A;;GA;;;WD)`. Side 0 creates
  and waits in `ConnectNamedPipe`; side 1 opens with `CreateFileW` retrying
  every `LinkRetryMs`. One data thread per side handles reads and reconnect;
  writes are serialized by a critical section with a 2 s timeout.
* **Control pipe** `..._ctrl`: duplex message mode, **only exists while
  hardware flow control is enabled** (`LinkSetFlowControl(TRUE)` when
  `SERIAL_HANDFLOW` has any RTS/CTS/DSR/DCD handshake bit). Disabling stops
  the control thread and closes the pipe; the data pipe is unaffected.
  `LINK_CTRL_MSG` carries baud/data bits/parity/stop bits/break/DTR/RTS.
* Modem status: flow control off → CTS/DSR/RLSD asserted while data link is
  connected. Flow control on → peer RTS → our CTS, peer DTR → our DSR+RLSD;
  `EV_CTS/EV_DSR/EV_RLSD` wait events on changes.

## Serial behavior

* TX and RX bytes are masked to the configured word length (7-bit → `& 0x7F`)
  on both ends, so 7E1 behaves like a UART data path; DCB settings
  (baud up to any ULONG incl. 2,000,000, data bits, parity, stop bits,
  chars, handflow flags, timeouts) round-trip through `GetCommState`.
* Immediate-return read mode (`ReadIntervalTimeout=MAXDWORD`, totals 0 — used
  by QEMU) completes immediately with buffered bytes (0 allowed).
* Implemented IOCTLs: baud, line control, chars, handflow, timeouts, queue
  size, comm status, modem status, properties, purge, wait mask/wait on mask,
  break on/off, immediate char, DTR/RTS, modem/fifo control, DTRRTS, stats,
  XON/XOFF, reset device. Unknown → `STATUS_INVALID_PARAMETER`.
* Reads/writes complete synchronously or stay pending in manual queues;
  request completion never happens under the queue lock. General serial
  timeouts (total/interval) are not enforced by the driver (see
  `05-limitations.md`).

## Install layout (what devcon actually creates)

`devcon install <inf> UMDF\VirtualSerial2um` creates root devices under
`HKLM\SYSTEM\CurrentControlSet\Enum\ROOT\PORTS\000N` with hardware ID
`UMDF\VirtualSerial2um`; the Ports class installer assigns `PortName`
(COMx). INF `.HW` `HKR` values (`PortName`, `PortSubClass`, `PairName`,
`PairSide`) live in `...\<instance>\Device Parameters` — the same key WDF
`PLUGPLAY_REGKEY_DEVICE` opens. Driver-key values (`ConfigDialog=serialui.dll`,
`EnumPropPages`, `EnumPropPages32`, default binary `DCB`) live under
`HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e978-...}\<nnnn>`.
