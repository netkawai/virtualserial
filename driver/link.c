/*++

Module Name:

    link.c

Abstract:

    User-mode duplex link between the two paired virtual COM port device
    instances.  See link.h for the two-pipe layout.

    The data pipe is always used.  The control pipe is only created/opened
    while hardware flow control is enabled (LinkSetFlowControl(TRUE)).

--*/

#include "link.h"
#include <sddl.h>

static
VOID
LinkCopy(
    _Out_writes_bytes_(Length) VOID* Destination,
    _In_reads_bytes_(Length) const VOID* Source,
    _In_ SIZE_T Length
    )
{
    BYTE* destination = (BYTE*)Destination;
    const BYTE* source = (const BYTE*)Source;

    while (Length > 0) {
        *destination++ = *source++;
        Length--;
    }
}

static
VOID
BuildPipeName(
    _In_ PLINK Link,
    _In_ BOOLEAN ControlPipe,
    _Out_writes_(cchDest) WCHAR* Destination,
    _In_ size_t cchDest
    )
{
    wcscpy_s(Destination, cchDest, L"\\\\.\\pipe\\VirtualSerial2_");
    wcscat_s(Destination, cchDest, Link->PairName);
    wcscat_s(Destination, cchDest, ControlPipe ? L"_ctrl" : L"_data");
}

static
PSECURITY_DESCRIPTOR
CreatePipeSecurityDescriptor(
    VOID
    )
{
    PSECURITY_DESCRIPTOR descriptor = NULL;

    //
    // Local test driver: allow any local process to open the pair's pipes
    // (both ends run in WUDFHost processes, possibly with different tokens).
    //
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;WD)",
            SDDL_REVISION_1,
            &descriptor,
            NULL)) {
        return NULL;
    }
    return descriptor;
}

static
BOOLEAN
WaitStopOrRetry(
    _In_ HANDLE StopEvent,
    _In_ ULONG RetryMs
    )
{
    ULONG delay = (RetryMs != 0) ? RetryMs : LINK_RETRY_MS_DEFAULT;

    return (WaitForSingleObject(StopEvent, delay) == 0);
}

static
BOOLEAN
IssueRead(
    _In_ HANDLE Pipe,
    _Inout_ OVERLAPPED* Overlapped,
    _In_ HANDLE Event,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ DWORD Length
    )
{
    BOOL ok;

    ZeroMemory(Overlapped, sizeof(*Overlapped));
    Overlapped->hEvent = Event;
    ResetEvent(Event);

    ok = ReadFile(Pipe, Buffer, Length, NULL, Overlapped);
    if (ok) {
        //
        // Completed synchronously; signal the event so the wait loop
        // picks it up and collects the byte count.
        //
        SetEvent(Event);
        return TRUE;
    }

    if (GetLastError() == ERROR_IO_PENDING) {
        return TRUE;
    }
    return FALSE;
}

static
VOID
CancelPendingRead(
    _In_ HANDLE Pipe,
    _Inout_ OVERLAPPED* Overlapped
    )
{
    DWORD bytes = 0;

    if (Pipe == NULL || Pipe == INVALID_HANDLE_VALUE) {
        return;
    }
    CancelIoEx(Pipe, Overlapped);
    GetOverlappedResult(Pipe, Overlapped, &bytes, TRUE);
}

static
BOOL
WriteOverlapped(
    _In_ PLINK Link,
    _In_ HANDLE Pipe,
    _In_reads_bytes_(Length) const BYTE* Data,
    _In_ DWORD Length,
    _In_ DWORD TimeoutMs,
    _Out_ DWORD* Written
    )
{
    OVERLAPPED overlapped;
    DWORD written = 0;
    BOOL ok;

    ZeroMemory(&overlapped, sizeof(overlapped));
    overlapped.hEvent = Link->WriteEvent;
    ResetEvent(Link->WriteEvent);

    ok = WriteFile(Pipe, Data, Length, &written, &overlapped);
    if (!ok) {
        DWORD error = GetLastError();

        if (error != ERROR_IO_PENDING) {
            return FALSE;
        }
        if (WaitForSingleObject(Link->WriteEvent, TimeoutMs) != 0) {
            CancelIoEx(Pipe, &overlapped);
            GetOverlappedResult(Pipe, &overlapped, &written, TRUE);
            return FALSE;
        }
        if (!GetOverlappedResult(Pipe, &overlapped, &written, FALSE)) {
            return FALSE;
        }
    }

    *Written = written;
    return TRUE;
}

