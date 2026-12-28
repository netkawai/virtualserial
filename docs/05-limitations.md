# Limitations

This project stays **UMDF 2** (user-mode, UMDF 2.15). The limitations below are
consequences of that choice plus the nature of a virtual serial cable. They are
documented up front so tests are designed around them.

## UMDF 2 / WDF limitations

1. **No bus enumeration / no PDO creation from one UMDF device.**
   UMDF 2.15 headers have no `WdfPdoInitAllocate` / `WdfChildListCreate` function
   table entries, so one UMDF device cannot enumerate two child COM ports.
   Result: the pair is **two root-enumerated device instances** of the same
   driver (`UMDF\VirtualSerial2um\0000`, `...\0001`), paired by registry
   (`PairName` + `PairSide`) and linked by user-mode IPC. Device Manager shows
   two devices; install/uninstall must handle both. (com0com solves this in
   kernel mode with a bus driver; not possible in UMDF 2.)
2. **No inter-device communication facility in WDF.**
   The two instances may live in different `WUDFHost.exe` processes. The link is
   implemented in user mode (duplex named pipe or shared memory + events) with
   an explicit permissive DACL. There is no automatic pairing/discovery; the
   install script writes the pairing values. A misconfigured pair simply never
   connects.
3. **No hardware UART emulation (no I/O ports, IRQ, DMA, register interface).**
   Only the Windows serial driver contract (Win32 comm API / `IOCTL_SERIAL_*`)
   is emulated. Applications that access UART registers directly (legacy/DOS
   tools, `inpout32`, some flashing utilities) cannot work. The serial test
   path (`GetCommState`/`SetCommState`, `ReadFile`/`WriteFile`, `.NET
   SerialPort`, pyserial, PuTTY, ptx) works.
4. **No real line timing or parity bits.**
   * Defaults: 115200 baud, 8N1, no flow control. Baud rate is stored and
     reported but not timed; bytes move at memory speed.
   * 7E1/7O1/8N1 etc. are stored/reported and data is masked to the configured
     word length (7-bit → `& 0x7F`) on TX and RX, but no parity bit is
     generated or checked on the virtual link, so no `SERIAL_ERROR_PARITY` /
     framing errors / `EV_ERR` are produced. Break (`SET_BREAK_ON/OFF`) only
     sets the LCR break bit and is reported to the peer over the control pipe.
   * Flow-control flags (`fRtsControl=HANDSHAKE`, `fOutxCtsFlow`, XON/XOFF) are
     stored and reported (`GetCommState` round-trips them), but there is no
     actual RTS/CTS throttling or XON/XOFF processing.
   * The two ends' formats are independent; a mismatch (e.g. 7E1 vs 8N1) is not
     flagged as an error, unlike real hardware.
   * Closer emulation (exchange line state/parity over the internal link and
     report parity errors; cross-wire DTR/RTS to DSR/DCD/CTS) is possible as a
     later enhancement but not planned for the first version.
5. **Driver-side serial timeouts are not enforced (except immediate-return).**
   Read requests stay pending until data arrives or the application cancels
   them. The "return immediately" mode (`ReadIntervalTimeout=MAXDWORD`, totals
   0 — used by QEMU and useful for polling) is implemented directly in
   `EvtIoRead`. General `ReadTotalTimeout*`/`ReadIntervalTimeout` semantics
   would need a driver timer plus per-request timestamps/cancellation tracking
   and are deferred. Applications using overlapped I/O with their own timeout +
   `CancelIo` (QEMU, .NET `SerialPort`, pyserial) are unaffected; a synchronous
   `ReadFile` relying on driver timeouts would block. Write timeouts are
   likewise not enforced (link send uses a short internal timeout).
6. **UMDF host-process constraints.**
   The driver runs in `WUDFHost.exe` (session 0, no UI, restricted account).
   * A driver crash takes down the host process and the device is restarted by
     PnP (no bugcheck) — but state is lost.
   * Long-blocking callbacks can trip UMDF's host timeout; `EvtIoWrite` must not
     block indefinitely (link send has a 2 s timeout).
   * Raw Win32 threads (`CreateThread`) are not tracked by WDF; the link RX
     thread must be joined in `EvtDeviceReleaseHardware`/cleanup before queues
     and the device are destroyed, and must not touch WDF objects after that.
   * WDF callbacks are serialized per device (`WdfSynchronizationScopeDevice`),
     but the RX thread is outside WDF — explicit locking is still required.
