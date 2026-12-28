/*++

Copyright (c) Microsoft Corporation, All Rights Reserved

Module Name:

    Queue.c

Abstract:

    This file implements the I/O queue interface and performs
    the read/write/ioctl operations for the virtual null-modem COM port.

Environment:

    Windows Driver Framework

--*/


#include "internal.h"

NTSTATUS
RequestCopyFromBuffer(
    _In_  WDFREQUEST        Request,
    _In_  PVOID             SourceBuffer,
    _In_  size_t            NumBytesToCopyFrom
    )
{
    NTSTATUS                status;
    WDFMEMORY               memory;

    status = WdfRequestRetrieveOutputMemory(Request, &memory);
    if( !NT_SUCCESS(status) ) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: WdfRequestRetrieveOutputMemory failed 0x%x", status);
        return status;
    }

    status = WdfMemoryCopyFromBuffer(memory, 0,
                            SourceBuffer, NumBytesToCopyFrom);
    if( !NT_SUCCESS(status) ) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: WdfMemoryCopyFromBuffer failed 0x%x", status);
        return status;
    }

    WdfRequestSetInformation(Request, NumBytesToCopyFrom);
    return status;
}


NTSTATUS
RequestCopyToBuffer(
    _In_  WDFREQUEST        Request,
    _In_  PVOID             DestinationBuffer,
    _In_  size_t            NumBytesToCopyTo
    )
{
    NTSTATUS                status;
    WDFMEMORY               memory;

    status = WdfRequestRetrieveInputMemory(Request, &memory);
    if( !NT_SUCCESS(status) ) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: WdfRequestRetrieveInputMemory failed 0x%x", status);
        return status;
    }

    status = WdfMemoryCopyToBuffer(memory, 0,
                            DestinationBuffer, NumBytesToCopyTo);
    if( !NT_SUCCESS(status) ) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: WdfMemoryCopyToBuffer failed 0x%x", status);
        return status;
    }

    return status;
}


static
VOID
QueueCompleteWaitRequest(
    _In_ PQUEUE_CONTEXT QueueContext,
    _In_ WDFREQUEST     Request,
    _In_ ULONG          Events
    )
{
    ULONG eventMask = Events;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(QueueContext);

    status = RequestCopyFromBuffer(Request, &eventMask, sizeof(eventMask));
    WdfRequestComplete(Request, status);
}


static
VOID
QueueBuildCtrlMsg(
    _In_  PQUEUE_CONTEXT    QueueContext,
    _Out_ LINK_CTRL_MSG     *Message
    )
{
    PDEVICE_CONTEXT deviceContext = QueueContext->DeviceContext;
    ULONG lineControl;
    ULONG modemControl;

    ZeroMemory(Message, sizeof(*Message));

    lineControl = (ULONG)InterlockedCompareExchange(
                        (LONG *)&deviceContext->LineControlRegister, 0, 0);
    modemControl = (ULONG)InterlockedCompareExchange(
                        (LONG *)&deviceContext->ModemControlRegister, 0, 0);

    Message->BaudRate = deviceContext->BaudRate;

    switch (lineControl & SERIAL_DATA_MASK) {
    case SERIAL_5_DATA: Message->DataBits = 5; break;
    case SERIAL_6_DATA: Message->DataBits = 6; break;
    case SERIAL_7_DATA: Message->DataBits = 7; break;
    default:            Message->DataBits = 8; break;
    }

    switch (lineControl & SERIAL_PARITY_MASK) {
    case SERIAL_ODD_PARITY:   Message->Parity = ODD_PARITY; break;
    case SERIAL_EVEN_PARITY:  Message->Parity = EVEN_PARITY; break;
    case SERIAL_MARK_PARITY:  Message->Parity = MARK_PARITY; break;
    case SERIAL_SPACE_PARITY: Message->Parity = SPACE_PARITY; break;
    default:                  Message->Parity = NO_PARITY; break;
    }

    if (lineControl & SERIAL_2_STOP) {
        Message->StopBits = (Message->DataBits == 5) ? STOP_BITS_1_5 : STOP_BITS_2;
    }
    else {
        Message->StopBits = STOP_BIT_1;
    }

    Message->Break = (lineControl & SERIAL_LCR_BREAK) ? 1 : 0;
    Message->Dtr = (modemControl & SERIAL_MCR_DTR) ? 1 : 0;
    Message->Rts = (modemControl & SERIAL_MCR_RTS) ? 1 : 0;
}


static
VOID
QueueUpdateLocalState(
    _In_ PQUEUE_CONTEXT QueueContext
    )
{
    LINK_CTRL_MSG message;

    QueueBuildCtrlMsg(QueueContext, &message);
    LinkUpdateLocalState(&QueueContext->DeviceContext->Link, &message);
}


static
BOOLEAN
QueueHwFlowEnabled(
    _In_ PDEVICE_CONTEXT DeviceContext
    )
{
    //
    // Hardware flow control is enabled when any of the RTS/CTS/DSR/DCD
    // handshake bits are set in SERIAL_HANDFLOW.
    //
    ULONG rtsControl;

    if ((DeviceContext->HandFlow.ControlHandShake &
         (SERIAL_CTS_HANDSHAKE | SERIAL_DSR_HANDSHAKE | SERIAL_DCD_HANDSHAKE)) != 0) {
        return TRUE;
    }
    rtsControl = DeviceContext->HandFlow.FlowReplace & SERIAL_RTS_MASK;
    if (rtsControl == SERIAL_RTS_HANDSHAKE ||
        rtsControl == SERIAL_TRANSMIT_TOGGLE) {
        return TRUE;
    }
    return FALSE;
}