static
BOOL
ConnectServerPipe(
    _In_ HANDLE Pipe,
    _In_ HANDLE StopEvent
    )
{
    OVERLAPPED overlapped;
    HANDLE event;
    DWORD error;
    DWORD bytes = 0;
    BOOL ok;

    event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (event == NULL) {
        return FALSE;
    }

    ZeroMemory(&overlapped, sizeof(overlapped));
    overlapped.hEvent = event;

    ok = ConnectNamedPipe(Pipe, &overlapped);
    if (!ok) {
        error = GetLastError();
        if (error == ERROR_PIPE_CONNECTED) {
            ok = TRUE;
        }
        else if (error == ERROR_IO_PENDING) {
            HANDLE waits[2];
            DWORD wait;

            waits[0] = StopEvent;
            waits[1] = event;
            wait = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (wait == 0) {
                CancelIoEx(Pipe, &overlapped);
                GetOverlappedResult(Pipe, &overlapped, &bytes, TRUE);
                ok = FALSE;
            }
            else {
                ok = GetOverlappedResult(Pipe, &overlapped, &bytes, FALSE);
            }
        }
        else {
            ok = FALSE;
        }
    }

    CloseHandle(event);
    return ok;
}

static
VOID
PublishDataPipe(
    _In_ PLINK Link,
    _In_ HANDLE Pipe
    )
{
    EnterCriticalSection(&Link->SendLock);
    Link->DataPipe = Pipe;
    LeaveCriticalSection(&Link->SendLock);
}

static
VOID
CloseDataPipe(
    _In_ PLINK Link
    )
{
    EnterCriticalSection(&Link->SendLock);
    if (Link->DataPipe != NULL && Link->DataPipe != INVALID_HANDLE_VALUE) {
        CloseHandle(Link->DataPipe);
    }
    Link->DataPipe = INVALID_HANDLE_VALUE;
    LeaveCriticalSection(&Link->SendLock);
}

static
VOID
PublishCtrlPipe(
    _In_ PLINK Link,
    _In_ HANDLE Pipe
    )
{
    EnterCriticalSection(&Link->SendLock);
    Link->CtrlPipe = Pipe;
    LeaveCriticalSection(&Link->SendLock);
}

static
VOID
CloseCtrlPipe(
    _In_ PLINK Link
    )
{
    EnterCriticalSection(&Link->SendLock);
    if (Link->CtrlPipe != NULL && Link->CtrlPipe != INVALID_HANDLE_VALUE) {
        CloseHandle(Link->CtrlPipe);
    }
    Link->CtrlPipe = INVALID_HANDLE_VALUE;
    LeaveCriticalSection(&Link->SendLock);
}

static
BOOL
OpenDataPipe(
    _In_ PLINK Link
    )
{
    WCHAR name[256];
    PSECURITY_DESCRIPTOR descriptor;
    SECURITY_ATTRIBUTES security;
    HANDLE pipe = INVALID_HANDLE_VALUE;

    BuildPipeName(Link, FALSE, name, ARRAYSIZE(name));

    if (Link->Side == 0) {
        descriptor = CreatePipeSecurityDescriptor();
        if (descriptor == NULL) {
            LINK_LOG("link: failed to create security descriptor");
            return FALSE;
        }
        security.nLength = sizeof(security);
        security.lpSecurityDescriptor = descriptor;
        security.bInheritHandle = FALSE;

        pipe = CreateNamedPipeW(
            name,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            1,
            LINK_PIPE_BUFFER_SIZE,
            LINK_PIPE_BUFFER_SIZE,
            0,
            &security);
        LocalFree(descriptor);

        if (pipe == INVALID_HANDLE_VALUE) {
            LINK_LOG("link: data CreateNamedPipe failed (%u)", GetLastError());
            return FALSE;
        }
        if (!ConnectServerPipe(pipe, Link->StopEvent)) {
            CloseHandle(pipe);
            return FALSE;
        }
    }
    else {
        for (;;) {
            DWORD error;

            pipe = CreateFileW(
                name,
                GENERIC_READ | GENERIC_WRITE,
                0,
                NULL,
                OPEN_EXISTING,
                FILE_FLAG_OVERLAPPED,
                NULL);
            if (pipe != INVALID_HANDLE_VALUE) {
                break;
            }
            error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY) {
                LINK_LOG("link: data pipe open failed (%u)", error);
                return FALSE;
            }
            if (WaitStopOrRetry(Link->StopEvent, Link->RetryMs)) {
                return FALSE;
            }
        }
    }

    PublishDataPipe(Link, pipe);
    return TRUE;
}

