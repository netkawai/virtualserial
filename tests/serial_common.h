/*++

Module Name:

    serial_common.h

Abstract:

    Small Win32 serial-port helper shared by the test programs
    (serial_echo.exe and serial_ascii_test.exe).

--*/

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

typedef struct _SERIAL_OPTS
{
    DWORD   BaudRate;
    BYTE    DataBits;
    BYTE    Parity;     /* NOPARITY / ODDPARITY / EVENPARITY / MARKPARITY / SPACEPARITY */
    BYTE    StopBits;   /* ONESTOPBIT / ONE5STOPBITS / TWOSTOPBITS */
    BOOL    RtsCts;     /* hardware RTS/CTS flow control */
} SERIAL_OPTS;

static __inline void
SerialDefaultOpts(
    SERIAL_OPTS* Opts
    )
{
    Opts->BaudRate = 115200;
    Opts->DataBits = 8;
    Opts->Parity = NOPARITY;
    Opts->StopBits = ONESTOPBIT;
    Opts->RtsCts = FALSE;
}

static __inline const wchar_t*
SerialParityName(
    BYTE Parity
    )
{
    switch (Parity) {
    case ODDPARITY:   return L"O";
    case EVENPARITY:  return L"E";
    case MARKPARITY:  return L"M";
    case SPACEPARITY: return L"S";
    default:          return L"N";
    }
}

static __inline const wchar_t*
SerialStopName(
    BYTE StopBits
    )
{
    switch (StopBits) {
    case ONE5STOPBITS: return L"1.5";
    case TWOSTOPBITS:  return L"2";
    default:           return L"1";
    }
}

//
// Returns 1 if argv[*Index] (and possibly argv[*Index+1]) was a common
// serial option and was consumed.
//
static __inline int
SerialParseCommon(
    int argc,
    wchar_t** argv,
    int* Index,
    SERIAL_OPTS* Opts
    )
{
    const wchar_t* arg = argv[*Index];

    if (wcscmp(arg, L"--baud") == 0 && (*Index + 1) < argc) {
        (*Index)++;
        Opts->BaudRate = (DWORD)_wtoi(argv[*Index]);
        return 1;
    }
    if (wcscmp(arg, L"--data") == 0 && (*Index + 1) < argc) {
        (*Index)++;
        Opts->DataBits = (BYTE)_wtoi(argv[*Index]);
        return 1;
    }
    if (wcscmp(arg, L"--parity") == 0 && (*Index + 1) < argc) {
        wchar_t c;
        (*Index)++;
        c = argv[*Index][0];
        switch (c) {
        case L'O': case L'o': Opts->Parity = ODDPARITY; break;
        case L'E': case L'e': Opts->Parity = EVENPARITY; break;
        case L'M': case L'm': Opts->Parity = MARKPARITY; break;
        case L'S': case L's': Opts->Parity = SPACEPARITY; break;
        default:              Opts->Parity = NOPARITY; break;
        }
        return 1;
    }
    if (wcscmp(arg, L"--stop") == 0 && (*Index + 1) < argc) {
        (*Index)++;
        if (wcscmp(argv[*Index], L"1.5") == 0) {
            Opts->StopBits = ONE5STOPBITS;
        }
        else if (wcscmp(argv[*Index], L"2") == 0) {
            Opts->StopBits = TWOSTOPBITS;
        }
        else {
            Opts->StopBits = ONESTOPBIT;
        }
        return 1;
    }
    if (wcscmp(arg, L"--flow") == 0 && (*Index + 1) < argc) {
        (*Index)++;
        Opts->RtsCts = (wcscmp(argv[*Index], L"rtscts") == 0 ||
                        wcscmp(argv[*Index], L"hardware") == 0);
        return 1;
    }
    return 0;
}

