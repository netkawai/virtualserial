/*++

Module Name:

    serial_echo.c

Abstract:

    Background loopback for the QEMU-side virtual COM port: reads bytes
    from the COM port and writes them straight back (RX -> TX), like a
    QEMU end / loopback plug.  Defaults to 115200 8N1, no flow control.

--*/

#include "serial_common.h"

static volatile LONG g_stop = 0;

static BOOL WINAPI
ConsoleCtrlHandler(
    DWORD Type
    )
{
    if (Type == CTRL_C_EVENT || Type == CTRL_BREAK_EVENT || Type == CTRL_CLOSE_EVENT) {
        InterlockedExchange(&g_stop, 1);
        return TRUE;
    }
    return FALSE;
}

static void
Usage(void)
{
    fwprintf(stderr,
             L"usage: serial_echo <COMx> [--baud N] [--data 5..8] "
             L"[--parity N|O|E|M|S] [--stop 1|1.5|2] [--flow none|rtscts] "
             L"[--seconds N] [--quiet]\n");
}

int
wmain(
    int argc,
    wchar_t** argv
    )
{
    SERIAL_OPTS opts;
    const wchar_t* port = NULL;
    DWORD seconds = 0;
    BOOL quiet = FALSE;
    int i;
    HANDLE handle;
    HANDLE event;
    ULONGLONG start;
    ULONGLONG total = 0;
    BYTE buffer[4096];

    SerialDefaultOpts(&opts);

    for (i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"--seconds") == 0 && (i + 1) < argc) {
            i++;
            seconds = (DWORD)_wtoi(argv[i]);
        }
        else if (wcscmp(argv[i], L"--quiet") == 0) {
            quiet = TRUE;
        }
        else if (SerialParseCommon(argc, argv, &i, &opts)) {
            /* consumed */
        }
        else if (argv[i][0] != L'-' && port == NULL) {
            port = argv[i];
        }
        else {
            Usage();
            return 2;
        }
    }

    if (port == NULL) {
        Usage();
        return 2;
    }

    SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);

    handle = SerialOpen(port, &opts, NULL, 0);
    if (handle == INVALID_HANDLE_VALUE) {
        return 1;
    }

    if (!quiet) {
        fwprintf(stdout, L"serial_echo: %ls echoing RX->TX (Ctrl+C to stop)\n", port);
        fflush(stdout);
    }

    event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (event == NULL) {
        CloseHandle(handle);
        return 1;
    }

    start = GetTickCount64();

    for (;;) {
        OVERLAPPED overlapped;
        DWORD got = 0;
        BOOL ok;
        DWORD wait;
        BOOL timedOut = FALSE;

        if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) {
            break;
        }
        if (seconds != 0 &&
            (GetTickCount64() - start) >= ((ULONGLONG)seconds * 1000)) {
            break;
        }

        ZeroMemory(&overlapped, sizeof(overlapped));
        overlapped.hEvent = event;
        ResetEvent(event);

        ok = ReadFile(handle, buffer, sizeof(buffer), &got, &overlapped);
        if (!ok) {
            DWORD error = GetLastError();

            if (error != ERROR_IO_PENDING) {
                fwprintf(stderr, L"serial_echo: ReadFile failed (error %lu)\n", error);
                break;
            }

            wait = WaitForSingleObject(event, 200);
            if (wait == WAIT_TIMEOUT) {
                CancelIoEx(handle, &overlapped);
                if (!GetOverlappedResult(handle, &overlapped, &got, TRUE)) {
                    got = 0;
                }
                timedOut = TRUE;
            }
            else if (wait == WAIT_OBJECT_0) {
                if (!GetOverlappedResult(handle, &overlapped, &got, FALSE)) {
                    error = GetLastError();
                    if (error == ERROR_OPERATION_ABORTED) {
                        continue;
                    }
                    fwprintf(stderr, L"serial_echo: read failed (error %lu)\n", error);
                    break;
                }
            }
            else {
                fwprintf(stderr, L"serial_echo: wait failed (error %lu)\n", GetLastError());
                break;
            }
        }

        if (got > 0) {
            if (!SerialWriteAll(handle, buffer, got, 2000)) {
                fwprintf(stderr, L"serial_echo: echo write failed\n");
                break;
            }
            total += got;
            if (!quiet) {
                fwprintf(stdout, L"serial_echo: echoed %lu bytes (total %I64u)\n",
                         got, total);
                fflush(stdout);
            }
        }

        if (timedOut) {
            continue;
        }
    }

    CloseHandle(event);
    CloseHandle(handle);

    if (!quiet) {
        fwprintf(stdout, L"serial_echo: stopped, %I64u bytes echoed\n", total);
    }
    return 0;
}