static
BOOL
OpenCtrlPipe(
    _In_ PLINK Link
    )
{
    WCHAR name[256];
    PSECURITY_DESCRIPTOR descriptor;
    SECURITY_ATTRIBUTES security;
    HANDLE pipe = INVALID_HANDLE_VALUE;

    BuildPipeName(Link, TRUE, name, ARRAYSIZE(name));

    if (Link->Side == 0) {
        descriptor = CreatePipeSecurityDescriptor();
        if (descriptor == NULL) {
            return FALSE;
        }
        security.nLength = sizeof(security);
        security.lpSecurityDescriptor = descriptor;
        security.bInheritHandle = FALSE;

        pipe = CreateNamedPipeW(
            name,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            1,
            LINK_PIPE_BUFFER_SIZE,
            LINK_PIPE_BUFFER_SIZE,
            0,
            &security);
        LocalFree(descriptor);

        if (pipe == INVALID_HANDLE_VALUE) {
            LINK_LOG("link: ctrl CreateNamedPipe failed (%u)", GetLastError());
            return FALSE;
        }
        if (!ConnectServerPipe(pipe, Link->CtrlStopEvent)) {
            CloseHandle(pipe);
            return FALSE;
        }
    }
    else {
        for (;;) {
            DWORD error;
            DWORD mode = PIPE_READMODE_MESSAGE;

            pipe = CreateFileW(
                name,
                GENERIC_READ | GENERIC_WRITE,
                0,
                NULL,
                OPEN_EXISTING,
                FILE_FLAG_OVERLAPPED,
                NULL);
            if (pipe != INVALID_HANDLE_VALUE) {
                SetNamedPipeHandleState(pipe, &mode, NULL, NULL);
                break;
            }
            error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY) {
                LINK_LOG("link: ctrl pipe open failed (%u)", error);
                return FALSE;
            }
            if (WaitStopOrRetry(Link->CtrlStopEvent, Link->RetryMs)) {
                return FALSE;
            }
        }
    }

    PublishCtrlPipe(Link, pipe);
    return TRUE;
}

static
DWORD
WINAPI
LinkThread(
    _In_ LPVOID Parameter
    )
{
    PLINK link = (PLINK)Parameter;

    for (;;) {
        BOOLEAN pending = FALSE;

        if (InterlockedCompareExchange(&link->Stopping, 0, 0) != 0) {
            break;
        }

        if (!OpenDataPipe(link)) {
            if (WaitStopOrRetry(link->StopEvent, link->RetryMs)) {
                break;
            }
            continue;
        }

        InterlockedExchange(&link->Connected, 1);
        LINK_LOG("link: data connected (side %u)", link->Side);

        if (link->OnStateChange != NULL) {
            link->OnStateChange(link->CallbackContext, TRUE);
        }

        pending = IssueRead(link->DataPipe,
                            &link->DataReadOv,
                            link->DataReadEvent,
                            link->DataReadBuf,
                            sizeof(link->DataReadBuf));

        while (pending) {
            HANDLE waits[2];
            DWORD wait;

            waits[0] = link->StopEvent;
            waits[1] = link->DataReadEvent;
            wait = WaitForMultipleObjects(2, waits, FALSE, INFINITE);

            if (wait == 0) {
                CancelPendingRead(link->DataPipe, &link->DataReadOv);
                pending = FALSE;
                break;
            }
            else if (wait == 0 + 1) {
                DWORD bytes = 0;

                pending = FALSE;
                if (!GetOverlappedResult(link->DataPipe,
                                         &link->DataReadOv,
                                         &bytes,
                                         FALSE) ||
                    bytes == 0) {
                    break;
                }
                if (link->OnReceive != NULL) {
                    link->OnReceive(link->CallbackContext,
                                    link->DataReadBuf,
                                    bytes);
                }
                pending = IssueRead(link->DataPipe,
                                    &link->DataReadOv,
                                    link->DataReadEvent,
                                    link->DataReadBuf,
                                    sizeof(link->DataReadBuf));
            }
            else {
                break;
            }
        }

        InterlockedExchange(&link->Connected, 0);
        CloseDataPipe(link);

        LINK_LOG("link: data disconnected (side %u)", link->Side);
        if (link->OnStateChange != NULL) {
            link->OnStateChange(link->CallbackContext, FALSE);
        }

        if (WaitStopOrRetry(link->StopEvent, link->RetryMs)) {
            break;
        }
    }

    return 0;
}

