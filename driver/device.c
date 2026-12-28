/*++

Copyright (C) Microsoft Corporation, All Rights Reserved

Module Name:

    Device.c

Abstract:

    This module contains the implementation of the VirtualSerial sample
    driver's device callback object, extended with a virtual null-modem
    link to a paired device instance.

Environment:

    Windows Driver Framework

--*/

#include "internal.h"

static
VOID
DeviceReadLinkConfig(
    _In_  PDEVICE_CONTEXT   DeviceContext
    )
{
    WDFKEY          key = NULL;
    NTSTATUS        status;
    UNICODE_STRING  valueName;
    UNICODE_STRING  valueString;
    WCHAR           stringBuffer[LINK_PAIR_NAME_CHARS];
    ULONG           ulValue;

    wcscpy_s(DeviceContext->PairName,
             LINK_PAIR_NAME_CHARS,
             DEFAULT_PAIR_NAME);
    DeviceContext->PairSide = 0;
    DeviceContext->LinkRetryMs = LINK_RETRY_MS_DEFAULT;

    status = WdfDeviceOpenRegistryKey(
                            DeviceContext->Device,
                            PLUGPLAY_REGKEY_DEVICE,
                            KEY_QUERY_VALUE,
                            WDF_NO_OBJECT_ATTRIBUTES,
                            &key);
    if (!NT_SUCCESS(status)) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: Failed to open device registry key 0x%x, using defaults",
            status);
        return;
    }

    //
    // PairName (REG_SZ)
    //
    ZeroMemory(stringBuffer, sizeof(stringBuffer));
    RtlInitUnicodeString(&valueName, REG_VALUENAME_PAIR_NAME);
    valueString.Buffer = stringBuffer;
    valueString.Length = 0;
    valueString.MaximumLength = (USHORT)(sizeof(stringBuffer) - sizeof(WCHAR));
    status = WdfRegistryQueryUnicodeString(key,
                                           &valueName,
                                           NULL,
                                           &valueString);
    if (NT_SUCCESS(status) && valueString.Length > 0) {
        size_t chars = valueString.Length / sizeof(WCHAR);
        if (chars >= LINK_PAIR_NAME_CHARS) {
            chars = LINK_PAIR_NAME_CHARS - 1;
        }
        stringBuffer[chars] = L'\0';
        wcscpy_s(DeviceContext->PairName,
                 LINK_PAIR_NAME_CHARS,
                 stringBuffer);
    }

    //
    // PairSide (REG_DWORD, 0 = QEMU/pipe server, 1 = terminal/pipe client)
    //
    RtlInitUnicodeString(&valueName, REG_VALUENAME_PAIR_SIDE);
    status = WdfRegistryQueryULong(key, &valueName, &ulValue);
    if (NT_SUCCESS(status) && ulValue <= 1) {
        DeviceContext->PairSide = ulValue;
    }

    //
    // LinkRetryMs (REG_DWORD, optional)
    //
    RtlInitUnicodeString(&valueName, REG_VALUENAME_LINK_RETRY_MS);
    status = WdfRegistryQueryULong(key, &valueName, &ulValue);
    if (NT_SUCCESS(status) && ulValue > 0) {
        DeviceContext->LinkRetryMs = ulValue;
    }

    WdfRegistryClose(key);
}

static
VOID
DeviceConfigureLink(
    _In_  PDEVICE_CONTEXT   DeviceContext
    )
{
    BOOL started;

    DeviceReadLinkConfig(DeviceContext);

    LinkInit(&DeviceContext->Link);

    started = LinkStart(&DeviceContext->Link,
                        DeviceContext->PairName,
                        DeviceContext->PairSide,
                        DeviceContext->LinkRetryMs,
                        QueueReceiveData,
                        QueueStateChange,
                        QueueControlChange,
                        DeviceContext->QueueContext);
    if (!started) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: Failed to start null-modem link (pair %ws side %u)",
            DeviceContext->PairName,
            DeviceContext->PairSide);
        return;
    }

    Trace(TRACE_LEVEL_INFO,
        "Null-modem link started: pair %ws, side %u (0=server/QEMU, 1=client/terminal)",
        DeviceContext->PairName,
        DeviceContext->PairSide);
}


NTSTATUS
DeviceCreate(
    _In_  WDFDRIVER         Driver,
    _In_  PWDFDEVICE_INIT   DeviceInit,
    _Out_ PDEVICE_CONTEXT   *DeviceContext
    )