7. **Ports class / COM naming.**
   `PortName` is assigned by the Ports class installer; the INF cannot pin
   COM5/COM6 per instance. Changing a COM number requires Device Manager /
   registry + device restart. The driver fails to start if `PortName` is absent
   (sample behavior).
8. **Installation and signing.**
   * Installing any driver needs an administrator; creating root device nodes
     and trusting a self-signed certificate (`LocalMachine\Root` +
     `LocalMachine\TrustedPublisher`) needs elevation. (UMDF is user-mode, so
     **no test-signing mode / F8 reboot** is needed, and Secure Boot does not
     block it, but the catalog must be validly signed and trusted.)
   * UMDF 2.15 requires Windows 10 1809+ / Windows 11; no Windows 7/8 support
     (that would need UMDF 1.x/coinstallers).
   * The catalog (`WUDF.cat`) must cover the DLL + INF; both are signed with
     the local cert in the build script.
9. **Portable toolchain has no MSBuild/Visual Studio.**
   * No `.vcxproj`/`.sln` build, no SDV/CodeQL, no WDK WPP tracing. The build
     script calls `cl`/`rc`/`link`/`stampinf`/`Inf2Cat`/`signtool` directly.
   * Traces use `DbgPrintEx` (visible with a debugger/WDK trace tool); no
     WPP/ETW instrumentation in the first version.
   * If a full VS 2022 + WDK 26100.6584 install is later available, the
     original `VirtualSerial2um.vcxproj` can be used.

## Virtual cable / test-environment limitations

10. **Internal link is two user-mode named pipes** between the two WUDFHost
    instances (`\\.\pipe\VirtualSerial2_<PairName>_data` always;
    `..._ctrl` only while hardware flow control is enabled). They are not
    Windows COM ports and are not visible to users or QEMU; only the two COM
    ports are. If the peer is restarted, the pipe connection is re-established
    automatically.
11. **Modem lines.** With hardware flow control off (default), no control pipe
    exists and CTS/DSR/RLSD are reported asserted while the peer data link is
    connected (0 when disconnected). With hardware flow control enabled (any
    RTS/CTS/DSR/DCD handshake bit in `SERIAL_HANDFLOW`), the control pipe
    cross-wires the null-modem lines: peer RTS → our CTS, peer DTR → our
    DSR + RLSD, and `EV_CTS`/`EV_DSR`/`EV_RLSD` wait events are generated on
    changes. DTR/RTS are also tracked locally
    (`SET_DTR/CLR_DTR/SET_RTS/CLR_RTS`, `GET_DTRRTS`). There is still no actual
    byte throttling on CTS/DSR; the flags/lines are reported faithfully.
12. **Data loss under back-pressure.** The RX ring buffer is lossy when full
    (like the sample's `RingBufferWrite`); dropped bytes increment
    `BufferOverrunErrorCount`. A disconnected peer drops writes (policy to be
    finalized: drop + success vs. error).
13. **QEMU on Windows host-serial quirks** (see `03-qemu-serial-notes.md`):
    * `CommConfigDialog` is a modal GUI shown at QEMU startup; not headless.
    * Guest `stty`/line-setting changes are **not** propagated to the host COM
      port (unlike Linux `chr_ioctl`); the DCB chosen in QEMU's dialog is fixed
      for the run, so both ends must be set to the same format for a 7E1 test.
    * `GetDefaultCommConfig`/`CommConfigDialog` rely on the Ports class
      serial UI (`serialui.dll`, `PortSubClass=01`, possibly `ConfigDialog` +
      default `DCB` values). This must be verified on install; if the dialog
      does not appear, QEMU passes a zeroed DCB and `SetCommState` fails.
    * COM10+ needs the `\\.\COM10` path; QEMU does not add the prefix.
    * Guest `serial8250` rejects 2 Mbps, so 2 Mbps is host-side only.
14. **This machine cannot run the full test**: the current user is not an
    administrator (no driver install), and hardware virtualization is disabled
    (QEMU would run under TCG only, very slow). Building, packaging, signing
    and user-mode unit tests of the link module can run here; device tests
    need an elevated session (and a guest image for the QEMU test).
