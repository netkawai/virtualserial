# Project state / working memory

Updated: 2026-12-28 (later). Persistent context for future sessions.

## Purpose

UMDF 2 **virtual null-modem cable driver** creating a **pair of COM ports**,
used as a **test fixture for ptx's serial backend on Windows**:

* one port for QEMU (`-chardev serial,path=COMx,id=ser0 -serial chardev:ser0`
  or `-serial COMx`) or a loopback peer,
* the other port for ptx / terminal software,
* goal: test **7E1** (and 7O1/8N1, baud rates up to 2 Mbps, RTS/CTS flags)
  against a virtual yet real COM port, analogous to ptx's Linux tests
  (`ptx/tests/test_serial.c`, `ptx/scripts/vm/uart-framing.py`,
  `uart-echo.py`). ptx on Windows currently stubs serial out
  (`ptx/ms-windows/src/serial_win32.c`, `PTX_HAVE_SERIAL=0`).

## Environment / toolchain (verified)

* Windows 11 Home build 26300, user `kawai` **not admin**; admin account
  `julie` (password known to user, UAC prompts work); no Hyper-V/WHPX.
* Portable toolchain `C:\Users\kawai\tools\BuildTools`:
  MSVC 14.44.35207 + `Windows Kits\10` assembled from NuGet
  (WDK 10.0.26100.6584, SDK 10.0.26100.6584); `devcmd.bat` fixed
  (`WindowsSDKVersion=10.0.26100.0`).
* Build flags: `WIN32_LEAN_AND_MEAN=1` (required), `UMDF_VERSION_MAJOR=2`,
  `UMDF_VERSION_MINOR=15`, `UMDF_USING_NTSTATUS`, `_UNICODE`, `UNICODE`,
  `_WIN32_WINNT=0x0A00`, `WINVER=0x0A00`, `WINNT=1`, `NTDDI_VERSION=0xA00000C`;
  libs `WdfDriverStubUm.lib ntdll.lib mincore.lib advapi32.lib`.
* `stampinf -a amd64 -u 2.15.0`, `Inf2Cat /os:10_X64,10_GE_X64`, self-signed
  cert `CN=VirtualSerial2 Dev Signing` (CurrentUser\My, thumbprint
  `BC6EC7A9076EF8E9CBC12F9630BA787DC849E5FB`), `signtool /fd sha256 /sha1`.

## Implemented

Driver (`driver/`):
* Defaults: **115200 8N1, no flow control** (DTR/RTS asserted,
  `ControlHandShake=SERIAL_DTR_CONTROL`, `FlowReplace=SERIAL_RTS_CONTROL`).
* `link.c/h`: two named pipes — data (`VirtualSerial2_<Pair>_data`, byte mode,
  always) + control (`_ctrl`, message mode, **only while HW flow control is
  enabled** via `LinkSetFlowControl`). Side 0 server, side 1 client,
  overlapped I/O, reconnect, SDDL DACL `D:(A;;GA;;;WD)`.
  `LINK_CTRL_MSG` = baud/data/parity/stop/break/DTR/RTS.
* `queue.c`: RX ring 16 KB, WDFWAITLOCK, lost-wakeup-safe read forwarding,
  word-length masking TX/RX, immediate-return read mode (QEMU), all serial
  IOCTLs (comm status, modem status, properties, purge, wait mask/events,
  chars, handflow, timeouts, stats, break, immediate char, DTR/RTS, reset),
  modem status from peer state when flow control on (RTS→CTS, DTR→DSR+RLSD),
  or asserted-while-connected when flow control off; EV_CTS/DSR/RLSD events.
* `device.c`: defaults, PnP `EvtDeviceReleaseHardware` (stops link),
  registry config `PairName`/`PairSide`/`LinkRetryMs` from
  `PLUGPLAY_REGKEY_DEVICE` (maps to `...\<instance>\Device Parameters`).
* INF: `PortSubClass=01`, `PairName="cable0"`, `PairSide=0` (Device Parameters),
  `ConfigDialog=serialui.dll`, `EnumPropPages`, `EnumPropPages32`, default
  binary `DCB` (115200 8N1 no flow), updated strings.
* Build: `scripts/build.ps1` → `build\package\{VirtualSerial2um.dll,
  virtualserial2um.inf, wudf.cat}` (signed) + `build\tools\{serial_echo,
  serial_ascii_test, link_test}.exe`.

Tests:
* `build\tools\link_test.exe` — PASS (data both ways, 100 KB, control pipe
  enable/disable).
* `serial_echo.exe` — background RX→TX loopback (QEMU end).
* `serial_ascii_test.exe` — sends ASCII 0x20..0x7E (95 bytes), verifies echo.

