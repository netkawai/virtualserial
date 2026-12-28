# QEMU on Windows: attaching a host COM port (source notes)

Findings from QEMU master (`chardev/char-serial.c`, `chardev/char-win.c`,
`chardev/char.c`). These drive the driver requirements.

## Command line

* Legacy syntax: `-serial COM5` — `qemu_chr_parse_compat()` matches
  `strstart(filename, "COM")` → backend `serial`, `path = filename`
  (i.e. exactly the string after `-serial`).
* Explicit syntax: `-chardev serial,path=COM5,id=ser0 -serial chardev:ser0`
  (same backend; `path` is passed straight to `CreateFile`).
* The path is passed to `CreateFile(filename, ...)` unmodified. Win32 requires
  the `\\.\` prefix for COM10 and above (`\\.\COM10`); for COM1–COM9 `COM5` is
  fine. QEMU does not add the prefix.
* `-serial tcp:...` / `-chardev socket,...` is a different backend and is not
  used by the null-modem design (parked prototype only).

## What QEMU does when opening the host serial port (`win_chr_serial_init`)

1. `CreateFile(path, GENERIC_READ|GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
   FILE_FLAG_OVERLAPPED, 0)` — exclusive, overlapped.
2. `SetupComm(file, NRECVBUF, NSENDBUF)` → `IOCTL_SERIAL_SET_QUEUE_SIZE`.
3. `GetDefaultCommConfig(path, &comcfg, &size)` (return value **not** checked;
   `comcfg` is zeroed first, `DCBlength` set afterwards).
4. **`CommConfigDialog(path, NULL, &comcfg)`** — shows the standard Windows
   "COMx Properties" dialog (baud, data bits, parity, stop bits, flow control).
   Return value **not** checked. This is interactive: QEMU's main thread blocks
   until the user clicks OK/Cancel.
5. `SetCommState(file, &comcfg.dcb)` → `SET_BAUD_RATE`, `SET_LINE_CONTROL`,
   `SET_CHARS`, `SET_HANDFLOW` (and `SET_TIMEOUTS` depending on Win32
   internals). **If this fails, QEMU reports `Failed SetCommState` and exits.**
6. `SetCommMask(file, EV_ERR)` → `IOCTL_SERIAL_SET_WAIT_MASK`.
7. `SetCommTimeouts(file, cto)` with `ReadIntervalTimeout = MAXDWORD`, all
   other fields 0 → **"return immediately" read mode**.
8. `ClearCommError(file, &err, &comstat)`.
9. Registers a polling callback (`qemu_add_polling_cb`): every main-loop poll it
   calls `ClearCommError()` and, if `comstat.cbInQue > 0`, issues an overlapped
   `ReadFile` and forwards the bytes to the guest UART. Writes from the guest
   UART are overlapped `WriteFile` loops.

## Consequences for the virtual COM port driver

* **`IOCTL_SERIAL_GET_COMMSTATUS` is mandatory** (QEMU polls `ClearCommError`
  and relies on `AmountInInQueue` / `cbInQue`). Must report the real number of
  bytes waiting in the RX ring buffer.
* **Immediate-return read mode must work**: when
  `ReadIntervalTimeout == MAXDWORD` and the two total-timeout fields are 0,
  `ReadFile` must complete immediately with whatever bytes are buffered (0 is
  legal), not stay pending.
* `SET_QUEUE_SIZE`, `SET_WAIT_MASK`, `SET_BAUD_RATE`, `SET_LINE_CONTROL`,
  `SET_CHARS`, `SET_HANDFLOW`, `SET_TIMEOUTS` must all succeed with normal DCB
  values; `GET_BAUD_RATE`, `GET_LINE_CONTROL`, `GET_CHARS`, `GET_HANDFLOW` must
  return the same values (`SetCommState` may read back).
* **`GetDefaultCommConfig` / `CommConfigDialog` need the Ports class plumbing.**
  QEMU ignores their failures, but if both fail `comcfg.dcb` stays all zeros
  (BaudRate=0, ByteLength=0, …) and `SetCommState` will fail. Modern
  `msports.inf` registers a serial port with:
  * `PortSubClass = 1,01` (REG_BINARY)
  * `EnumPropPages32 = "MsPorts.dll,SerialPortPropPageProvider"` (driver key)
  * older serial INFs additionally set `HKR,,ConfigDialog,,serialui.dll` and a
    binary default `HKR,,DCB,3,<28-byte DCB>`.
  Add `PortSubClass=01` (and, to be verified, `ConfigDialog`/default `DCB`) to
  our INF's hardware/driver keys so the dialog works. **This must be verified
  on a real install** (see `04-testing.md`).
* **Line settings are not propagated by QEMU on Windows.** On POSIX,
  `char-serial.c` installs `chr_ioctl` handlers (`CHR_IOCTL_SERIAL_SET_PARAMS`,
  `GET/SET_TIOCM`, break) so guest `stty` changes reach the host TTY. On
  Windows `cc->chr_ioctl` is not set; the host COM port's DCB is whatever was
  chosen in QEMU's dialog and never changes when the guest changes its UART
  settings. Therefore, for a **7E1** test:
  * set the guest UART (`/dev/ttyS1`) to 7E1 (e.g. `stty -F /dev/ttyS1 115200
    cs7 parenb -parodd -crtscts`),
  * set the QEMU-side COM port to 7E1 in QEMU's dialog at startup,
  * set ptx's COM port to 7E1 via `[serial]` config / `--serial-info`.
* QEMU's host-serial path requires an interactive desktop (the dialog). It is
  not headless-friendly. If headless QEMU is needed, use the `tcp` chardev
  instead (not part of the null-modem pair design).

## Guest-side test hooks (mirrors ptx's Linux QEMU harness)

ptx's Linux harness (`scripts/vm/` in the ptx repo) uses QEMU with COM1 as the
guest console and COM2 as the UART under test:

* `scripts/vm/uart-framing.py`: logs in on COM1, sets `/dev/ttyS1` with `stty`
  for cases 9600/115200 × 8N1/7E1/7O1 × RTS/CTS on/off, reads back `stty -a`
  and round-trips a payload through a guest loopback on ttyS1.
* `scripts/vm/uart-echo.py`: runs a guest loopback on `/dev/ttyS1` so ptx
  (host side) can type and see echoed characters in the vterm screen
  (`tests/test_uart_echo.c`).

On Windows the same split applies, except the host end of COM2 is our virtual
COM port pair:

```
guest /dev/ttyS1 (serial8250, 7E1)  ──QEMU──  COM5 (QEMU host-serial chardev)
                                                    │  virtual null-modem cable
                                              COM6 (ptx --serial COM6, 7E1)
```

Note: guest-side QEMU emulation of `serial8250` rejects 2,000,000 baud (ptx's
Linux notes); 9600/115200 work in the guest. Host-side unit tests (PTY on Linux,
`serial_test.exe` / ptx `--serial-info` on Windows) cover 2 Mbps and other
rates without a guest.