static __inline HANDLE
SerialOpen(
    _In_ const wchar_t* PortArg,
    _In_ const SERIAL_OPTS* Opts,
    _Out_opt_ wchar_t* PathOut,
    _In_ size_t PathOutChars
    )
{
    WCHAR path[128];
    HANDLE handle;
    DCB dcb;
    DCB readback;
    COMMTIMEOUTS timeouts;
    BOOL expectRtsCts = FALSE;

    if (wcsncmp(PortArg, L"\\\\.\\", 4) == 0) {
        wcscpy_s(path, ARRAYSIZE(path), PortArg);
    }
    else {
        wcscpy_s(path, ARRAYSIZE(path), L"\\\\.\\");
        wcscat_s(path, ARRAYSIZE(path), PortArg);
    }
    if (PathOut != NULL && PathOutChars > 0) {
        wcscpy_s(PathOut, PathOutChars, path);
    }

    handle = CreateFileW(path,
                         GENERIC_READ | GENERIC_WRITE,
                         0,
                         NULL,
                         OPEN_EXISTING,
                         FILE_FLAG_OVERLAPPED,
                         NULL);
    if (handle == INVALID_HANDLE_VALUE) {
        fwprintf(stderr, L"ERROR: open %ls failed (error %lu)\n",
                 path, GetLastError());
        return INVALID_HANDLE_VALUE;
    }

    if (!SetupComm(handle, 8192, 8192)) {
        fwprintf(stderr, L"WARNING: SetupComm failed (error %lu)\n",
                 GetLastError());
    }

    ZeroMemory(&dcb, sizeof(dcb));
    dcb.DCBlength = sizeof(DCB);
    if (!GetCommState(handle, &dcb)) {
        fwprintf(stderr, L"ERROR: GetCommState failed (error %lu)\n",
                 GetLastError());
        CloseHandle(handle);
        return INVALID_HANDLE_VALUE;
    }

    dcb.BaudRate = Opts->BaudRate;
    dcb.ByteSize = Opts->DataBits;
    dcb.Parity = Opts->Parity;
    dcb.StopBits = Opts->StopBits;
    dcb.fBinary = TRUE;
    dcb.fParity = (Opts->Parity != NOPARITY) ? TRUE : FALSE;
    dcb.fOutxCtsFlow = Opts->RtsCts ? TRUE : FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fTXContinueOnXoff = TRUE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fErrorChar = FALSE;
    dcb.fNull = FALSE;
    dcb.fRtsControl = Opts->RtsCts ? RTS_CONTROL_HANDSHAKE : RTS_CONTROL_ENABLE;
    dcb.fAbortOnError = FALSE;

    if (!SetCommState(handle, &dcb)) {
        fwprintf(stderr, L"ERROR: SetCommState failed (error %lu)\n",
                 GetLastError());
        CloseHandle(handle);
        return INVALID_HANDLE_VALUE;
    }

    ZeroMemory(&readback, sizeof(readback));
    readback.DCBlength = sizeof(DCB);
    if (!GetCommState(handle, &readback)) {
        fwprintf(stderr, L"ERROR: GetCommState (read-back) failed (error %lu)\n",
                 GetLastError());
        CloseHandle(handle);
        return INVALID_HANDLE_VALUE;
    }

    fwprintf(stdout,
             L"%ls: baud=%lu data=%u parity=%ls stop=%ls flow=%ls\n",
             path,
             readback.BaudRate,
             (unsigned)readback.ByteSize,
             SerialParityName(readback.Parity),
             SerialStopName(readback.StopBits),
             (readback.fOutxCtsFlow &&
              readback.fRtsControl == RTS_CONTROL_HANDSHAKE)
                 ? L"rtscts" : L"none");

    expectRtsCts = (readback.fOutxCtsFlow &&
                    readback.fRtsControl == RTS_CONTROL_HANDSHAKE) ? TRUE : FALSE;
    if (readback.BaudRate != Opts->BaudRate ||
        readback.ByteSize != Opts->DataBits ||
        readback.Parity != Opts->Parity ||
        readback.StopBits != Opts->StopBits ||
        expectRtsCts != Opts->RtsCts) {
        fwprintf(stderr,
                 L"ERROR: DCB read-back does not match requested settings!\n");
        CloseHandle(handle);
        return INVALID_HANDLE_VALUE;
    }

    //
    // Let the driver keep reads pending until data arrives; the tools use
    // overlapped I/O with their own timeouts.
    //
    ZeroMemory(&timeouts, sizeof(timeouts));
    if (!SetCommTimeouts(handle, &timeouts)) {
        fwprintf(stderr, L"WARNING: SetCommTimeouts failed (error %lu)\n",
                 GetLastError());
    }

    PurgeComm(handle, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return handle;
}

static __inline BOOL
SerialWriteAll(
    _In_ HANDLE Handle,
    _In_reads_bytes_(Length) const BYTE* Data,
    _In_ DWORD Length,
    _In_ DWORD TimeoutMs
    )
{
    HANDLE event;
    DWORD total = 0;

    event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (event == NULL) {
        return FALSE;
    }

    while (total < Length) {
        OVERLAPPED overlapped;
        DWORD written = 0;
        BOOL ok;

        ZeroMemory(&overlapped, sizeof(overlapped));
        overlapped.hEvent = event;
        ResetEvent(event);

        ok = WriteFile(Handle, Data + total, Length - total, &written, &overlapped);
        if (!ok) {
            DWORD error = GetLastError();

            if (error != ERROR_IO_PENDING) {
                fwprintf(stderr, L"ERROR: WriteFile failed (error %lu)\n", error);
                CloseHandle(event);
                return FALSE;
            }
            if (WaitForSingleObject(event, TimeoutMs) != WAIT_OBJECT_0) {
                CancelIoEx(Handle, &overlapped);
                GetOverlappedResult(Handle, &overlapped, &written, TRUE);
                fwprintf(stderr, L"ERROR: write timed out\n");
                CloseHandle(event);
                return FALSE;
            }
            if (!GetOverlappedResult(Handle, &overlapped, &written, FALSE)) {
                fwprintf(stderr, L"ERROR: write failed (error %lu)\n", GetLastError());
                CloseHandle(event);
                return FALSE;
            }
        }
        if (written == 0) {
            fwprintf(stderr, L"ERROR: zero-byte write\n");
            CloseHandle(event);
            return FALSE;
        }
        total += written;
    }

    CloseHandle(event);
    return TRUE;
}

//
// Reads whatever is available within TimeoutMs.  Returns bytes read
// (0 on timeout).  *Ok is FALSE on a hard I/O error.
//
static __inline DWORD
SerialReadSome(
    _In_ HANDLE Handle,
    _Out_writes_bytes_(MaxLength) BYTE* Buffer,
    _In_ DWORD MaxLength,
    _In_ DWORD TimeoutMs,
    _Out_ BOOL* Ok
    )
{
    HANDLE event;
    OVERLAPPED overlapped;
    DWORD got = 0;
    BOOL ok;
    DWORD wait;

    *Ok = FALSE;
    event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (event == NULL) {
        return 0;
    }

    ZeroMemory(&overlapped, sizeof(overlapped));
    overlapped.hEvent = event;

    ok = ReadFile(Handle, Buffer, MaxLength, &got, &overlapped);
    if (!ok) {
        DWORD error = GetLastError();

        if (error != ERROR_IO_PENDING) {
            CloseHandle(event);
            return 0;
        }
        wait = WaitForSingleObject(event, TimeoutMs);
        if (wait == WAIT_TIMEOUT) {
            CancelIoEx(Handle, &overlapped);
            if (GetOverlappedResult(Handle, &overlapped, &got, TRUE)) {
                *Ok = TRUE;
            }
            CloseHandle(event);
            return got;
        }
        if (!GetOverlappedResult(Handle, &overlapped, &got, FALSE)) {
            CloseHandle(event);
            return 0;
        }
    }

    CloseHandle(event);
    *Ok = TRUE;
    return got;
}

static __inline BOOL
SerialReadExact(
    _In_ HANDLE Handle,
    _Out_writes_bytes_(Need) BYTE* Buffer,
    _In_ DWORD Need,
    _In_ DWORD TimeoutMs,
    _Out_ DWORD* GotOut
    )
{
    ULONGLONG start = GetTickCount64();
    DWORD total = 0;

    while (total < Need) {
        ULONGLONG elapsed = GetTickCount64() - start;
        DWORD remaining;
        DWORD got;
        BOOL ok;

        if (elapsed >= TimeoutMs) {
            break;
        }
        remaining = (DWORD)(TimeoutMs - elapsed);
        got = SerialReadSome(Handle, Buffer + total, Need - total, remaining, &ok);
        if (got > 0) {
            total += got;
        }
        else if (!ok) {
            break;
        }
        else if ((GetTickCount64() - start) >= TimeoutMs) {
            break;
        }
    }

    *GotOut = total;
    return (total == Need);
}