static
BOOL
SendCtrlMessageLocked(
    _In_ PLINK Link,
    _In_ const LINK_CTRL_MSG* State
    )
{
    LINK_CTRL_MSG message;
    DWORD written = 0;
    BOOL ok;

    //
    // Caller holds SendLock and CtrlPipe is valid.
    //
    LinkCopy(&message, State, sizeof(message));
    Link->Sequence++;
    message.Magic = LINK_CTRL_MAGIC;
    message.Version = LINK_CTRL_VERSION;
    message.Size = sizeof(LINK_CTRL_MSG);
    message.Side = Link->Side;
    message.Sequence = Link->Sequence;

    ok = WriteOverlapped(Link,
                         Link->CtrlPipe,
                         (const BYTE*)&message,
                         sizeof(message),
                         500,
                         &written);
    if (!ok || written != sizeof(message)) {
        //
        // Break the control pipe read so the ctrl thread reconnects.
        // Do not touch the data pipe: flow-control channel failure must
        // not interrupt the data stream.
        //
        CancelIoEx(Link->CtrlPipe, NULL);
        return FALSE;
    }
    return TRUE;
}

static
VOID
SendStoredLocalState(
    _In_ PLINK Link
    )
{
    LINK_CTRL_MSG state;
    BOOLEAN valid;

    EnterCriticalSection(&Link->StateLock);
    valid = Link->LocalStateValid;
    if (valid) {
        state = Link->LocalState;
    }
    LeaveCriticalSection(&Link->StateLock);

    if (!valid) {
        return;
    }

    EnterCriticalSection(&Link->SendLock);
    if (Link->CtrlPipe != NULL && Link->CtrlPipe != INVALID_HANDLE_VALUE) {
        SendCtrlMessageLocked(Link, &state);
    }
    LeaveCriticalSection(&Link->SendLock);
}