static
VOID
QueueRefreshModemStatus(
    _In_ PQUEUE_CONTEXT QueueContext
    )
{
    PDEVICE_CONTEXT deviceContext = QueueContext->DeviceContext;
    LINK_CTRL_MSG peerState;
    ULONG newStatus = 0;
    WDFREQUEST waitRequest = NULL;
    ULONG waitEvents = 0;

    if (LinkIsConnected(&deviceContext->Link)) {
        if (QueueHwFlowEnabled(deviceContext)) {
            //
            // Null-modem wiring: peer RTS -> our CTS, peer DTR -> our
            // DSR and DCD (RLSD).  Lines stay off until the peer's control
            // record arrives.
            //
            if (LinkGetPeerState(&deviceContext->Link, &peerState)) {
                if (peerState.Rts) {
                    newStatus |= MS_CTS_ON;
                }
                if (peerState.Dtr) {
                    newStatus |= (MS_DSR_ON | MS_RLSD_ON);
                }
            }
        }
        else {
            //
            // Flow control off: no control channel is used; report the
            // modem lines as asserted while the peer data link is present.
            //
            newStatus = MS_CTS_ON | MS_DSR_ON | MS_RLSD_ON;
        }
    }

    WdfWaitLockAcquire(QueueContext->Lock, NULL);
    {
        ULONG oldStatus = QueueContext->LastModemStatus;
        ULONG changed = oldStatus ^ newStatus;
        ULONG events = 0;

        if (changed & MS_CTS_ON)  events |= EV_CTS;
        if (changed & MS_DSR_ON)  events |= EV_DSR;
        if (changed & MS_RLSD_ON) events |= EV_RLSD;

        QueueContext->PendingEvents |= (events & QueueContext->WaitMask);
        QueueContext->LastModemStatus = newStatus;

        if ((QueueContext->PendingEvents & QueueContext->WaitMask) != 0) {
            if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(
                                QueueContext->WaitMaskQueue,
                                &waitRequest))) {
                waitEvents = QueueContext->PendingEvents & QueueContext->WaitMask;
                QueueContext->PendingEvents &= ~waitEvents;
            }
        }
    }
    WdfWaitLockRelease(QueueContext->Lock);

    if (waitRequest != NULL) {
        QueueCompleteWaitRequest(QueueContext, waitRequest, waitEvents);
    }
}


NTSTATUS
QueueCreate(
    _In_  PDEVICE_CONTEXT   DeviceContext
    )
{
    NTSTATUS                status;
    WDFDEVICE               device = DeviceContext->Device;
    WDF_IO_QUEUE_CONFIG     queueConfig;
    WDF_OBJECT_ATTRIBUTES   queueAttributes;
    WDF_OBJECT_ATTRIBUTES   lockAttributes;
    WDFQUEUE                queue;
    PQUEUE_CONTEXT          queueContext;

    //
    // Create the default queue
    //

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(
                            &queueConfig,
                            WdfIoQueueDispatchParallel);

    queueConfig.EvtIoRead           = EvtIoRead;
    queueConfig.EvtIoWrite          = EvtIoWrite;
    queueConfig.EvtIoDeviceControl  = EvtIoDeviceControl;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(
                            &queueAttributes,
                            QUEUE_CONTEXT);

    status = WdfIoQueueCreate(
                            device,
                            &queueConfig,
                            &queueAttributes,
                            &queue);
    if( !NT_SUCCESS(status) ) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: WdfIoQueueCreate failed 0x%x", status);
        return status;
    }

    queueContext = GetQueueContext(queue);
    queueContext->Queue = queue;
    queueContext->DeviceContext = DeviceContext;
    queueContext->WaitMask = 0;
    queueContext->PendingEvents = 0;
    queueContext->LastModemStatus = 0;

    //
    // Lock protecting the ring buffer, wait mask and pending events.
    //
    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttributes);
    lockAttributes.ParentObject = device;
    status = WdfWaitLockCreate(&lockAttributes, &queueContext->Lock);
    if( !NT_SUCCESS(status) ) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: WdfWaitLockCreate failed 0x%x", status);
        return status;
    }

    //
    // Create a manual queue to hold pending read requests.
    //
    WDF_IO_QUEUE_CONFIG_INIT(
                            &queueConfig,
                            WdfIoQueueDispatchManual);

    status = WdfIoQueueCreate(
                            device,
                            &queueConfig,
                            WDF_NO_OBJECT_ATTRIBUTES,
                            &queue);
    if( !NT_SUCCESS(status) ) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: WdfIoQueueCreate manual queue failed 0x%x", status);
        return status;
    }
    queueContext->ReadQueue = queue;

    //
    // Create another manual queue to hold pending IOCTL_SERIAL_WAIT_ON_MASK.
    //
    WDF_IO_QUEUE_CONFIG_INIT(
                            &queueConfig,
                            WdfIoQueueDispatchManual);

    status = WdfIoQueueCreate(
                            device,
                            &queueConfig,
                            WDF_NO_OBJECT_ATTRIBUTES,
                            &queue);
    if( !NT_SUCCESS(status) ) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: WdfIoQueueCreate manual queue failed 0x%x", status);
        return status;
    }
    queueContext->WaitMaskQueue = queue;

    RingBufferInitialize(&queueContext->RingBuffer,
                            queueContext->Buffer,
                            sizeof(queueContext->Buffer));

    DeviceContext->QueueContext = queueContext;
    DeviceContext->QueueInSize = DATA_BUFFER_SIZE;
    DeviceContext->QueueOutSize = 0;

    return status;
}


