# Environment & portable (no-admin) toolchain

## Machine facts (verified 2026-12-28)

| Item | Value |
| --- | --- |
| OS | Windows 11 Home, build 26300 |
| User | `julie-pc\kawai` — **not** a member of Administrators (no elevation possible for this user) |
| Admin accounts present | `Administrator`, `julie` (not available to this session) |
| Virtualization | HypervisorPresent = False, VirtualizationFirmwareEnabled = False (QEMU would run TCG-only) |
| WSL / Windows Sandbox | Not installed |
| Existing Visual Studio | None (`C:\Program Files\Microsoft Visual Studio\{2022,18}` are empty; no `vswhere.exe`) |
| Windows Kits | Not installed system-wide |
| Free disk | ~350 GB |

Consequence: **driver installation cannot be done from this account.** Building,
stamping, catalog generation and signing can all be done without admin; the
install/trust step needs an elevated shell later.

## What was installed (all under `C:\Users\kawai\tools`, no admin)

### 1. MSVC compiler + Windows SDK

`PortableBuildTools.exe` (Data-Oriented-House/PortableBuildTools, already present in
`C:\Users\kawai\tools\portable-buildtools`) was run as:

```powershell
PortableBuildTools.exe accept_license target=x64 host=x64 env=none path="C:\Users\kawai\tools\BuildTools"
```

Result: MSVC **14.44.35207** (x64 host/target) in
`C:\Users\kawai\tools\BuildTools\VC\Tools\MSVC\14.44.35207`, plus `devcmd.bat` /
`devcmd.ps1`. PortableBuildTools' own SDK step produced nothing on the current VS
manifest (its `msiexec /a` extraction was empty, `devcmd.bat` had
`set WindowsSDKVersion=` blank), so the SDK was installed separately from NuGet.

### 2. Windows SDK 10.0.26100.6584 (NuGet)

Downloaded from nuget.org flat container:

* `microsoft.windows.sdk.cpp` 10.0.26100.6584 (headers + tools)
* `microsoft.windows.sdk.cpp.x64` 10.0.26100.6584 (x64 um/ucrt libs)

### 3. WDK 10.0.26100.6584 (NuGet)

* `Microsoft.Windows.WDK.x64` 10.0.26100.6584 (105.7 MB `.nupkg`)
  — headers/libs/tools for WDF UMDF 2.15 … 2.35, `stampinf.exe`, `Inf2Cat.exe`,
  `devcon.exe`, WDK MSBuild props/targets, `infverif.exe`, etc.
  Depends on `Microsoft.Windows.SDK.cpp.x64 [10.0.26100, 10.0.26101)`.

### 4. Assembled kit tree

The SDK and WDK NuGet payloads were merged into a standard `Windows Kits\10` layout:

```
C:\Users\kawai\tools\BuildTools\
  VC\Tools\MSVC\14.44.35207\...
  devcmd.bat, devcmd.ps1
  VC\Auxiliary\Build\vcvars64.bat / vcvarsall.bat   (now call devcmd.bat)
  Windows Kits\10\
    Include\10.0.26100.0\{um,shared,ucrt,winrt,cppwinrt,km}   (SDK + WDK)
    Include\wdf\umdf\2.15\...   (WDF UMDF 2.15 headers)
    Lib\10.0.26100.0\{um,ucrt}\x64\...   (mincore.lib, ws2_32.lib, ...)
    Lib\wdf\umdf\x64\2.15\WdfDriverStubUm.lib
    bin\10.0.26100.0\x64\{rc.exe,signtool.exe,stampinf.exe,midl.exe,mt.exe,makecat.exe,...}
    bin\10.0.26100.0\x86\Inf2Cat.exe
    Tools\10.0.26100.0\x64\devcon.exe
```

Fixes applied:

* `devcmd.bat`: `set WindowsSDKVersion=10.0.26100.0` (was empty).
* `VC\Auxiliary\Build\vcvars64.bat` and `vcvarsall.bat` were 0-byte placeholders;
  both now `call "%~dp0..\..\..\..\devcmd.bat" %*`.

CMake 4.5.2 and Ninja are also present in `C:\Users\kawai\tools` (from the `ptx`
build); not required for the driver build.

## Verified build recipe for the unmodified sample

The sample is C (not C++), built as a UMDF 2 DLL:

