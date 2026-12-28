/*++

Module Name:

    link_test.c

Abstract:

    Standalone user-mode test of the two-pipe link module (driver/link.c):
    starts both sides (0 = server, 1 = client) in one process, verifies the
    data pipe in both directions, the optional control pipe (flow control
    enabled/disabled), and a larger transfer.

    Runs without installing the driver.

--*/

#include "link.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static CRITICAL_SECTION g_lock;
static BYTE g_rx0[300000];
static BYTE g_rx1[300000];
static DWORD g_rx0Len = 0;
static DWORD g_rx1Len = 0;
static volatile LONG g_conn0 = 0;
static volatile LONG g_conn1 = 0;
static LINK_CTRL_MSG g_peer0;
static LINK_CTRL_MSG g_peer1;
static volatile LONG g_peer0Valid = 0;
static volatile LONG g_peer1Valid = 0;

static void
OnRx0(PVOID Context, const BYTE* Data, ULONG Length)
{
    UNREFERENCED_PARAMETER(Context);
    EnterCriticalSection(&g_lock);
    if (g_rx0Len + Length <= sizeof(g_rx0)) {
        memcpy(g_rx0 + g_rx0Len, Data, Length);
        g_rx0Len += Length;
    }
    LeaveCriticalSection(&g_lock);
}

static void
OnRx1(PVOID Context, const BYTE* Data, ULONG Length)
{
    UNREFERENCED_PARAMETER(Context);
    EnterCriticalSection(&g_lock);
    if (g_rx1Len + Length <= sizeof(g_rx1)) {
        memcpy(g_rx1 + g_rx1Len, Data, Length);
        g_rx1Len += Length;
    }
    LeaveCriticalSection(&g_lock);
}

static void
OnState0(PVOID Context, BOOLEAN Connected)
{
    UNREFERENCED_PARAMETER(Context);
    InterlockedExchange(&g_conn0, Connected ? 1 : 0);
}

static void
OnState1(PVOID Context, BOOLEAN Connected)
{
    UNREFERENCED_PARAMETER(Context);
    InterlockedExchange(&g_conn1, Connected ? 1 : 0);
}

static void
OnCtrl0(PVOID Context, const LINK_CTRL_MSG* PeerState)
{
    UNREFERENCED_PARAMETER(Context);
    EnterCriticalSection(&g_lock);
    g_peer0 = *PeerState;
    LeaveCriticalSection(&g_lock);
    InterlockedExchange(&g_peer0Valid, 1);
}

static void
OnCtrl1(PVOID Context, const LINK_CTRL_MSG* PeerState)
{
    UNREFERENCED_PARAMETER(Context);
    EnterCriticalSection(&g_lock);
    g_peer1 = *PeerState;
    LeaveCriticalSection(&g_lock);
    InterlockedExchange(&g_peer1Valid, 1);
}

static BOOL
WaitFor(
    volatile LONG* Flag,
    LONG Value,
    DWORD TimeoutMs
    )
{
    ULONGLONG start = GetTickCount64();
    while ((GetTickCount64() - start) < TimeoutMs) {
        if (InterlockedCompareExchange(Flag, 0, 0) == Value) {
            return TRUE;
        }
        Sleep(10);
    }
    return (InterlockedCompareExchange(Flag, 0, 0) == Value);
}

static BOOL
WaitForRx(
    DWORD* Len,
    DWORD Need,
    DWORD TimeoutMs
    )
{
    ULONGLONG start = GetTickCount64();
    while ((GetTickCount64() - start) < TimeoutMs) {
        DWORD len;
        EnterCriticalSection(&g_lock);
        len = *Len;
        LeaveCriticalSection(&g_lock);
        if (len >= Need) {
            return TRUE;
        }
        Sleep(10);
    }
    return FALSE;
}

static void
ResetBuffers(void)
{
    EnterCriticalSection(&g_lock);
    g_rx0Len = 0;
    g_rx1Len = 0;
    LeaveCriticalSection(&g_lock);
    InterlockedExchange(&g_peer0Valid, 0);
    InterlockedExchange(&g_peer1Valid, 0);
}