static
DWORD
WINAPI
CtrlThread(
    _In_ LPVOID Parameter
    )
{
    PLINK link = (PLINK)Parameter;

    for (;;) {
        BOOLEAN pending = FALSE;

        if (InterlockedCompareExchange(&link->Stopping, 0, 0) != 0) {
            break;
        }
        if (WaitForSingleObject(link->CtrlStopEvent, 0) == 0) {
            break;
        }

        if (!OpenCtrlPipe(link)) {
            if (WaitStopOrRetry(link->CtrlStopEvent, link->RetryMs)) {
                break;
            }
            continue;
        }

        LINK_LOG("link: control connected (side %u)", link->Side);

        SendStoredLocalState(link);

        pending = IssueRead(link->CtrlPipe,
                            &link->CtrlReadOv,
                            link->CtrlReadEvent,
                            link->CtrlReadBuf,
                            sizeof(link->CtrlReadBuf));

        while (pending) {
            HANDLE waits[2];
            DWORD wait;

            waits[0] = link->CtrlStopEvent;
            waits[1] = link->CtrlReadEvent;
            wait = WaitForMultipleObjects(2, waits, FALSE, INFINITE);

            if (wait == 0) {
                CancelPendingRead(link->CtrlPipe, &link->CtrlReadOv);
                pending = FALSE;
                break;
            }
            else if (wait == 0 + 1) {
                DWORD bytes = 0;

                pending = FALSE;
                if (!GetOverlappedResult(link->CtrlPipe,
                                         &link->CtrlReadOv,
                                         &bytes,
                                         FALSE) ||
                    bytes == 0) {
                    break;
                }
                if (bytes >= sizeof(LINK_CTRL_MSG)) {
                    LINK_CTRL_MSG message;

                    LinkCopy(&message, link->CtrlReadBuf, sizeof(message));
                    if (message.Magic == LINK_CTRL_MAGIC &&
                        message.Version == LINK_CTRL_VERSION &&
                        message.Size == sizeof(LINK_CTRL_MSG)) {
                        EnterCriticalSection(&link->StateLock);
                        link->PeerState = message;
                        link->PeerStateValid = TRUE;
                        LeaveCriticalSection(&link->StateLock);

                        if (link->OnControl != NULL) {
                            link->OnControl(link->CallbackContext, &message);
                        }
                    }
                }
                pending = IssueRead(link->CtrlPipe,
                                    &link->CtrlReadOv,
                                    link->CtrlReadEvent,
                                    link->CtrlReadBuf,
                                    sizeof(link->CtrlReadBuf));
            }
            else {
                break;
            }
        }

        CloseCtrlPipe(link);
        EnterCriticalSection(&link->StateLock);
        link->PeerStateValid = FALSE;
        LeaveCriticalSection(&link->StateLock);

        if (InterlockedCompareExchange(&link->Stopping, 0, 0) != 0 ||
            WaitForSingleObject(link->CtrlStopEvent, 0) == 0) {
            break;
        }

        //
        // Tell the driver the peer's modem lines are gone (control channel
        // dropped while flow control is still enabled).
        //
        if (link->OnControl != NULL) {
            LINK_CTRL_MSG zero;

            ZeroMemory(&zero, sizeof(zero));
            link->OnControl(link->CallbackContext, &zero);
        }

        if (WaitStopOrRetry(link->CtrlStopEvent, link->RetryMs)) {
            break;
        }
    }

    return 0;
}

static
VOID
StopCtrlThread(
    _In_ PLINK Link
    )
{
    if (Link->CtrlThread == NULL) {
        CloseCtrlPipe(Link);
        return;
    }

    if (Link->CtrlStopEvent != NULL) {
        SetEvent(Link->CtrlStopEvent);
    }

    if (WaitForSingleObject(Link->CtrlThread, 5000) != 0) {
        EnterCriticalSection(&Link->SendLock);
        if (Link->CtrlPipe != NULL && Link->CtrlPipe != INVALID_HANDLE_VALUE) {
            CancelIoEx(Link->CtrlPipe, NULL);
        }
        LeaveCriticalSection(&Link->SendLock);
        WaitForSingleObject(Link->CtrlThread, 2000);
    }
    CloseHandle(Link->CtrlThread);
    Link->CtrlThread = NULL;

    CloseCtrlPipe(Link);

    EnterCriticalSection(&Link->StateLock);
    Link->PeerStateValid = FALSE;
    LeaveCriticalSection(&Link->StateLock);
}

VOID
LinkInit(
    _Out_ PLINK Link
    )
{
    ZeroMemory(Link, sizeof(*Link));
    Link->DataPipe = INVALID_HANDLE_VALUE;
    Link->CtrlPipe = INVALID_HANDLE_VALUE;
}