VOID
QueueStateChange(
    _In_opt_ PVOID          Context,
    _In_ BOOLEAN            Connected
    )
{
    PQUEUE_CONTEXT queueContext = (PQUEUE_CONTEXT)Context;
    PDEVICE_CONTEXT deviceContext;

    if (queueContext == NULL) {
        return;
    }
    deviceContext = queueContext->DeviceContext;

    Trace(TRACE_LEVEL_INFO,
        "Link state changed: %s (pair %ws side %u)",
        Connected ? "connected" : "disconnected",
        deviceContext->PairName,
        deviceContext->PairSide);

    if (Connected) {
        //
        // Remember our current serial/modem state; it is sent over the
        // control channel when flow control is enabled and it connects.
        //
        QueueUpdateLocalState(queueContext);
    }

    QueueRefreshModemStatus(queueContext);
}


VOID
QueueControlChange(
    _In_opt_ PVOID          Context,
    _In_ const LINK_CTRL_MSG* PeerState
    )
{
    PQUEUE_CONTEXT queueContext = (PQUEUE_CONTEXT)Context;

    UNREFERENCED_PARAMETER(PeerState);

    if (queueContext == NULL) {
        return;
    }
    QueueRefreshModemStatus(queueContext);
}


VOID
QueueReceiveData(
    _In_opt_ PVOID          Context,
    _In_reads_bytes_(Length) const BYTE* Data,
    _In_ ULONG              Length
    )
/*++

Routine Description:

    Called from the link receive thread when bytes arrive from the peer
    COM port.  Masks the bytes to the configured word length, appends them
    to the RX ring buffer, signals wait events and completes pending reads.

--*/
{
    PQUEUE_CONTEXT queueContext = (PQUEUE_CONTEXT)Context;
    PDEVICE_CONTEXT deviceContext;
    BYTE masked[512];
    ULONG offset = 0;
    WDFREQUEST waitRequest = NULL;
    ULONG waitEvents = 0;

    if (queueContext == NULL || Data == NULL || Length == 0) {
        return;
    }
    deviceContext = queueContext->DeviceContext;

    InterlockedExchangeAdd((LONG *)&deviceContext->Stats.ReceivedCount,
                           (LONG)Length);

    //
    // Mask incoming bytes to the configured word length (e.g. 7-bit mode
    // strips the top bit, like a UART).
    //
    while (offset < Length) {
        ULONG chunk = Length - offset;
        ULONG i;
        size_t space = 0;

        if (chunk > sizeof(masked)) {
            chunk = sizeof(masked);
        }
        for (i = 0; i < chunk; i++) {
            masked[i] = Data[offset + i] & deviceContext->ValidDataMask;
        }

        WdfWaitLockAcquire(queueContext->Lock, NULL);
        RingBufferGetAvailableSpace(&queueContext->RingBuffer, &space);
        if (space < chunk) {
            InterlockedExchangeAdd(
                (LONG *)&deviceContext->Stats.BufferOverrunErrorCount,
                (LONG)(chunk - (ULONG)space));
        }
        RingBufferWrite(&queueContext->RingBuffer, masked, chunk);
        if (queueContext->WaitMask & EV_RXCHAR) {
            queueContext->PendingEvents |= EV_RXCHAR;
        }
        WdfWaitLockRelease(queueContext->Lock);

        offset += chunk;
    }

    //
    // Complete a pending WAIT_ON_MASK request if an event is pending.
    //
    WdfWaitLockAcquire(queueContext->Lock, NULL);
    if ((queueContext->PendingEvents & queueContext->WaitMask) != 0) {
        if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(
                            queueContext->WaitMaskQueue,
                            &waitRequest))) {
            waitEvents = queueContext->PendingEvents & queueContext->WaitMask;
            queueContext->PendingEvents &= ~waitEvents;
        }
    }
    WdfWaitLockRelease(queueContext->Lock);

    if (waitRequest != NULL) {
        QueueCompleteWaitRequest(queueContext, waitRequest, waitEvents);
    }

    //
    // Complete pending read requests while data is available.
    //
    for (;;) {
        WDFREQUEST readRequest = NULL;
        WDFMEMORY memory = NULL;
        PVOID buffer = NULL;
        size_t bufferLength = 0;
        size_t copied = 0;
        size_t available = 0;
        NTSTATUS status;

        WdfWaitLockAcquire(queueContext->Lock, NULL);
        RingBufferGetAvailableData(&queueContext->RingBuffer, &available);
        if (available == 0) {
            WdfWaitLockRelease(queueContext->Lock);
            break;
        }
        status = WdfIoQueueRetrieveNextRequest(queueContext->ReadQueue,
                                               &readRequest);
        if (!NT_SUCCESS(status)) {
            WdfWaitLockRelease(queueContext->Lock);
            break;
        }
        status = WdfRequestRetrieveOutputMemory(readRequest, &memory);
        if (NT_SUCCESS(status)) {
            buffer = WdfMemoryGetBuffer(memory, &bufferLength);
            if (bufferLength > 0) {
                RingBufferRead(&queueContext->RingBuffer,
                               (BYTE *)buffer,
                               bufferLength,
                               &copied);
            }
        }
        WdfWaitLockRelease(queueContext->Lock);

        if (NT_SUCCESS(status)) {
            WdfRequestCompleteWithInformation(readRequest,
                                              STATUS_SUCCESS,
                                              copied);
        }
        else {
            WdfRequestComplete(readRequest, status);
        }
    }
}


