/*++

Module Name:

    link.h

Abstract:

    User-mode duplex link between the two paired virtual COM port device
    instances (the virtual null-modem cable).

    Data channel (always present):

      * \\.\pipe\VirtualSerial2_<PairName>_data
            Duplex byte-mode pipe carrying the serial data stream.

    Control channel (created/opened only when hardware flow control is
    enabled on this end, i.e. RTS/CTS/DSR/DCD handshake bits are set in
    SERIAL_HANDFLOW; by default flow control is off and no control pipe
    exists):

      * \\.\pipe\VirtualSerial2_<PairName>_ctrl
            Duplex message-mode pipe carrying LINK_CTRL_MSG records
            (DTR/RTS/break/baud/line format) so each end can model the
            null-modem modem lines (peer DTR -> DSR + DCD, peer RTS -> CTS)
            and, later, line-format/parity checks.

    PairSide 0 is the pipe server, PairSide 1 is the pipe client.  Both
    sides automatically reconnect when the peer goes away.

    This module only uses Win32 APIs so it can also be compiled into a
    standalone user-mode test.

--*/

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#define LINK_RETRY_MS_DEFAULT   200
#define LINK_PIPE_BUFFER_SIZE   65536
#define LINK_PAIR_NAME_CHARS    64

#define LINK_CTRL_MAGIC         0x32535643UL   /* 'CVS2' */
#define LINK_CTRL_VERSION       1UL

//
// Optional logging hook (driver routes this to Trace; standalone test
// leaves it as a no-op).
//
#ifndef LINK_LOG
#define LINK_LOG(fmt, ...) ((void)0)
#endif

//
// Control/status record exchanged over the control pipe.
// Parity/StopBits use the same numeric encoding as SERIAL_LINE_CONTROL
// (NO_PARITY/ODD/EVEN/MARK/SPACE, STOP_BIT_1/STOP_BITS_1_5/STOP_BITS_2).
//
typedef struct _LINK_CTRL_MSG
{
    ULONG   Magic;
    ULONG   Version;
    ULONG   Size;
    ULONG   Side;
    ULONG   Sequence;
    ULONG   BaudRate;
    UCHAR   DataBits;
    UCHAR   Parity;
    UCHAR   StopBits;
    UCHAR   Break;
    UCHAR   Dtr;
    UCHAR   Rts;
    UCHAR   Reserved[2];
} LINK_CTRL_MSG, *PLINK_CTRL_MSG;

typedef VOID (*PFN_LINK_RX)(
    _In_opt_ PVOID Context,
    _In_reads_bytes_(Length) const BYTE* Data,
    _In_ ULONG Length
    );

typedef VOID (*PFN_LINK_STATE)(
    _In_opt_ PVOID Context,
    _In_ BOOLEAN Connected
    );

typedef VOID (*PFN_LINK_CONTROL)(
    _In_opt_ PVOID Context,
    _In_ const LINK_CTRL_MSG* PeerState
    );

typedef struct _LINK
{
    CRITICAL_SECTION    SendLock;       /* serializes writes + handle close */
    CRITICAL_SECTION    StateLock;      /* protects PeerState/LocalState */

    HANDLE              StopEvent;      /* data thread stop, manual reset */
    HANDLE              Thread;
    HANDLE              DataReadEvent;  /* manual reset, overlapped read */
    HANDLE              CtrlReadEvent;  /* manual reset, overlapped read */
    HANDLE              WriteEvent;     /* manual reset, overlapped write */

    HANDLE              DataPipe;       /* guarded by SendLock */
    HANDLE              CtrlPipe;       /* guarded by SendLock */

    OVERLAPPED          DataReadOv;
    OVERLAPPED          CtrlReadOv;
    BYTE                DataReadBuf[4096];
    BYTE                CtrlReadBuf[sizeof(LINK_CTRL_MSG) + 16];

    //
    // Control channel thread (only running while flow control is enabled).
    //
    HANDLE              CtrlStopEvent;  /* manual reset */
    HANDLE              CtrlThread;
    volatile LONG       FlowControlEnabled;

    WCHAR               PairName[LINK_PAIR_NAME_CHARS];
    ULONG               Side;           /* 0 = server, 1 = client */
    ULONG               RetryMs;

    PFN_LINK_RX         OnReceive;
    PFN_LINK_STATE      OnStateChange;
    PFN_LINK_CONTROL    OnControl;
    PVOID               CallbackContext;

    LINK_CTRL_MSG       LocalState;
    BOOLEAN             LocalStateValid;
    LINK_CTRL_MSG       PeerState;
    BOOLEAN             PeerStateValid;

    ULONG               Sequence;
    BOOLEAN             Started;
    volatile LONG       Connected;
    volatile LONG       Stopping;
} LINK, *PLINK;

VOID
LinkInit(
    _Out_ PLINK Link
    );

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
    );

VOID
LinkStop(
    _Inout_ PLINK Link
    );

//
// Enable/disable the control channel (hardware flow control).  Default is
// disabled: only the data pipe exists.  Enabling starts the control-pipe
// thread (server creates the pipe, client connects); disabling stops it and
// closes the control pipe.
//
VOID
LinkSetFlowControl(
    _Inout_ PLINK Link,
    _In_ BOOLEAN Enable
    );

BOOLEAN
LinkIsFlowControlEnabled(
    _In_ PLINK Link
    );

//
// Send bytes over the data pipe.  Returns bytes written (0 if not connected).
//
ULONG
LinkSend(
    _Inout_ PLINK Link,
    _In_reads_bytes_(Length) const BYTE* Data,
    _In_ ULONG Length
    );

//
// Store this end's serial/modem state and, if the control channel is
// connected, send it to the peer immediately.  Safe to call when flow
// control is disabled (the state is just remembered and will be sent when
// the control channel is enabled and connects).
//
BOOL
LinkUpdateLocalState(
    _Inout_ PLINK Link,
    _In_ const LINK_CTRL_MSG* State
    );

BOOLEAN
LinkIsConnected(
    _In_ PLINK Link
    );

//
// Returns the last control record received from the peer (FALSE if none).
//
BOOL
LinkGetPeerState(
    _In_ PLINK Link,
    _Out_ LINK_CTRL_MSG* PeerState
    );