BOOL
LinkStart(
    _Inout_ PLINK Link,
    _In_ PCWSTR PairName,
    _In_ ULONG Side,
    _In_ ULONG RetryMs,
    _In_ PFN_LINK_RX OnReceive,
    _In_opt_ PFN_LINK_STATE OnStateChange,
    _In_opt_ PFN_LINK_CONTROL OnControl,
    _In_opt_ PVOID Context
    )
{
    size_t length;

    if (Link->Started || Side > 1 || PairName == NULL || PairName[0] == L'\0') {
        return FALSE;
    }

    LinkInit(Link);

    InitializeCriticalSection(&Link->SendLock);
    InitializeCriticalSection(&Link->StateLock);

    Link->StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    Link->DataReadEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    Link->CtrlReadEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    Link->WriteEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    Link->CtrlStopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (Link->StopEvent == NULL ||
        Link->DataReadEvent == NULL ||
        Link->CtrlReadEvent == NULL ||
        Link->WriteEvent == NULL ||
        Link->CtrlStopEvent == NULL) {
        goto Error;
    }

    length = wcslen(PairName);
    if (length >= LINK_PAIR_NAME_CHARS) {
        length = LINK_PAIR_NAME_CHARS - 1;
    }
    wcsncpy_s(Link->PairName, LINK_PAIR_NAME_CHARS, PairName, length);
    Link->PairName[length] = L'\0';
    Link->Side = Side;
    Link->RetryMs = (RetryMs != 0) ? RetryMs : LINK_RETRY_MS_DEFAULT;
    Link->OnReceive = OnReceive;
    Link->OnStateChange = OnStateChange;
    Link->OnControl = OnControl;
    Link->CallbackContext = Context;

    InterlockedExchange(&Link->Connected, 0);
    InterlockedExchange(&Link->Stopping, 0);
    InterlockedExchange(&Link->FlowControlEnabled, 0);
    Link->Started = TRUE;

    Link->Thread = CreateThread(NULL, 0, LinkThread, Link, 0, NULL);
    if (Link->Thread == NULL) {
        Link->Started = FALSE;
        goto Error;
    }

    return TRUE;

Error:
    if (Link->StopEvent != NULL) {
        CloseHandle(Link->StopEvent);
    }
    if (Link->DataReadEvent != NULL) {
        CloseHandle(Link->DataReadEvent);
    }
    if (Link->CtrlReadEvent != NULL) {
        CloseHandle(Link->CtrlReadEvent);
    }
    if (Link->WriteEvent != NULL) {
        CloseHandle(Link->WriteEvent);
    }
    if (Link->CtrlStopEvent != NULL) {
        CloseHandle(Link->CtrlStopEvent);
    }
    DeleteCriticalSection(&Link->SendLock);
    DeleteCriticalSection(&Link->StateLock);
    LinkInit(Link);
    return FALSE;
}

VOID
LinkStop(
    _Inout_ PLINK Link
    )
{
    if (!Link->Started) {
        return;
    }

    InterlockedExchange(&Link->Stopping, 1);

    //
    // Stop the optional control channel first, then the data channel.
    //
    StopCtrlThread(Link);

    if (Link->StopEvent != NULL) {
        SetEvent(Link->StopEvent);
    }

    if (Link->Thread != NULL) {
        if (WaitForSingleObject(Link->Thread, 5000) != 0) {
            EnterCriticalSection(&Link->SendLock);
            if (Link->DataPipe != NULL && Link->DataPipe != INVALID_HANDLE_VALUE) {
                CancelIoEx(Link->DataPipe, NULL);
            }
            LeaveCriticalSection(&Link->SendLock);
            WaitForSingleObject(Link->Thread, 2000);
        }
        CloseHandle(Link->Thread);
        Link->Thread = NULL;
    }

    CloseDataPipe(Link);

    if (Link->StopEvent != NULL) {
        CloseHandle(Link->StopEvent);
        Link->StopEvent = NULL;
    }
    if (Link->DataReadEvent != NULL) {
        CloseHandle(Link->DataReadEvent);
        Link->DataReadEvent = NULL;
    }
    if (Link->CtrlReadEvent != NULL) {
        CloseHandle(Link->CtrlReadEvent);
        Link->CtrlReadEvent = NULL;
    }
    if (Link->WriteEvent != NULL) {
        CloseHandle(Link->WriteEvent);
        Link->WriteEvent = NULL;
    }
    if (Link->CtrlStopEvent != NULL) {
        CloseHandle(Link->CtrlStopEvent);
        Link->CtrlStopEvent = NULL;
    }

    InterlockedExchange(&Link->Connected, 0);
    InterlockedExchange(&Link->FlowControlEnabled, 0);
    DeleteCriticalSection(&Link->SendLock);
    DeleteCriticalSection(&Link->StateLock);
    Link->Started = FALSE;
}

