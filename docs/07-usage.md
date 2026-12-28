# Using the virtual null-modem pair

A pair is **two COM ports** created by the same driver:

| Side | Role | Pipe role | Typical user |
| --- | --- | --- | --- |
| **Side 0** | server end | creates `\\.\pipe\VirtualSerial2_<PairName>_data` (and `_ctrl` when flow control is on) | QEMU (`-chardev serial,path=COMx`) or the loopback echo program |
| **Side 1** | client end | opens/connects to the pipes | ptx (`--serial COMy`) or terminal software / ASCII test |

Both ends are ordinary Ports-class COM ports; data is full duplex in both
directions. The "server/client" distinction only decides which driver instance
creates the named pipe (Side 0) and which one connects to it (Side 1), plus the
convention that Side 0 is the QEMU/echo end. Any application can open either
port.

Default line settings: **115200 baud, 8N1, no flow control**.

## How to know which COM is server and which is client

Several authoritative places (all show the same thing):

### 1. `build\pair.txt` (written by install/configure scripts)

```powershell
Get-Content C:\Users\kawai\repos\virtualserial\build\pair.txt
```
```
PairName=cable0
Side0Instance=ROOT\PORTS\0000
Side0Com=COM3
Side1Instance=ROOT\PORTS\0001
Side1Com=COM4
```
`Side0Com` = **server** (QEMU/echo end), `Side1Com` = **client** (ptx/test end).

### 2. `configure-pair.ps1 -List` (no admin needed)

```powershell
powershell -ExecutionPolicy Bypass -File scripts\configure-pair.ps1 -List
```
```
InstanceId               COM     PairName   Side   RetryMs
ROOT\PORTS\0000          COM3    cable0     0
ROOT\PORTS\0001          COM4    cable0     1
```
`Side 0` = server, `Side 1` = client.

### 3. Registry (`Device Parameters` of each instance)

```powershell
Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Enum\ROOT\PORTS' | ForEach-Object {
    $p = Get-ItemProperty (Join-Path $_.PSPath 'Device Parameters') -ErrorAction SilentlyContinue
    if ($p.PairName) {
        [pscustomobject]@{ Instance = $_.PSChildName; COM = $p.PortName; Pair = $p.PairName; Side = $p.PairSide }
    }
} | Format-Table -AutoSize
```
`PairSide` 0 = server, 1 = client. (`PairName` must be identical on both
instances; if the sides were accidentally both 0 or both 1, the pair never
connects — fix with `configure-pair.ps1`.)

### 4. Device Manager / PnP

```powershell
Get-PnpDevice -Class Ports -PresentOnly | Format-Table Status,FriendlyName,InstanceId
```
Friendly names show `Virtual Serial Null-Modem Port (UMDF 2) (COM3)` etc. The
instance IDs (`ROOT\PORTS\0000`, `ROOT\PORTS\0001`) map to the sides via
`pair.txt` / `configure-pair.ps1 -List`.

### 5. Which named pipes exist (live check)

```powershell
[System.IO.Directory]::GetFiles('\\.\pipe\') | Where-Object { $_ -match 'VirtualSerial2' }
```
* `\\.\pipe\VirtualSerial2_<PairName>_data` — **always** present while the
  Side 0 (server) device is running.
* `\\.\pipe\VirtualSerial2_<PairName>_ctrl` — present **only while hardware
  flow control is enabled** on a port (any RTS/CTS/DSR/DCD handshake bit in
  `SERIAL_HANDFLOW`). With the default "no flow control" it is **not created**
  at all.

### 6. Swap or reassign the sides (UAC prompt)

```powershell
powershell -ExecutionPolicy Bypass -File scripts\configure-pair.ps1 -Side0Com COM4 -Side1Com COM3
```
(or `-Side0Com COM3 -Side1Com COM4` to put them back). The script writes
`PairSide` in `Device Parameters`, restarts both devices and updates
`build\pair.txt`. Confirm with `-List`.

## Install / first check

```powershell
# 1. Build (no admin)
powershell -ExecutionPolicy Bypass -File scripts\build.ps1

# 2. Install (UAC prompt; type admin password)
powershell -ExecutionPolicy Bypass -File scripts\install-pair.ps1

# 3. Check the mapping (no admin)
powershell -ExecutionPolicy Bypass -File scripts\configure-pair.ps1 -List
[System.IO.Ports.SerialPort]::GetPortNames()

# 4. Run the loopback + ASCII test (no admin)
powershell -ExecutionPolicy Bypass -File scripts\test-pair.ps1
```

