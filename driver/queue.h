/*++

Copyright (c) Microsoft Corporation, All Rights Reserved

Module Name:

    queue.h

Abstract:

    This file defines the queue callback interface.

Environment:

    Windows Driver Framework

--*/

#pragma once

#include "internal.h"

//
// RX ring buffer size
//
#define DATA_BUFFER_SIZE 16384

#define MAXULONG    0xffffffff

typedef struct _QUEUE_CONTEXT
{
    //
    // Protects RingBuffer, WaitMask, PendingEvents, LastModemStatus.
    //
    WDFWAITLOCK     Lock;

    RING_BUFFER     RingBuffer;
    BYTE            Buffer[DATA_BUFFER_SIZE];

    WDFQUEUE        Queue;              // Default parallel queue
    WDFQUEUE        ReadQueue;          // Manual queue for pending reads
    WDFQUEUE        WaitMaskQueue;      // Manual queue for pending wait-on-mask

    ULONG           WaitMask;
    ULONG           PendingEvents;
    ULONG           LastModemStatus;

    PDEVICE_CONTEXT DeviceContext;

} QUEUE_CONTEXT, *PQUEUE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(QUEUE_CONTEXT, GetQueueContext);

EVT_WDF_IO_QUEUE_IO_READ            EvtIoRead;
EVT_WDF_IO_QUEUE_IO_WRITE           EvtIoWrite;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL  EvtIoDeviceControl;

NTSTATUS
QueueCreate(
    _In_  PDEVICE_CONTEXT   DeviceContext
    );

VOID
QueueReceiveData(
    _In_opt_ PVOID          Context,
    _In_reads_bytes_(Length) const BYTE* Data,
    _In_ ULONG              Length
    );

VOID
QueueStateChange(
    _In_opt_ PVOID          Context,
    _In_ BOOLEAN            Connected
    );

VOID
QueueControlChange(
    _In_opt_ PVOID          Context,
    _In_ const LINK_CTRL_MSG* PeerState
    );

NTSTATUS
QueueProcessGetLineControl(
    _In_  PQUEUE_CONTEXT    QueueContext,
    _In_  WDFREQUEST        Request
    );

NTSTATUS
QueueProcessSetLineControl(
    _In_  PQUEUE_CONTEXT    QueueContext,
    _In_  WDFREQUEST        Request
    );

NTSTATUS
RequestCopyFromBuffer(
    _In_  WDFREQUEST        Request,
    _In_  PVOID             SourceBuffer,
    _In_  size_t            NumBytesToCopyFrom
    );

NTSTATUS
RequestCopyToBuffer(
    _In_  WDFREQUEST        Request,
    _In_  PVOID             DestinationBuffer,
    _In_  size_t            NumBytesToCopyTo
    );