/*++

  Routine Description:

    This method creates and initializs an instance of the VirtualSerial driver's
    device callback object.

  Arguments:

    FxDeviceInit - the settings for the device.

    Device - a location to store the referenced pointer to the device object.

  Return Value:

    Status

--*/
{
    NTSTATUS                status;
    WDF_OBJECT_ATTRIBUTES   deviceAttributes;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpPowerCallbacks;
    WDFDEVICE               device;
    PDEVICE_CONTEXT         deviceContext;
    UNREFERENCED_PARAMETER  (Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpPowerCallbacks);
    pnpPowerCallbacks.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpPowerCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(
                            &deviceAttributes,
                            DEVICE_CONTEXT);

    deviceAttributes.SynchronizationScope = WdfSynchronizationScopeDevice;
    deviceAttributes.EvtCleanupCallback   = EvtDeviceCleanup;

    status = WdfDeviceCreate(&DeviceInit,
                            &deviceAttributes,
                            &device);
    if (!NT_SUCCESS(status)) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: WdfDeviceCreate failed 0x%x", status);
        return status;
    }

    deviceContext = GetDeviceContext(device);
    deviceContext->Device = device;

    //
    // Hardware-like defaults: 115200 8N1, no flow control (DTR/RTS asserted,
    // no handshaking), standard DCB control characters.
    //
    deviceContext->BaudRate = 115200;
    deviceContext->LineControlRegister =
                            SERIAL_8_DATA | SERIAL_1_STOP | SERIAL_NONE_PARITY;
    deviceContext->ValidDataMask = 0xFF;
    deviceContext->ModemControlRegister =
                            SERIAL_MCR_DTR | SERIAL_MCR_RTS | SERIAL_MCR_OUT2;
    deviceContext->FifoControlRegister = 0;
    deviceContext->Chars.EofChar = 0x1A;
    deviceContext->Chars.XonChar = 0x11;
    deviceContext->Chars.XoffChar = 0x13;
    deviceContext->HandFlow.ControlHandShake = SERIAL_DTR_CONTROL;
    deviceContext->HandFlow.FlowReplace = SERIAL_RTS_CONTROL;
    deviceContext->HandFlow.XonLimit = 0;
    deviceContext->HandFlow.XoffLimit = 0;
    deviceContext->QueueInSize = 0;
    deviceContext->QueueOutSize = 0;

    wcscpy_s(deviceContext->PairName,
             LINK_PAIR_NAME_CHARS,
             DEFAULT_PAIR_NAME);
    deviceContext->PairSide = 0;
    deviceContext->LinkRetryMs = LINK_RETRY_MS_DEFAULT;
    LinkInit(&deviceContext->Link);

    *DeviceContext = deviceContext;

    return status;
}


NTSTATUS
DeviceConfigure(
    _In_  PDEVICE_CONTEXT   DeviceContext
    )