VOID
LinkSetFlowControl(
    _Inout_ PLINK Link,
    _In_ BOOLEAN Enable
    )
{
    BOOLEAN current = (InterlockedCompareExchange(&Link->FlowControlEnabled, 0, 0) != 0);

    if (Enable == current) {
        return;
    }
    if (!Link->Started) {
        InterlockedExchange(&Link->FlowControlEnabled, Enable ? 1 : 0);
        return;
    }

    if (Enable) {
        InterlockedExchange(&Link->FlowControlEnabled, 1);
        ResetEvent(Link->CtrlStopEvent);
        Link->CtrlThread = CreateThread(NULL, 0, CtrlThread, Link, 0, NULL);
        if (Link->CtrlThread == NULL) {
            InterlockedExchange(&Link->FlowControlEnabled, 0);
            LINK_LOG("link: failed to start control thread");
        }
    }
    else {
        InterlockedExchange(&Link->FlowControlEnabled, 0);
        StopCtrlThread(Link);
    }
}

BOOLEAN
LinkIsFlowControlEnabled(
    _In_ PLINK Link
    )
{
    return (InterlockedCompareExchange(&Link->FlowControlEnabled, 0, 0) != 0);
}

ULONG
LinkSend(
    _Inout_ PLINK Link,
    _In_reads_bytes_(Length) const BYTE* Data,
    _In_ ULONG Length
    )
{
    ULONG total = 0;
    BOOLEAN abort = FALSE;

    if (!Link->Started || Data == NULL || Length == 0) {
        return 0;
    }
    if (!LinkIsConnected(Link)) {
        return 0;
    }

    EnterCriticalSection(&Link->SendLock);
    if (!LinkIsConnected(Link) ||
        Link->DataPipe == NULL ||
        Link->DataPipe == INVALID_HANDLE_VALUE) {
        LeaveCriticalSection(&Link->SendLock);
        return 0;
    }

    while (total < Length) {
        DWORD chunk = Length - total;
        DWORD written = 0;

        if (chunk > 16384) {
            chunk = 16384;
        }
        if (!WriteOverlapped(Link,
                             Link->DataPipe,
                             Data + total,
                             chunk,
                             2000,
                             &written) ||
            written == 0) {
            abort = TRUE;
            break;
        }
        total += written;
    }

    if (abort) {
        CancelIoEx(Link->DataPipe, NULL);
    }
    LeaveCriticalSection(&Link->SendLock);

    return total;
}

BOOL
LinkUpdateLocalState(
    _Inout_ PLINK Link,
    _In_ const LINK_CTRL_MSG* State
    )
{
    LINK_CTRL_MSG local;
    BOOL sent = FALSE;

    if (!Link->Started || State == NULL) {
        return FALSE;
    }

    LinkCopy(&local, State, sizeof(local));

    EnterCriticalSection(&Link->StateLock);
    Link->LocalState = local;
    Link->LocalStateValid = TRUE;
    LeaveCriticalSection(&Link->StateLock);

    if (!LinkIsFlowControlEnabled(Link)) {
        return FALSE;
    }

    EnterCriticalSection(&Link->SendLock);
    if (Link->CtrlPipe != NULL && Link->CtrlPipe != INVALID_HANDLE_VALUE) {
        sent = SendCtrlMessageLocked(Link, &local);
    }
    LeaveCriticalSection(&Link->SendLock);

    return sent;
}

BOOLEAN
LinkIsConnected(
    _In_ PLINK Link
    )
{
    return (InterlockedCompareExchange(&Link->Connected, 0, 0) != 0);
}

BOOL
LinkGetPeerState(
    _In_ PLINK Link,
    _Out_ LINK_CTRL_MSG* PeerState
    )
{
    BOOL valid;

    if (PeerState == NULL) {
        return FALSE;
    }

    EnterCriticalSection(&Link->StateLock);
    valid = Link->PeerStateValid;
    if (valid) {
        *PeerState = Link->PeerState;
    }
    LeaveCriticalSection(&Link->StateLock);

    return valid;
}