int
wmain(void)
{
    LINK link0;
    LINK link1;
    WCHAR pairName[64];
    LINK_CTRL_MSG state;
    LINK_CTRL_MSG peer;
    BOOL pass = TRUE;
    DWORD i;
    DWORD sent;
    BYTE small[95];
    BYTE big[100000];

    InitializeCriticalSection(&g_lock);

    _snwprintf_s(pairName, ARRAYSIZE(pairName), _TRUNCATE,
                 L"linktest_%lu", GetCurrentProcessId());

    LinkInit(&link0);
    LinkInit(&link1);

    if (!LinkStart(&link0, pairName, 0, 50, OnRx0, OnState0, OnCtrl0, NULL) ||
        !LinkStart(&link1, pairName, 1, 50, OnRx1, OnState1, OnCtrl1, NULL)) {
        fwprintf(stderr, L"FAIL: LinkStart\n");
        return 1;
    }

    if (!WaitFor(&g_conn0, 1, 3000) || !WaitFor(&g_conn1, 1, 3000)) {
        fwprintf(stderr, L"FAIL: data pipe did not connect (conn0=%ld conn1=%ld)\n",
                 g_conn0, g_conn1);
        LinkStop(&link1);
        LinkStop(&link0);
        return 1;
    }
    wprintf(L"data pipe connected: OK\n");

    for (i = 0; i < sizeof(small); i++) {
        small[i] = (BYTE)(0x20 + i);
    }
    ResetBuffers();
    sent = LinkSend(&link0, small, sizeof(small));
    if (sent != sizeof(small) || !WaitForRx(&g_rx1Len, sizeof(small), 2000)) {
        fwprintf(stderr, L"FAIL: side0->side1 send (sent=%lu rx=%lu)\n", sent, g_rx1Len);
        pass = FALSE;
    }
    else if (memcmp(small, g_rx1, sizeof(small)) != 0) {
        fwprintf(stderr, L"FAIL: side0->side1 data mismatch\n");
        pass = FALSE;
    }
    else {
        wprintf(L"side0->side1 95 bytes: OK\n");
    }

    ResetBuffers();
    sent = LinkSend(&link1, small, sizeof(small));
    if (sent != sizeof(small) || !WaitForRx(&g_rx0Len, sizeof(small), 2000)) {
        fwprintf(stderr, L"FAIL: side1->side0 send (sent=%lu rx=%lu)\n", sent, g_rx0Len);
        pass = FALSE;
    }
    else if (memcmp(small, g_rx0, sizeof(small)) != 0) {
        fwprintf(stderr, L"FAIL: side1->side0 data mismatch\n");
        pass = FALSE;
    }
    else {
        wprintf(L"side1->side0 95 bytes: OK\n");
    }

    //
    // Larger transfer (bigger than the pipe buffer): receiver thread must
    // drain while LinkSend writes.
    //
    for (i = 0; i < sizeof(big); i++) {
        big[i] = (BYTE)(i * 7 + 3);
    }
    ResetBuffers();
    sent = LinkSend(&link0, big, sizeof(big));
    if (sent != sizeof(big) || !WaitForRx(&g_rx1Len, sizeof(big), 5000)) {
        fwprintf(stderr, L"FAIL: big send (sent=%lu rx=%lu)\n", sent, g_rx1Len);
        pass = FALSE;
    }
    else if (memcmp(big, g_rx1, sizeof(big)) != 0) {
        fwprintf(stderr, L"FAIL: big data mismatch\n");
        pass = FALSE;
    }
    else {
        wprintf(L"side0->side1 100000 bytes: OK\n");
    }

    //
    // Control pipe: default off (no second pipe), then enabled on both
    // sides; state from side 0 must arrive at side 1.
    //
    wprintf(L"flow control initially %s\n",
            LinkIsFlowControlEnabled(&link0) ? L"ON (unexpected)" : L"off (as expected)");

    ResetBuffers();
    LinkSetFlowControl(&link0, TRUE);
    LinkSetFlowControl(&link1, TRUE);
    ZeroMemory(&state, sizeof(state));
    state.Dtr = 1;
    state.Rts = 1;
    state.BaudRate = 115200;
    state.DataBits = 8;
    LinkUpdateLocalState(&link0, &state);

    if (!WaitFor(&g_peer1Valid, 1, 3000)) {
        fwprintf(stderr, L"FAIL: control state not received by side1\n");
        pass = FALSE;
    }
    else {
        EnterCriticalSection(&g_lock);
        peer = g_peer1;
        LeaveCriticalSection(&g_lock);
        if (peer.Dtr != 1 || peer.Rts != 1 || peer.BaudRate != 115200) {
            fwprintf(stderr, L"FAIL: control state mismatch (dtr=%u rts=%u baud=%lu)\n",
                     peer.Dtr, peer.Rts, peer.BaudRate);
            pass = FALSE;
        }
        else {
            wprintf(L"control pipe state side0->side1: OK\n");
        }
    }

    //
    // Data must still flow while flow control/control pipe is enabled.
    //
    ResetBuffers();
    sent = LinkSend(&link1, small, sizeof(small));
    if (sent != sizeof(small) || !WaitForRx(&g_rx0Len, sizeof(small), 2000) ||
        memcmp(small, g_rx0, sizeof(small)) != 0) {
        fwprintf(stderr, L"FAIL: data with flow control enabled\n");
        pass = FALSE;
    }
    else {
        wprintf(L"data with control pipe enabled: OK\n");
    }

    //
    // Disable flow control again; data must keep flowing.
    //
    LinkSetFlowControl(&link0, FALSE);
    LinkSetFlowControl(&link1, FALSE);
    ResetBuffers();
    sent = LinkSend(&link0, small, sizeof(small));
    if (sent != sizeof(small) || !WaitForRx(&g_rx1Len, sizeof(small), 2000) ||
        memcmp(small, g_rx1, sizeof(small)) != 0) {
        fwprintf(stderr, L"FAIL: data after disabling flow control\n");
        pass = FALSE;
    }
    else {
        wprintf(L"data after disabling control pipe: OK\n");
    }

    LinkStop(&link1);
    LinkStop(&link0);
    DeleteCriticalSection(&g_lock);

    wprintf(L"%ls\n", pass ? L"LINK_TEST PASS" : L"LINK_TEST FAIL");
    return pass ? 0 : 1;
}