/*++

  Routine Description:

    This method is called after the device callback object has been initialized
    and returned to the driver.  It would setup the device's queues and their
    corresponding callback objects.

  Arguments:

    FxDevice - the framework device object for which we're handling events.

  Return Value:

    status

--*/
{
    NTSTATUS                status;
    WDFDEVICE               device = DeviceContext->Device;
    WDFKEY                  key;
    LPGUID                  guid;
    errno_t                 errorNo;
    
    DECLARE_CONST_UNICODE_STRING(portName,          REG_VALUENAME_PORTNAME);
    DECLARE_UNICODE_STRING_SIZE (comPort,           10);
    DECLARE_UNICODE_STRING_SIZE (symbolicLinkName,  SYMBOLIC_LINK_NAME_LENGTH);

    //
    // Virtual serial port (COM port) device interface.
    //
    guid = (LPGUID) &GUID_DEVINTERFACE_COMPORT;

    //
    // Create device interface
    //
    status = WdfDeviceCreateDeviceInterface(
                            device,
                            guid,
                            NULL);
    if (!NT_SUCCESS(status)) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: Cannot create device interface");
        goto Exit;
    }

    //
    // Read the COM port number from the registry, which has been automatically
    // created by "MsPorts!PortsClassInstaller" if INF file says "Class=Ports"
    //
    status = WdfDeviceOpenRegistryKey(
                            device,
                            PLUGPLAY_REGKEY_DEVICE,
                            KEY_QUERY_VALUE,
                            WDF_NO_OBJECT_ATTRIBUTES,
                            &key);
    if (!NT_SUCCESS(status)) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: Failed to retrieve device hardware key root");
        goto Exit;
    }

    status = WdfRegistryQueryUnicodeString(
                            key,
                            &portName,
                            NULL,
                            &comPort);
    if (!NT_SUCCESS(status)) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: Failed to read PortName");
        goto Exit;
    }
        
    //
    // Manually create the symbolic link name. Length is the length in
    // bytes not including the NULL terminator.
    //
    // 6054 and 26035 are code analysis warnings that comPort.Buffer might
    // not be NULL terminated, while we know that they are. 
    //
    #pragma warning(suppress: 6054 26035)
    symbolicLinkName.Length = (USHORT)((wcslen(comPort.Buffer) * sizeof(wchar_t))
                                + sizeof(SYMBOLIC_LINK_NAME_PREFIX) - sizeof(UNICODE_NULL));
                                
    if (symbolicLinkName.Length >= symbolicLinkName.MaximumLength) {
        
        Trace(TRACE_LEVEL_ERROR, "Error: Buffer overflow when creating COM port name. Size"
            " is %d, buffer length is %d", symbolicLinkName.Length, symbolicLinkName.MaximumLength);
        status = STATUS_BUFFER_OVERFLOW;
        goto Exit;
    }
        
    errorNo = wcscpy_s(symbolicLinkName.Buffer,
                       SYMBOLIC_LINK_NAME_LENGTH,
                       SYMBOLIC_LINK_NAME_PREFIX);
                           
    if (errorNo != 0) {
        Trace(TRACE_LEVEL_ERROR, 
              "Failed to copy %ws to buffer with error %d",
              SYMBOLIC_LINK_NAME_PREFIX, errorNo);
        status = STATUS_INVALID_PARAMETER;
        goto Exit;
    }
        
    errorNo = wcscat_s(symbolicLinkName.Buffer,
                       SYMBOLIC_LINK_NAME_LENGTH,
                       comPort.Buffer);
                           
    if (errorNo != 0) {
        Trace(TRACE_LEVEL_ERROR, 
            "Failed to copy %ws to buffer with error %d", comPort.Buffer, errorNo);
        status = STATUS_INVALID_PARAMETER;
        goto Exit;
    }
                                
    //
    // Create symbolic link
    //
    status = WdfDeviceCreateSymbolicLink(
                            device,
                            &symbolicLinkName);
    if (!NT_SUCCESS(status)) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: Cannot create symbolic link %ws", symbolicLinkName.Buffer);
        goto Exit;
    }

    status = DeviceGetPdoName(DeviceContext);
    if (!NT_SUCCESS(status)) {
        goto Exit;
    }

    status = DeviceWriteLegacyHardwareKey(
                            DeviceContext->PdoName,
                            comPort.Buffer,
                            DeviceContext->Device);
    if (NT_SUCCESS(status)) {
        DeviceContext->CreatedLegacyHardwareKey = TRUE;
    }

    status = QueueCreate(DeviceContext);
    if (!NT_SUCCESS(status)) {
        goto Exit;
    }

    //
    // Start the virtual null-modem link to the paired COM port instance.
    //
    DeviceConfigureLink(DeviceContext);

Exit:
    return status;
}


NTSTATUS
DeviceGetPdoName(
    _In_  PDEVICE_CONTEXT   DeviceContext
    )
{
    NTSTATUS                status;
    WDFDEVICE               device = DeviceContext->Device;
    WDF_OBJECT_ATTRIBUTES   attributes;
    WDFMEMORY               memory;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;

    status = WdfDeviceAllocAndQueryProperty(
                            device,
                            DevicePropertyPhysicalDeviceObjectName,
                            NonPagedPoolNx,
                            &attributes,
                            &memory);
    if (!NT_SUCCESS(status)) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: Failed to query PDO name");
        goto Exit;
    }

    DeviceContext->PdoName = (PWCHAR) WdfMemoryGetBuffer(memory, NULL);
    Trace(TRACE_LEVEL_INFO,
            "PDO Name is %ws", DeviceContext->PdoName);

Exit:
    return status;
}


NTSTATUS
DeviceWriteLegacyHardwareKey(
    _In_  PWSTR             PdoName,
    _In_  PWSTR             ComPort,
    _In_  WDFDEVICE         Device
    )
{
    WDFKEY                  key = NULL;
    NTSTATUS                status;
    UNICODE_STRING          pdoString = {0};
    UNICODE_STRING          comPort = {0};
    
    DECLARE_CONST_UNICODE_STRING(deviceSubkey, SERIAL_DEVICE_MAP);
                
    RtlInitUnicodeString(&pdoString, PdoName);  
    RtlInitUnicodeString(&comPort, ComPort);
   
    status = WdfDeviceOpenDevicemapKey(Device,
                                       &deviceSubkey,
                                       KEY_SET_VALUE,
                                       WDF_NO_OBJECT_ATTRIBUTES,
                                       &key);
    if (!NT_SUCCESS(status)) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: Failed to open DEVICEMAP\\SERIALCOMM key 0x%x", status);
        goto exit;
    }
    
    status = WdfRegistryAssignUnicodeString(key,
                                            &pdoString,
                                            &comPort);
                                            
    if (!NT_SUCCESS(status)) {
        Trace(TRACE_LEVEL_ERROR,
            "Error: Failed to write to DEVICEMAP\\SERIALCOMM key 0x%x", status);
        goto exit;
    }                                 