Re-running `install-pair.ps1` after a rebuild updates the driver package on the
existing devices (`devcon update`), keeps two instances, and rewrites
`pair.txt`. `uninstall-pair.ps1` removes both devices, the driver package and
the certificate.

## Use cases

### A. Loopback echo + ASCII send/verify (no QEMU, no ptx)

`build\tools\serial_echo.exe` runs as a background RX→TX loopback (the "QEMU
end" substitute) on the server port. `build\tools\serial_ascii_test.exe` sends
ASCII `0x20..0x7E` (95 bytes) to the client port and checks the echoed bytes
match.

One command (ports from `build\pair.txt`):

```powershell
powershell -ExecutionPolicy Bypass -File scripts\test-pair.ps1
powershell -ExecutionPolicy Bypass -File scripts\test-pair.ps1 -Data 7 -Parity E -Stop 1 -Baud 115200
powershell -ExecutionPolicy Bypass -File scripts\test-pair.ps1 -Baud 2000000
powershell -ExecutionPolicy Bypass -File scripts\test-pair.ps1 -Flow rtscts
```

Manual (two terminals):

```powershell
# terminal 1: echo on the server port (COM3)
build\tools\serial_echo.exe COM3 --seconds 60 --quiet
# terminal 2: send/verify on the client port (COM4)
build\tools\serial_ascii_test.exe COM4 --repeat 3
```
Expected: DCB read-back line, then `MATCH` for each repeat, exit code 0.

`build\tools\link_test.exe` checks the two-pipe link itself (no driver/COM
ports needed): data both ways, 100 KB transfer, control pipe on/off.

### B. With ptx (Windows serial backend)

Once ptx's Windows serial backend is implemented, put QEMU/echo on Side 0 and
ptx on **Side 1 (client/terminal end)**:

```ini
# 7e1.ini
[serial]
path = COM4
baud = 115200
data-bits = 7
parity = even
stop-bits = 1
hardware-flow = none
```
```powershell
ptx --serial COM4 --config .\7e1.ini
ptx --serial-info COM4 --config .\7e1.ini   # must print 7 / even / 1 / 115200
```
`--serial-info` exercises the DCB round-trip (7E1, 2,000,000 baud, RTS/CTS
flags) against the real COM driver.

### C. With QEMU

QEMU attaches to the **server port (Side 0)**, e.g. COM3:

```powershell
qemu-system-x86_64.exe `
  -chardev serial,path=COM3,id=ser0 -serial chardev:ser0 `
  ...rest of the guest configuration...
```
(`-serial COM3` also works; for COM10+ use `\\.\COM10` because QEMU passes the
path straight to `CreateFile`.)

* QEMU shows the **COM3 Properties dialog** at startup — choose the line
  format/speed (e.g. 115200, 7 data bits, even parity, 1 stop bit). QEMU does
  not propagate later guest `stty` changes to the host DCB, so the dialog
  choice is the host-side setting.
* Configure the guest UART to match, e.g.:
  ```sh
  stty -F /dev/ttyS1 115200 cs7 parenb -parodd -crtscts
  ```
* Open **COM4 (Side 1)** in ptx/terminal software with the same format.
* Full details and the 7E1 matrix: [04-testing.md](04-testing.md).

### D. With a terminal program (PuTTY, Tera Term, ...)

Open the client port (COM4) with the same settings as the peer end (default
115200 8N1 no flow control), or COM3 — either port works. If you enable
hardware RTS/CTS flow control in the terminal, the driver creates the control
pipe and cross-wires peer RTS→CTS and peer DTR→DSR+RLSD.

### E. From .NET / PowerShell `SerialPort`

```powershell
$p = New-Object System.IO.Ports.SerialPort('COM4', 115200,
        [System.IO.Ports.Parity]::Even, 7, [System.IO.Ports.StopBits]::One)
$p.Handshake = [System.IO.Ports.Handshake]::None
$p.Open()
$p.Write([byte[]](0x41, 0x42, 0x43), 0, 3)   # 0xFF would arrive as 0x7F in 7-bit mode
# read from the other end (COM3) / echo
$p.Close()
```
Verified: .NET SerialPort opens the port, round-trips 7E1 data, and 7-bit
masking works (`0xFF` sent in 7E1 arrives as `0x7F`).

## How to check the link is alive / diagnose problems

### Modem status lines (works without opening a terminal)

With default flow control off, CTS/DSR/RLSD (CD) are reported asserted while
the peer data link is connected, and 0 when the other device is stopped or
disabled. With hardware flow control enabled, they reflect the peer's RTS/DTR
(RTS→CTS, DTR→DSR+RLSD).

```powershell
$p = New-Object System.IO.Ports.SerialPort('COM4', 115200,
        [System.IO.Ports.Parity]::None, 8, [System.IO.Ports.StopBits]::One)
$p.Open()
"CD=$($p.CDHolding) CTS=$($p.CtsHolding) DSR=$($p.DsrHolding)"
$p.Close()
```
`True True True` on both COM3 and COM4 = pair linked. All `False` = the peer
instance is not running (or the pair names/sides do not match).

### Port / DCB checks

* `[System.IO.Ports.SerialPort]::GetPortNames()` lists `COM3`, `COM4`.
* `serial_ascii_test.exe` prints the DCB read-back after `SetCommState`
  (baud/data/parity/stop/flow) and fails loudly if the read-back does not
  match.
* `GetDefaultCommConfig("COM3")` returns a valid default DCB (needed for
  QEMU's `CommConfigDialog`).
* Driver traces go through `DbgPrintEx` (visible with DebugView / WDK trace
  tools) — e.g. `link: data connected (side 0)`,
  `link: control connected (side 1)`.

### Common problems

| Symptom | Cause / fix |
| --- | --- |
| `open \\.\COMx failed (error 2)` | Port name wrong / not installed; run `configure-pair.ps1 -List` and `GetPortNames()`. |
| `open ... failed (error 5)` | Port is already open by another program (exclusive open). |
| `serial_ascii_test` timeout or MISMATCH | Echo peer not running on the other COM, or the two ports are not the pair; check `pair.txt`/`-List` and run `serial_echo.exe` manually on the other port. |
| Modem status all False | Peer driver instance stopped/disabled, or `PairName`/`PairSide` mismatched (both 0 or both 1) — fix with `configure-pair.ps1`. |
| `_ctrl` pipe missing | Expected with default "no flow control". It appears only when hardware flow control (RTS/CTS/DSR/DCD handshake) is enabled on a port, and stays until flow control is turned off or the device restarts. |
| QEMU dialog missing / `Failed SetCommState` | Certificate not trusted or serialui not registered; re-run `install-pair.ps1`. For COM10+ pass `\\.\COM10`. |
| Two pairs / wrong COM count | `install-pair.ps1` trims extras to two instances; check `configure-pair.ps1 -List`. |

## Changing configuration

```powershell
scripts\configure-pair.ps1 -List                              # no admin
scripts\configure-pair.ps1 -PairName cable1                   # UAC
scripts\configure-pair.ps1 -Side0Com COM4 -Side1Com COM3      # UAC (swap)
scripts\configure-pair.ps1 -LinkRetryMs 500                   # UAC
```
Rules: both instances need the **same `PairName`** and **one `PairSide` 0 +
one `PairSide` 1**. Configuration lives in each instance's
`HKLM\SYSTEM\CurrentControlSet\Enum\ROOT\PORTS\<inst>\Device Parameters`
(`PairName`, `PairSide`, optional `LinkRetryMs`); a device restart is required
after changes (the script does it and rewrites `build\pair.txt`).

To change a COM port number: Device Manager → Ports → the device → Properties →
Port Settings → Advanced → COM Port Number (or uninstall/reinstall and let the
Ports class installer assign new numbers). Afterwards run
`configure-pair.ps1 -List` and update `pair.txt` if needed.

## Uninstall

```powershell
powershell -ExecutionPolicy Bypass -File scripts\uninstall-pair.ps1
```
(UAC; removes both device instances, the driver package best-effort, the
self-signed certificate from LocalMachine Root/TrustedPublisher, and
`build\pair.txt`.)
