/*++

Module Name:

    serial_ascii_test.c

Abstract:

    Sends the printable ASCII range 0x20..0x7E to a COM port and verifies
    that the exact same bytes are received back (the peer COM port runs
    serial_echo.exe in loopback mode).  Defaults to 115200 8N1, no flow
    control.

--*/

#include "serial_common.h"
#include <string.h>

static void
Usage(void)
{
    fwprintf(stderr,
             L"usage: serial_ascii_test <COMx> [--baud N] [--data 5..8] "
             L"[--parity N|O|E|M|S] [--stop 1|1.5|2] [--flow none|rtscts] "
             L"[--repeat N] [--timeout MS]\n");
}

int
wmain(
    int argc,
    wchar_t** argv
    )
{
    SERIAL_OPTS opts;
    const wchar_t* port = NULL;
    DWORD repeat = 1;
    DWORD timeoutMs = 2000;
    int i;
    HANDLE handle;
    BYTE payload[95];
    BYTE received[95];
    DWORD length = 0;
    unsigned int ch;
    BOOL allOk = TRUE;
    DWORD r;

    SerialDefaultOpts(&opts);

    for (i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"--repeat") == 0 && (i + 1) < argc) {
            i++;
            repeat = (DWORD)_wtoi(argv[i]);
        }
        else if (wcscmp(argv[i], L"--timeout") == 0 && (i + 1) < argc) {
            i++;
            timeoutMs = (DWORD)_wtoi(argv[i]);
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

    if (port == NULL || repeat == 0) {
        Usage();
        return 2;
    }

    for (ch = 0x20; ch <= 0x7E; ch++) {
        payload[length++] = (BYTE)ch;
    }

    handle = SerialOpen(port, &opts, NULL, 0);
    if (handle == INVALID_HANDLE_VALUE) {
        return 1;
    }

    for (r = 1; r <= repeat; r++) {
        DWORD got = 0;
        BOOL ok;
        DWORD j;

        PurgeComm(handle, PURGE_RXCLEAR | PURGE_TXCLEAR);

        if (!SerialWriteAll(handle, payload, length, timeoutMs)) {
            fwprintf(stderr, L"repeat %lu/%lu: write failed\n", r, repeat);
            allOk = FALSE;
            break;
        }

        ZeroMemory(received, sizeof(received));
        ok = SerialReadExact(handle, received, length, timeoutMs, &got);

        if (ok && memcmp(payload, received, length) == 0) {
            fwprintf(stdout,
                     L"repeat %lu/%lu: sent %lu bytes 0x20..0x7E, "
                     L"received %lu bytes: MATCH\n",
                     r, repeat, length, got);
        }
        else {
            DWORD mismatch = length;

            for (j = 0; j < got && j < length; j++) {
                if (payload[j] != received[j]) {
                    mismatch = j;
                    break;
                }
            }

            fwprintf(stdout,
                     L"repeat %lu/%lu: sent %lu bytes 0x20..0x7E, "
                     L"received %lu bytes: MISMATCH",
                     r, repeat, length, got);
            if (got < length) {
                fwprintf(stdout, L" (missing %lu bytes)", length - got);
            }
            if (mismatch < got) {
                fwprintf(stdout, L" at offset %lu: expected 0x%02X, got 0x%02X",
                         mismatch, payload[mismatch], received[mismatch]);
            }
            fwprintf(stdout, L"\n");
            allOk = FALSE;
            break;
        }
        fflush(stdout);
    }

    CloseHandle(handle);
    return allOk ? 0 : 1;
}