exit:

    if (key != NULL) {
        WdfRegistryClose(key);
        key = NULL;
    }

    return status;
}


NTSTATUS
EvtDeviceReleaseHardware(
    _In_ WDFDEVICE      Device,
    _In_ WDFCMRESLIST   ResourcesTranslated
    )
/*++

Routine Description:

    Called when the device is stopped/removed.  Stop the link thread before
    the queues and device object are torn down.

--*/
{
    PDEVICE_CONTEXT deviceContext = GetDeviceContext(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    LinkStop(&deviceContext->Link);
    return STATUS_SUCCESS;
}


VOID
EvtDeviceCleanup(
    _In_  WDFOBJECT         Object
    )
{
    WDFDEVICE               device = (WDFDEVICE) Object;
    PDEVICE_CONTEXT         deviceContext = GetDeviceContext(device);
    NTSTATUS                status;
    WDFKEY                  key = NULL;
    UNICODE_STRING          pdoString = {0};
    
    DECLARE_CONST_UNICODE_STRING(deviceSubkey, SERIAL_DEVICE_MAP);

    //
    // Idempotent: normally already stopped in EvtDeviceReleaseHardware.
    //
    LinkStop(&deviceContext->Link);

    if (deviceContext->CreatedLegacyHardwareKey == TRUE) {
    
        RtlInitUnicodeString(&pdoString, deviceContext->PdoName);
    
        status = WdfDeviceOpenDevicemapKey(device,
                                           &deviceSubkey,
                                           KEY_SET_VALUE,
                                           WDF_NO_OBJECT_ATTRIBUTES,
                                           &key);
                                           
        if (!NT_SUCCESS(status)) {
            Trace(TRACE_LEVEL_ERROR,
                "Error: Failed to open DEVICEMAP\\SERIALCOMM key 0x%x", status);
            goto exit;
        }
        
        status = WdfRegistryRemoveValue(key,
                                        &pdoString);
        if (!NT_SUCCESS(status)) {
            Trace(TRACE_LEVEL_ERROR,
                "Error: Failed to delete %S key, 0x%x", pdoString.Buffer, status);  
            goto exit;
        }
        
        status = WdfRegistryRemoveKey(key);
        if (!NT_SUCCESS(status)) {
            Trace(TRACE_LEVEL_ERROR,
                "Error: Failed to delete %S, 0x%x", SERIAL_DEVICE_MAP, status);  
            goto exit;
        }           
    }
        
exit:

    if (key != NULL) {
        WdfRegistryClose(key);
        key = NULL;
    }

    return;
}


ULONG
GetBaudRate(
    _In_  PDEVICE_CONTEXT   DeviceContext
    )
{
    return DeviceContext->BaudRate;
}

VOID
SetBaudRate(
    _In_  PDEVICE_CONTEXT   DeviceContext,
    _In_  ULONG             BaudRate
    )
{
    DeviceContext->BaudRate = BaudRate;
}

ULONG *
GetModemControlRegisterPtr(
    _In_  PDEVICE_CONTEXT   DeviceContext
    )
{
    return &DeviceContext->ModemControlRegister;
}

ULONG *
GetFifoControlRegisterPtr(
    _In_  PDEVICE_CONTEXT   DeviceContext
    )
{
    return &DeviceContext->FifoControlRegister;
}

ULONG *
GetLineControlRegisterPtr(
    _In_  PDEVICE_CONTEXT   DeviceContext
    )
{
    return &DeviceContext->LineControlRegister;
}

VOID
SetValidDataMask(
    _In_  PDEVICE_CONTEXT   DeviceContext,
    _In_  UCHAR             Mask
    )
{
    DeviceContext->ValidDataMask = Mask;
}

VOID
SetTimeouts(
    _In_  PDEVICE_CONTEXT   DeviceContext,
    _In_  SERIAL_TIMEOUTS   Timeouts
    )
{
    DeviceContext->Timeouts = Timeouts;
}

VOID
GetTimeouts(
    _In_  PDEVICE_CONTEXT   DeviceContext,
    _Out_ SERIAL_TIMEOUTS   *Timeouts
    )
{
    *Timeouts = DeviceContext->Timeouts;
}