VOID
EvtIoWrite(
    _In_  WDFQUEUE          Queue,
    _In_  WDFREQUEST        Request,
    _In_  size_t            Length
    )
{
    NTSTATUS                status;
    PQUEUE_CONTEXT          queueContext = GetQueueContext(Queue);
    PDEVICE_CONTEXT         deviceContext = queueContext->DeviceContext;
    WDFMEMORY               memory;
    PVOID                   buffer = NULL;
    size_t                  bufferLength = 0;
    size_t                  offset = 0;
    size_t                  sentTotal = 0;
    UCHAR                   chunk[256];
    UCHAR                   mask = deviceContext->ValidDataMask;

    Trace(TRACE_LEVEL_INFO,
            "EvtIoWrite 0x%p length %Iu", Request, Length);

    status = WdfRequestRetrieveInputMemory(Request, &memory);
    if( !NT_SUCCESS(status) ) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: WdfRequestRetrieveInputMemory failed 0x%x", status);
        WdfRequestComplete(Request, status);
        return;
    }
    buffer = WdfMemoryGetBuffer(memory, &bufferLength);
    if (Length > bufferLength) {
        Length = bufferLength;
    }

    if (!LinkIsConnected(&deviceContext->Link)) {
        //
        // Peer is not connected: behave like a UART with nothing attached,
        // accept and drop the bytes.
        //
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, Length);
        return;
    }

    while (offset < Length) {
        size_t chunkLength = Length - offset;
        size_t i;
        ULONG sent;

        if (chunkLength > sizeof(chunk)) {
            chunkLength = sizeof(chunk);
        }
        for (i = 0; i < chunkLength; i++) {
            chunk[i] = ((const UCHAR *)buffer)[offset + i] & mask;
        }
        sent = LinkSend(&deviceContext->Link, chunk, (ULONG)chunkLength);
        if (sent == 0) {
            break;
        }
        sentTotal += sent;
        offset += sent;
        if (sent < chunkLength) {
            break;
        }
    }

    if (sentTotal > 0) {
        InterlockedExchangeAdd((LONG *)&deviceContext->Stats.TransmittedCount,
                               (LONG)sentTotal);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sentTotal);
    }
    else {
        WdfRequestComplete(Request, STATUS_IO_DEVICE_ERROR);
    }
}


VOID
EvtIoRead(
    _In_  WDFQUEUE          Queue,
    _In_  WDFREQUEST        Request,
    _In_  size_t            Length
    )
{
    NTSTATUS                status;
    PQUEUE_CONTEXT          queueContext = GetQueueContext(Queue);
    PDEVICE_CONTEXT         deviceContext = queueContext->DeviceContext;
    WDFMEMORY               memory;
    size_t                  bytesCopied = 0;
    BOOLEAN                 immediate = FALSE;
    SERIAL_TIMEOUTS         timeouts;

    Trace(TRACE_LEVEL_INFO,
            "EvtIoRead 0x%p length %Iu", Request, Length);

    status = WdfRequestRetrieveOutputMemory(Request, &memory);
    if( !NT_SUCCESS(status) ) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: WdfRequestRetrieveOutputMemory failed 0x%x", status);
        WdfRequestComplete(Request, status);
        return;
    }

    //
    // "Return immediately" read mode (used by QEMU and polling apps):
    // ReadIntervalTimeout = MAXDWORD with zero total timeouts.
    //
    timeouts = deviceContext->Timeouts;
    if (timeouts.ReadIntervalTimeout == MAXULONG &&
        ((timeouts.ReadTotalTimeoutMultiplier == 0 &&
          timeouts.ReadTotalTimeoutConstant == 0) ||
         (timeouts.ReadTotalTimeoutMultiplier == MAXULONG &&
          timeouts.ReadTotalTimeoutConstant == MAXULONG))) {
        immediate = TRUE;
    }

    WdfWaitLockAcquire(queueContext->Lock, NULL);
    if (Length > 0) {
        RingBufferRead(&queueContext->RingBuffer,
                       (BYTE *)WdfMemoryGetBuffer(memory, NULL),
                       Length,
                       &bytesCopied);
    }
    if (bytesCopied > 0 || immediate) {
        WdfWaitLockRelease(queueContext->Lock);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, bytesCopied);
        return;
    }

    //
    // No data yet: queue the request.  Forwarding under the same lock used
    // by the RX path prevents a lost wakeup.
    //
    status = WdfRequestForwardToIoQueue(Request, queueContext->ReadQueue);
    WdfWaitLockRelease(queueContext->Lock);
    if (!NT_SUCCESS(status)) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: WdfRequestForwardToIoQueue failed 0x%x", status);
        WdfRequestComplete(Request, status);
    }
}