* Defines: `WIN32_LEAN_AND_MEAN=1` (required — without it `windows.h` pulls
  `winscard.h` → `winioctl.h` before `wdf.h`, and with `driver.c`'s
  `#include <initguid.h>` that causes GUID redefinition errors),
  `UMDF_VERSION_MAJOR=2`, `UMDF_VERSION_MINOR=15`, `UMDF_USING_NTSTATUS`,
  `_UNICODE`, `UNICODE`, `_WIN32_WINNT=0x0A00`, `WINVER=0x0A00`, `WINNT=1`,
  `NTDDI_VERSION=0xA00000C` (WDK defaults for `TargetVersion=Windows10`).
* Includes: MSVC include, `Windows Kits\10\Include\wdf\umdf\2.15`,
  `Include\10.0.26100.0\{um,shared,ucrt,winrt,cppwinrt}`.
* Compile: `cl /nologo /c /W4 /O2 /GS /guard:cf ...` (warnings C4324 from
  `wdfrequest.h` are harmless; WDK's own build adds `/FI warning.h` and `/WX`).
* Resource: `rc /nologo /DUNICODE /D_UNICODE /I ...\Include\10.0.26100.0\shared
  /fo virtualserial2um.res driver\ComPort\virtualserial2um.rc`
  (`common.ver` lives in the SDK `shared` include dir).
* Link: `link /nologo /DLL /SUBSYSTEM:WINDOWS /OUT:VirtualSerial2um.dll ...`
  with `WdfDriverStubUm.lib ntdll.lib mincore.lib` (add `ws2_32.lib` only if
  Winsock code is compiled in).
  `WdfDriverStubUm.lib` supplies the exported `FxDriverEntryUm` entry point
  (imports `WUDFx02000` WDF functions); no `/ENTRY` option is needed.

Result: `VirtualSerial2um.dll` (117,760 bytes), exports `FxDriverEntryUm`,
imports `ntdll`/`WUDFx02000`/API sets. **Verified working.**

### Packaging & signing (verified)

```powershell
# .inx -> .inf  (note: -a amd64, NOT x64; x64 produces invalid "NTx64" decoration)
stampinf.exe -f virtualserial2um.inf -a amd64 -v 1.0.0.0 -d "*" -u 2.15.0
# catalog WUDF.cat (INF has CatalogFile=WUDF.cat)
Inf2Cat.exe /driver:<pkgdir> /os:10_X64,10_GE_X64 /verbose
# self-signed cert in CurrentUser\My (no admin), then sign catalog + DLL
signtool.exe sign /fd sha256 /sha1 <thumbprint> /d "VirtualSerial2um" wudf.cat
signtool.exe sign /fd sha256 /sha1 <thumbprint> /d "VirtualSerial2um" VirtualSerial2um.dll
```

`stampinf` replaces `$UMDFVERSION$` with `2.15.0` (from `-u 2.15.0`).
`Inf2Cat` succeeds and writes `wudf.cat` (1,210 bytes).
`signtool verify /pa` fails until the cert is trusted in
`LocalMachine\Root` + `LocalMachine\TrustedPublisher` (an admin step).

## Reproducing the toolchain from scratch

1. Run PortableBuildTools (path/args above) to get MSVC + `devcmd.bat`.
2. Download and extract:
   * `https://api.nuget.org/v3-flatcontainer/microsoft.windows.wdk.x64/10.0.26100.6584/microsoft.windows.wdk.x64.10.0.26100.6584.nupkg`
   * `https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.cpp/10.0.26100.6584/microsoft.windows.sdk.cpp.10.0.26100.6584.nupkg`
   * `https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.cpp.x64/10.0.26100.6584/microsoft.windows.sdk.cpp.x64.10.0.26100.6584.nupkg`
   (`.nupkg` is a zip; `Expand-Archive` in PowerShell 5.1 needs a `.zip` extension,
   use 7-Zip or `tar`.)
3. Copy `sdk.cpp\c\Include\10.0.26100.0` and `sdk.cpp\c\bin\10.0.26100.0\x64`,
   `sdk.cpp.x64\c\{um,ucrt}\x64`, and the WDK `c\{Include,Lib,bin,tools}` into
   `BuildTools\Windows Kits\10` (SDK first, WDK over it).
4. Fix `devcmd.bat` / `vcvars*.bat` as described above.

## Alternative: MSBuild / Visual Studio

The WDK NuGet package contains MSBuild props/targets, but the portable toolchain
has **no MSBuild** (`Microsoft.Cpp.props`/C++ targets come with Visual Studio).
The planned build script invokes `cl`/`rc`/`link`/`stampinf`/`Inf2Cat`/`signtool`
directly. If a full VS 2022 + WDK 26100.6584 install becomes available (admin),
the original `VirtualSerial2um.vcxproj` can be used as-is.