Scripts:
* `scripts\install-pair.ps1` (UAC self-elevate): trust cert, devcon install
  twice, set PairName/PairSide in `Device Parameters`, restart, write
  `build\pair.txt`.
* `scripts\uninstall-pair.ps1` (UAC): remove devices + driver package + cert.
* `scripts\configure-pair.ps1` (UAC for changes): `-List`, `-PairName`,
  `-Side0Com`, `-Side1Com`, `-LinkRetryMs`.
* `scripts\test-pair.ps1`: runs serial_echo on Side 0 + serial_ascii_test on
  Side 1.

## IMPORTANT findings from first install

* `devcon install <inf> UMDF\VirtualSerial2um` creates instances under
  **`ROOT\PORTS\000N`** (hardware ID `UMDF\VirtualSerial2um`, COM names
  assigned by Ports class installer), NOT under `Enum\UMDF\...`.
  `HKLM:\SYSTEM\CurrentControlSet\Enum\ROOT\PORTS` is the real path.
* INF `.HW` `HKR` AddReg values (PortName, PortSubClass, PairName, PairSide)
  land in `...\<instance>\Device Parameters` — same key WDF
  `PLUGPLAY_REGKEY_DEVICE` opens. Driver config reads work.
* Driver-key values (`ConfigDialog`, `EnumPropPages`, `EnumPropPages32`,
  `DCB`) land in `HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e978-...}\<nnnn>`.
* First install bug created 4 devices (COM3–COM6) because the script looked
  under the wrong registry path and retried 4×. Fixed script discovers by
  hardware ID and trims extras to 2.

## Current state at time of writing (installed and verified)

* Installed via UAC (`install-pair.ps1`, elevated as `JULIE-PC\julie`):
  two devices `ROOT\PORTS\0000` = **COM3** (Side 0, QEMU/echo end) and
  `ROOT\PORTS\0001` = **COM4** (Side 1, test end); pair `cable0`.
  Mapping in `build\pair.txt`. Extra devices trimmed successfully.
* Verified PASS with `scripts\test-pair.ps1` (echo on COM3 + ASCII
  0x20..0x7E send/verify on COM4, 3 repeats each):
  * 115200 8N1 no flow (default)
  * 7E1 115200, 7E1 9600, 7O1 115200
  * 8N1 2,000,000 baud
  * 8N1 115200 RTS/CTS, 7E1 115200 RTS/CTS (control pipe dynamic on/off)
* `.NET SerialPort` test (7E1 both ports, 95 ASCII + 0xFF): PASS; 0xFF sent
  in 7-bit mode arrived as 0x7F (word-length masking works).
* `configure-pair.ps1 -List` works without admin (shows COM3/COM4, pair,
  sides).
* `GetDefaultCommConfig("COM3")` returns ok=True with a valid DCB
  (9600 8N1 no flow, flags 0x1010) — QEMU's `CommConfigDialog` prerequisite
  works (serialui plumbing OK); user picks 115200/7E1 in QEMU's dialog.
* `build\tools\link_test.exe` PASS (data both ways, 100 KB, control pipe
  enable/disable).
* Fixed `QueueHwFlowEnabled` mask bug (SERIAL_RTS_CONTROL 0x40 was mistaken
  for handshake); driver version bumped to **1.0.0.1**, `install-pair.ps1` now
  runs `devcon update` so rebuild+install updates the DriverStore package.
  Verified with 1.0.0.1: only `_data` pipe by default, `_ctrl` appears during
  RTS/CTS test and disappears after returning to no-flow; 7E1, 2 Mbps, RTS/CTS
  and default tests all still PASS.
* Usage/check guide added: `docs/07-usage.md` (which COM is server/client,
  how to check, tests, ptx/QEMU/terminal usage, diagnostics, config changes).
* Not yet tested: uninstall/reinstall via `uninstall-pair.ps1`, QEMU guest
  run (QEMU not installed here), configure-pair change (needs UAC).

## Open items / decisions

* General serial read timeouts not enforced (only immediate-return mode);
  overlapped apps with CancelIo (QEMU, .NET SerialPort, pyserial, future ptx
  backend) work.
* No parity-bit/framing error emulation; control pipe already carries line
  format, so parity checking across the cable could be added later.
* No actual RTS/CTS byte throttling; lines/flags are reported.
* Disconnected-peer write policy: drop + succeed (implemented).
* Original sample copy, parked TCP prototype and sample-analysis/change-list
  docs were removed; current docs are 00-environment, 01-architecture,
  03-qemu-serial-notes, 04-testing, 05-limitations, 06-project-state.