VOID
EvtIoDeviceControl(
    _In_  WDFQUEUE          Queue,
    _In_  WDFREQUEST        Request,
    _In_  size_t            OutputBufferLength,
    _In_  size_t            InputBufferLength,
    _In_  ULONG             IoControlCode
    )
{
    NTSTATUS                status;
    PQUEUE_CONTEXT          queueContext = GetQueueContext(Queue);
    PDEVICE_CONTEXT         deviceContext = queueContext->DeviceContext;
    UNREFERENCED_PARAMETER  (OutputBufferLength);
    UNREFERENCED_PARAMETER  (InputBufferLength);

    Trace(TRACE_LEVEL_INFO,
        "EvtIoDeviceControl 0x%x", IoControlCode);

    switch (IoControlCode) {

    case IOCTL_SERIAL_SET_BAUD_RATE:
    {
        SERIAL_BAUD_RATE baudRateBuffer = {0};

        status = RequestCopyToBuffer(Request,
                            &baudRateBuffer,
                            sizeof(baudRateBuffer));
        if (NT_SUCCESS(status)) {
            if (baudRateBuffer.BaudRate == 0) {
                status = STATUS_INVALID_PARAMETER;
            }
            else {
                SetBaudRate(deviceContext, baudRateBuffer.BaudRate);
                QueueUpdateLocalState(queueContext);
            }
        }
        break;
    }

    case IOCTL_SERIAL_GET_BAUD_RATE:
    {
        SERIAL_BAUD_RATE baudRateBuffer = {0};

        baudRateBuffer.BaudRate = GetBaudRate(deviceContext);
        status = RequestCopyFromBuffer(Request,
                            &baudRateBuffer,
                            sizeof(baudRateBuffer));
        break;
    }

    case IOCTL_SERIAL_SET_MODEM_CONTROL:
    {
        ULONG modemControl = 0;

        status = RequestCopyToBuffer(Request,
                            &modemControl,
                            sizeof(modemControl));
        if (NT_SUCCESS(status)) {
            InterlockedExchange(
                (LONG *)&deviceContext->ModemControlRegister,
                (LONG)modemControl);
            QueueUpdateLocalState(queueContext);
        }
        break;
    }

    case IOCTL_SERIAL_GET_MODEM_CONTROL:
    {
        ULONG modemControl = (ULONG)InterlockedCompareExchange(
                                (LONG *)&deviceContext->ModemControlRegister, 0, 0);

        status = RequestCopyFromBuffer(Request,
                            &modemControl,
                            sizeof(modemControl));
        break;
    }

    case IOCTL_SERIAL_SET_FIFO_CONTROL:
    {
        ULONG fifoControl = 0;

        status = RequestCopyToBuffer(Request,
                            &fifoControl,
                            sizeof(fifoControl));
        if (NT_SUCCESS(status)) {
            InterlockedExchange(
                (LONG *)&deviceContext->FifoControlRegister,
                (LONG)fifoControl);
        }
        break;
    }

    case IOCTL_SERIAL_GET_LINE_CONTROL:
    {
        status = QueueProcessGetLineControl(queueContext, Request);
        break;
    }

    case IOCTL_SERIAL_SET_LINE_CONTROL:
    {
        status = QueueProcessSetLineControl(queueContext, Request);
        if (NT_SUCCESS(status)) {
            QueueUpdateLocalState(queueContext);
        }
        break;
    }

    case IOCTL_SERIAL_GET_CHARS:
    {
        status = RequestCopyFromBuffer(Request,
                            &deviceContext->Chars,
                            sizeof(SERIAL_CHARS));
        break;
    }

    case IOCTL_SERIAL_SET_CHARS:
    {
        SERIAL_CHARS chars = {0};

        status = RequestCopyToBuffer(Request, &chars, sizeof(chars));
        if (NT_SUCCESS(status)) {
            if (chars.XonChar == chars.XoffChar) {
                status = STATUS_INVALID_PARAMETER;
            }
            else {
                deviceContext->Chars = chars;
                QueueUpdateLocalState(queueContext);
            }
        }
        break;
    }

    case IOCTL_SERIAL_GET_HANDFLOW:
    {
        status = RequestCopyFromBuffer(Request,
                            &deviceContext->HandFlow,
                            sizeof(SERIAL_HANDFLOW));
        break;
    }

    case IOCTL_SERIAL_SET_HANDFLOW:
    {
        SERIAL_HANDFLOW handFlow = {0};

        status = RequestCopyToBuffer(Request, &handFlow, sizeof(handFlow));
        if (NT_SUCCESS(status)) {
            deviceContext->HandFlow = handFlow;
            //
            // The control pipe exists only while hardware flow control is
            // enabled; default (no flow control) uses the data pipe only.
            //
            LinkSetFlowControl(&deviceContext->Link,
                               QueueHwFlowEnabled(deviceContext));
            QueueUpdateLocalState(queueContext);
            QueueRefreshModemStatus(queueContext);
        }
        break;
    }

    case IOCTL_SERIAL_GET_TIMEOUTS:
    {
        SERIAL_TIMEOUTS timeoutValues = {0};

        GetTimeouts(deviceContext, &timeoutValues);
        status = RequestCopyFromBuffer(Request,
                            &timeoutValues,
                            sizeof(timeoutValues));
        break;
    }

    case IOCTL_SERIAL_SET_TIMEOUTS:
    {
        SERIAL_TIMEOUTS timeoutValues = {0};

        status = RequestCopyToBuffer(Request,
                            &timeoutValues,
                            sizeof(timeoutValues));
        if (NT_SUCCESS(status)) {
            SetTimeouts(deviceContext, timeoutValues);
        }
        break;
    }

    case IOCTL_SERIAL_SET_QUEUE_SIZE:
    {
        SERIAL_QUEUE_SIZE queueSize = {0};

        status = RequestCopyToBuffer(Request, &queueSize, sizeof(queueSize));
        if (NT_SUCCESS(status)) {
            deviceContext->QueueInSize = queueSize.InSize;
            deviceContext->QueueOutSize = queueSize.OutSize;
        }
        break;
    }

    case IOCTL_SERIAL_GET_COMMSTATUS:
    {
        SERIAL_STATUS commStatus = {0};
        size_t available = 0;

        WdfWaitLockAcquire(queueContext->Lock, NULL);
        RingBufferGetAvailableData(&queueContext->RingBuffer, &available);
        WdfWaitLockRelease(queueContext->Lock);

        commStatus.AmountInInQueue = (ULONG)available;
        commStatus.AmountInOutQueue = 0;
        commStatus.Errors = 0;
        commStatus.HoldReasons = 0;
        commStatus.EofReceived = FALSE;
        commStatus.WaitForImmediate = FALSE;

        status = RequestCopyFromBuffer(Request,
                            &commStatus,
                            sizeof(commStatus));
        break;
    }

    case IOCTL_SERIAL_GET_MODEMSTATUS:
    {
        ULONG modemStatus = (ULONG)InterlockedCompareExchange(
                                (LONG *)&queueContext->LastModemStatus, 0, 0);

        status = RequestCopyFromBuffer(Request,
                            &modemStatus,
                            sizeof(modemStatus));
        break;
    }

    case IOCTL_SERIAL_GET_PROPERTIES:
    {
        SERIAL_COMMPROP properties;

        ZeroMemory(&properties, sizeof(properties));
        properties.PacketLength = sizeof(SERIAL_COMMPROP);
        properties.PacketVersion = 2;
        properties.ServiceMask = SERIAL_SP_SERIALCOMM;
        properties.MaxTxQueue = 0;
        properties.MaxRxQueue = 0;
        properties.MaxBaud = 4000000;
        properties.ProvSubType = SERIAL_SP_RS232;
        properties.ProvCapabilities =
            SERIAL_PCF_DTRDSR | SERIAL_PCF_RTSCTS | SERIAL_PCF_CD |
            SERIAL_PCF_PARITY_CHECK | SERIAL_PCF_XONXOFF |
            SERIAL_PCF_SETXCHAR | SERIAL_PCF_TOTALTIMEOUTS |
            SERIAL_PCF_INTTIMEOUTS | SERIAL_PCF_SPECIALCHARS;
        properties.SettableParams =
            SERIAL_SP_PARITY | SERIAL_SP_BAUD | SERIAL_SP_DATABITS |
            SERIAL_SP_STOPBITS | SERIAL_SP_HANDSHAKING |
            SERIAL_SP_PARITY_CHECK | SERIAL_SP_CARRIER_DETECT;
        properties.SettableBaud =
            SERIAL_BAUD_075 | SERIAL_BAUD_110 | SERIAL_BAUD_134_5 |
            SERIAL_BAUD_150 | SERIAL_BAUD_300 | SERIAL_BAUD_600 |
            SERIAL_BAUD_1200 | SERIAL_BAUD_1800 | SERIAL_BAUD_2400 |
            SERIAL_BAUD_4800 | SERIAL_BAUD_7200 | SERIAL_BAUD_9600 |
            SERIAL_BAUD_14400 | SERIAL_BAUD_19200 | SERIAL_BAUD_38400 |
            SERIAL_BAUD_56K | SERIAL_BAUD_57600 | SERIAL_BAUD_115200 |
            SERIAL_BAUD_128K | SERIAL_BAUD_USER;
        properties.SettableData =
            SERIAL_DATABITS_5 | SERIAL_DATABITS_6 |
            SERIAL_DATABITS_7 | SERIAL_DATABITS_8;
        properties.SettableStopParity =
            SERIAL_STOPBITS_10 | SERIAL_STOPBITS_15 | SERIAL_STOPBITS_20 |
            SERIAL_PARITY_NONE | SERIAL_PARITY_ODD | SERIAL_PARITY_EVEN |
            SERIAL_PARITY_MARK | SERIAL_PARITY_SPACE;
        properties.CurrentTxQueue = deviceContext->QueueOutSize;
        properties.CurrentRxQueue = deviceContext->QueueInSize;

        status = RequestCopyFromBuffer(Request,
                            &properties,
                            sizeof(properties));
        break;
    }

    case IOCTL_SERIAL_PURGE:
    {
        ULONG purgeFlags = 0;

        status = RequestCopyToBuffer(Request, &purgeFlags, sizeof(purgeFlags));
        if (NT_SUCCESS(status)) {
            if (purgeFlags & SERIAL_PURGE_RXCLEAR) {
                WdfWaitLockAcquire(queueContext->Lock, NULL);
                RingBufferReset(&queueContext->RingBuffer);
                queueContext->PendingEvents &= ~EV_RXCHAR;
                WdfWaitLockRelease(queueContext->Lock);
            }
            if (purgeFlags & SERIAL_PURGE_RXABORT) {
                for (;;) {
                    WDFREQUEST readRequest = NULL;

                    WdfWaitLockAcquire(queueContext->Lock, NULL);
                    status = WdfIoQueueRetrieveNextRequest(
                                queueContext->ReadQueue, &readRequest);
                    WdfWaitLockRelease(queueContext->Lock);
                    if (!NT_SUCCESS(status)) {
                        break;
                    }
                    WdfRequestComplete(readRequest, STATUS_CANCELLED);
                }
                status = STATUS_SUCCESS;
            }
            if (purgeFlags & SERIAL_PURGE_TXABORT) {
                //
                // Writes complete synchronously; nothing pending to abort.
                //
            }
            if (purgeFlags & SERIAL_PURGE_TXCLEAR) {
                //
                // No TX buffer in the driver.
                //
            }
        }
        break;
    }

    case IOCTL_SERIAL_SET_WAIT_MASK:
    {
        ULONG waitMask = 0;
        WDFREQUEST savedRequest = NULL;

        status = RequestCopyToBuffer(Request, &waitMask, sizeof(waitMask));
        if (NT_SUCCESS(status)) {
            WdfWaitLockAcquire(queueContext->Lock, NULL);
            queueContext->WaitMask = waitMask;
            queueContext->PendingEvents &= waitMask;
            WdfIoQueueRetrieveNextRequest(queueContext->WaitMaskQueue,
                                          &savedRequest);
            WdfWaitLockRelease(queueContext->Lock);
            if (savedRequest != NULL) {
                QueueCompleteWaitRequest(queueContext, savedRequest, 0);
            }
            status = STATUS_SUCCESS;
        }
        break;
    }

    case IOCTL_SERIAL_GET_WAIT_MASK:
    {
        ULONG waitMask;

        WdfWaitLockAcquire(queueContext->Lock, NULL);
        waitMask = queueContext->WaitMask;
        WdfWaitLockRelease(queueContext->Lock);

        status = RequestCopyFromBuffer(Request, &waitMask, sizeof(waitMask));
        break;
    }

    case IOCTL_SERIAL_WAIT_ON_MASK:
    {
        WDFREQUEST savedRequest = NULL;
        ULONG events = 0;
        BOOLEAN completeNow = FALSE;

        WdfWaitLockAcquire(queueContext->Lock, NULL);

        //
        // Complete any previous wait request with zero events.
        //
        WdfIoQueueRetrieveNextRequest(queueContext->WaitMaskQueue,
                                      &savedRequest);

        events = queueContext->PendingEvents & queueContext->WaitMask;
        if (events != 0) {
            queueContext->PendingEvents &= ~events;
            completeNow = TRUE;
            status = STATUS_SUCCESS;
        }
        else {
            status = WdfRequestForwardToIoQueue(Request,
                                                queueContext->WaitMaskQueue);
        }
        WdfWaitLockRelease(queueContext->Lock);

        if (savedRequest != NULL) {
            QueueCompleteWaitRequest(queueContext, savedRequest, 0);
        }

        if (completeNow) {
            RequestCopyFromBuffer(Request, &events, sizeof(events));
            WdfRequestComplete(Request, STATUS_SUCCESS);
        }
        else if (!NT_SUCCESS(status)) {
            WdfRequestComplete(Request, status);
        }
        return;
    }

    case IOCTL_SERIAL_SET_BREAK_ON:
    {
        InterlockedOr((LONG *)&deviceContext->LineControlRegister,
                      SERIAL_LCR_BREAK);
        QueueUpdateLocalState(queueContext);
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_SERIAL_SET_BREAK_OFF:
    {
        InterlockedAnd((LONG *)&deviceContext->LineControlRegister,
                       ~((LONG)SERIAL_LCR_BREAK));
        QueueUpdateLocalState(queueContext);
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_SERIAL_IMMEDIATE_CHAR:
    {
        UCHAR immediateChar = 0;

        status = RequestCopyToBuffer(Request,
                            &immediateChar,
                            sizeof(immediateChar));
        if (NT_SUCCESS(status)) {
            immediateChar &= deviceContext->ValidDataMask;
            LinkSend(&deviceContext->Link, &immediateChar, 1);
            InterlockedExchangeAdd(
                (LONG *)&deviceContext->Stats.TransmittedCount, 1);
        }
        break;
    }

    case IOCTL_SERIAL_SET_DTR:
    {
        InterlockedOr((LONG *)&deviceContext->ModemControlRegister,
                      SERIAL_MCR_DTR);
        QueueUpdateLocalState(queueContext);
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_SERIAL_CLR_DTR:
    {
        InterlockedAnd((LONG *)&deviceContext->ModemControlRegister,
                       ~((LONG)SERIAL_MCR_DTR));
        QueueUpdateLocalState(queueContext);
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_SERIAL_SET_RTS:
    {
        InterlockedOr((LONG *)&deviceContext->ModemControlRegister,
                      SERIAL_MCR_RTS);
        QueueUpdateLocalState(queueContext);
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_SERIAL_CLR_RTS:
    {
        InterlockedAnd((LONG *)&deviceContext->ModemControlRegister,
                       ~((LONG)SERIAL_MCR_RTS));
        QueueUpdateLocalState(queueContext);
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_SERIAL_GET_DTRRTS:
    {
        ULONG modemControl = (ULONG)InterlockedCompareExchange(
                                (LONG *)&deviceContext->ModemControlRegister, 0, 0);
        ULONG dtrRts = 0;

        if (modemControl & SERIAL_MCR_DTR) {
            dtrRts |= SERIAL_DTR_STATE;
        }
        if (modemControl & SERIAL_MCR_RTS) {
            dtrRts |= SERIAL_RTS_STATE;
        }
        status = RequestCopyFromBuffer(Request, &dtrRts, sizeof(dtrRts));
        break;
    }

    case IOCTL_SERIAL_GET_STATS:
    {
        status = RequestCopyFromBuffer(Request,
                            &deviceContext->Stats,
                            sizeof(SERIALPERF_STATS));
        break;
    }

    case IOCTL_SERIAL_CLEAR_STATS:
    {
        WdfWaitLockAcquire(queueContext->Lock, NULL);
        ZeroMemory(&deviceContext->Stats, sizeof(deviceContext->Stats));
        WdfWaitLockRelease(queueContext->Lock);
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_SERIAL_SET_XON:
    case IOCTL_SERIAL_SET_XOFF:
    {
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_SERIAL_RESET_DEVICE:
    {
        WdfWaitLockAcquire(queueContext->Lock, NULL);
        RingBufferReset(&queueContext->RingBuffer);
        queueContext->PendingEvents = 0;
        WdfWaitLockRelease(queueContext->Lock);
        status = STATUS_SUCCESS;
        break;
    }

    default:
        status = STATUS_INVALID_PARAMETER;
        break;
    }

    //
    // complete the request
    //
    WdfRequestComplete(Request, status);
}


NTSTATUS
QueueProcessGetLineControl(
    _In_  PQUEUE_CONTEXT    QueueContext,
    _In_  WDFREQUEST        Request
    )
{
    NTSTATUS                status;
    PDEVICE_CONTEXT         deviceContext;
    SERIAL_LINE_CONTROL     lineControl = {0};
    ULONG                   lineControlSnapshot;
    ULONG                   *lineControlRegister;

    deviceContext = QueueContext->DeviceContext;
    lineControlRegister = GetLineControlRegisterPtr(deviceContext);

    ASSERT(lineControlRegister);

    //
    // Take a snapshot of the line control register variable
    //
    lineControlSnapshot = ReadNoFence((LONG *)lineControlRegister);

    //
    // Decode the word length
    //
    if ((lineControlSnapshot & SERIAL_DATA_MASK) == SERIAL_5_DATA)
    {
        lineControl.WordLength = 5;
    }
    else if ((lineControlSnapshot & SERIAL_DATA_MASK) == SERIAL_6_DATA)
    {
        lineControl.WordLength = 6;
    }
    else if ((lineControlSnapshot & SERIAL_DATA_MASK) == SERIAL_7_DATA)
    {
        lineControl.WordLength = 7;
    }
    else if ((lineControlSnapshot & SERIAL_DATA_MASK) == SERIAL_8_DATA)
    {
        lineControl.WordLength = 8;
    }

    //
    // Decode the parity
    //
    if ((lineControlSnapshot & SERIAL_PARITY_MASK) == SERIAL_NONE_PARITY)
    {
        lineControl.Parity = NO_PARITY;
    }
    else if ((lineControlSnapshot & SERIAL_PARITY_MASK) == SERIAL_ODD_PARITY)
    {
        lineControl.Parity = ODD_PARITY;
    }
    else if ((lineControlSnapshot & SERIAL_PARITY_MASK) == SERIAL_EVEN_PARITY)
    {
        lineControl.Parity = EVEN_PARITY;
    }
    else if ((lineControlSnapshot & SERIAL_PARITY_MASK) == SERIAL_MARK_PARITY)
    {
        lineControl.Parity = MARK_PARITY;
    }
    else if ((lineControlSnapshot & SERIAL_PARITY_MASK) == SERIAL_SPACE_PARITY)
    {
        lineControl.Parity = SPACE_PARITY;
    }

    //
    // Decode the length of the stop bit
    //
    if (lineControlSnapshot & SERIAL_2_STOP)
    {
        if (lineControl.WordLength == 5)
        {
            lineControl.StopBits = STOP_BITS_1_5;
        }
        else
        {
            lineControl.StopBits = STOP_BITS_2;
        }
    }
    else
    {
        lineControl.StopBits = STOP_BIT_1;
    }

    //
    // Copy the information that was decoded to the caller's buffer
    //
    status = RequestCopyFromBuffer(Request,
                        (void*) &lineControl,
                        sizeof(lineControl));
    return status;
}


NTSTATUS
QueueProcessSetLineControl(
    _In_  PQUEUE_CONTEXT    QueueContext,
    _In_  WDFREQUEST        Request
    )
{
    NTSTATUS                status;
    PDEVICE_CONTEXT         deviceContext;
    SERIAL_LINE_CONTROL     lineControl = {0};
    ULONG                   *lineControlRegister;
    UCHAR                   lineControlData = 0;
    UCHAR                   lineControlStop = 0;
    UCHAR                   lineControlParity = 0;
    ULONG                   lineControlSnapshot;
    ULONG                   lineControlNew;
    ULONG                   lineControlPrevious;
    ULONG                   i;

    deviceContext = QueueContext->DeviceContext;
    lineControlRegister = GetLineControlRegisterPtr(deviceContext);

    ASSERT(lineControlRegister);

    status = RequestCopyToBuffer(Request,
                        (void*) &lineControl,
                        sizeof(lineControl));

    //
    // Bits 0 and 1 of the line control register
    //
    if( NT_SUCCESS(status) )
    {
        switch (lineControl.WordLength)
        {
        case 5:
            lineControlData = SERIAL_5_DATA;
            SetValidDataMask(deviceContext, 0x1f);
            break;

        case 6:
            lineControlData = SERIAL_6_DATA;
            SetValidDataMask(deviceContext, 0x3f);
            break;

        case 7:
            lineControlData = SERIAL_7_DATA;
            SetValidDataMask(deviceContext, 0x7f);
            break;

        case 8:
            lineControlData = SERIAL_8_DATA;
            SetValidDataMask(deviceContext, 0xff);
            break;

        default:
            status = STATUS_INVALID_PARAMETER;
            break;
        }
    }

    //
    // Bit 2 of the line control register
    //
    if( NT_SUCCESS(status) )
    {
        switch (lineControl.StopBits)
        {
        case STOP_BIT_1:
            lineControlStop = SERIAL_1_STOP;
            break;

        case STOP_BITS_1_5:
            if (lineControlData != SERIAL_5_DATA)
            {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            lineControlStop = SERIAL_1_5_STOP;
            break;

        case STOP_BITS_2:
            if (lineControlData == SERIAL_5_DATA)
            {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            lineControlStop = SERIAL_2_STOP;
            break;

        default:
            status = STATUS_INVALID_PARAMETER;
            break;
        }
    }

    //
    // Bits 3, 4 and 5 of the line control register
    //
    if( NT_SUCCESS(status) )
    {
        switch (lineControl.Parity)
        {
        case NO_PARITY:
            lineControlParity = SERIAL_NONE_PARITY;
            break;

        case EVEN_PARITY:
            lineControlParity = SERIAL_EVEN_PARITY;
            break;

        case ODD_PARITY:
            lineControlParity = SERIAL_ODD_PARITY;
            break;

        case SPACE_PARITY:
            lineControlParity = SERIAL_SPACE_PARITY;
            break;

        case MARK_PARITY:
            lineControlParity = SERIAL_MARK_PARITY;
            break;

        default:
            status = STATUS_INVALID_PARAMETER;
            break;
        }
    }

    if (!NT_SUCCESS(status)) {
        return status;
    }

    //
    // Update our line control register variable atomically
    //
    i=0;
    do {
        i++;
        if ((i & 0xf) == 0) {
#ifdef _KERNEL_MODE
            LARGE_INTEGER   interval;
            interval.QuadPart = 0;
            KeDelayExecutionThread(UserMode, FALSE, &interval);
#else
            SwitchToThread();
#endif
        }

        lineControlSnapshot = ReadNoFence((LONG *)lineControlRegister);

        lineControlNew = (lineControlSnapshot & SERIAL_LCR_BREAK) |
                        (lineControlData | lineControlParity | lineControlStop);

        lineControlPrevious = InterlockedCompareExchange(
                      (LONG *) lineControlRegister,
                       lineControlNew,
                       lineControlSnapshot);

    } while (lineControlPrevious != lineControlSnapshot);

    return status;
}
