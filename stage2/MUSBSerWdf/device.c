#include "driver.h"

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, MusbEvtPrepareHardware)
#pragma alloc_text(PAGE, MusbCreatePortName)
#endif

/* ------------------------------------------------------------------ */
/* USB configuration                                                   */
/* ------------------------------------------------------------------ */

static NTSTATUS
MusbFindPipes(_In_ PDEVICE_CONTEXT Ctx)
{
    UCHAR numIf = WdfUsbTargetDeviceGetNumInterfaces(Ctx->UsbDevice);
    UCHAR i, p;

    for (i = 0; i < numIf; i++) {
        WDFUSBINTERFACE usbIf = WdfUsbTargetDeviceGetInterface(Ctx->UsbDevice, i);
        USB_INTERFACE_DESCRIPTOR ifDesc;
        UCHAR numPipes;

        if (usbIf == NULL) continue;
        WdfUsbInterfaceGetDescriptor(usbIf, WdfUsbInterfaceGetConfiguredSettingIndex(usbIf), &ifDesc);
        MUSB_DBG("interface %u: class %02X sub %02X proto %02X, %u endpoints",
                 ifDesc.bInterfaceNumber, ifDesc.bInterfaceClass, ifDesc.bInterfaceSubClass,
                 ifDesc.bInterfaceProtocol, ifDesc.bNumEndpoints);

        if (ifDesc.bInterfaceClass == 0x02 /* CDC comm */) {
            Ctx->IsCdc = TRUE;
            Ctx->CommInterfaceNumber = ifDesc.bInterfaceNumber;
        }

        numPipes = WdfUsbInterfaceGetNumConfiguredPipes(usbIf);
        for (p = 0; p < numPipes; p++) {
            WDF_USB_PIPE_INFORMATION info;
            WDFUSBPIPE pipe;

            WDF_USB_PIPE_INFORMATION_INIT(&info);
            pipe = WdfUsbInterfaceGetConfiguredPipe(usbIf, p, &info);
            MUSB_DBG("  pipe ep %02X type %d maxpkt %u", info.EndpointAddress, info.PipeType,
                     info.MaximumPacketSize);

            if (info.PipeType != WdfUsbPipeTypeBulk) continue;
            if (WdfUsbTargetPipeIsInEndpoint(pipe) && Ctx->BulkIn == NULL) {
                Ctx->BulkIn = pipe;
            } else if (WdfUsbTargetPipeIsOutEndpoint(pipe) && Ctx->BulkOut == NULL) {
                Ctx->BulkOut = pipe;
            }
        }
    }

    if (Ctx->BulkIn == NULL || Ctx->BulkOut == NULL) {
        MUSB_ERR("bulk IN/OUT pipe pair not found (in=%p out=%p)", Ctx->BulkIn, Ctx->BulkOut);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
MusbEvtPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Raw, _In_ WDFCMRESLIST Translated)
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);
    WDF_USB_DEVICE_CREATE_CONFIG createCfg;
    WDF_USB_DEVICE_SELECT_CONFIG_PARAMS selCfg;
    WDF_USB_CONTINUOUS_READER_CONFIG readerCfg;
    UCHAR numIf;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Raw);
    UNREFERENCED_PARAMETER(Translated);
    PAGED_CODE();

    if (ctx->UsbDevice == NULL) {
        WDF_USB_DEVICE_CREATE_CONFIG_INIT(&createCfg, USBD_CLIENT_CONTRACT_VERSION_602);
        status = WdfUsbTargetDeviceCreateWithParameters(Device, &createCfg,
                                                        WDF_NO_OBJECT_ATTRIBUTES, &ctx->UsbDevice);
        if (!NT_SUCCESS(status)) {
            MUSB_ERR("WdfUsbTargetDeviceCreateWithParameters failed 0x%08X", status);
            return status;
        }
    }

    /*
     * On a composite device usbccgp gives us only our function: normally one
     * interface (MI_06). If an IAD groups CDC comm + data, there are two.
     */
    numIf = WdfUsbTargetDeviceGetNumInterfaces(ctx->UsbDevice);
    if (numIf <= 1) {
        WDF_USB_DEVICE_SELECT_CONFIG_PARAMS_INIT_SINGLE_INTERFACE(&selCfg);
    } else {
        WDF_USB_DEVICE_SELECT_CONFIG_PARAMS_INIT_MULTIPLE_INTERFACES(&selCfg, 0, NULL);
    }
    status = WdfUsbTargetDeviceSelectConfig(ctx->UsbDevice, WDF_NO_OBJECT_ATTRIBUTES, &selCfg);
    if (!NT_SUCCESS(status)) {
        MUSB_ERR("SelectConfig failed 0x%08X (interfaces %u)", status, numIf);
        return status;
    }

    ctx->BulkIn = NULL;
    ctx->BulkOut = NULL;
    status = MusbFindPipes(ctx);
    if (!NT_SUCCESS(status)) return status;

    /* Short packets are normal for a serial stream */
    WdfUsbTargetPipeSetNoMaximumPacketSizeCheck(ctx->BulkIn);

    WDF_USB_CONTINUOUS_READER_CONFIG_INIT(&readerCfg, MusbEvtReadComplete, ctx, MUSB_READ_CHUNK);
    readerCfg.NumPendingReads = MUSB_NUM_READERS;
    readerCfg.EvtUsbTargetPipeReadersFailed = MusbEvtReadersFailed;
    status = WdfUsbTargetPipeConfigContinuousReader(ctx->BulkIn, &readerCfg);
    if (!NT_SUCCESS(status)) {
        MUSB_ERR("ConfigContinuousReader failed 0x%08X", status);
        return status;
    }

    MUSB_DBG("ready: CDC=%d", ctx->IsCdc);
    return STATUS_SUCCESS;
}

NTSTATUS
MusbEvtD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);
    UNREFERENCED_PARAMETER(PreviousState);
    return WdfIoTargetStart(WdfUsbTargetPipeGetIoTarget(ctx->BulkIn));
}

NTSTATUS
MusbEvtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);
    UNREFERENCED_PARAMETER(TargetState);
    WdfIoTargetStop(WdfUsbTargetPipeGetIoTarget(ctx->BulkIn), WdfIoTargetCancelSentIo);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* COMx naming: PortName comes from the Ports class installer (msports) */
/* ------------------------------------------------------------------ */

NTSTATUS
MusbCreatePortName(_In_ PDEVICE_CONTEXT Ctx)
{
    WDFKEY key = NULL;
    DECLARE_CONST_UNICODE_STRING(valPortName, L"PortName");
    DECLARE_UNICODE_STRING_SIZE(link, 64);
    NTSTATUS status;

    PAGED_CODE();

    status = WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                      WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status)) return status;

    status = WdfRegistryQueryUnicodeString(key, &valPortName, NULL, &Ctx->PortName);
    WdfRegistryClose(key);
    if (!NT_SUCCESS(status) || Ctx->PortName.Length == 0) {
        MUSB_ERR("PortName not found in device key (0x%08X)", status);
        return NT_SUCCESS(status) ? STATUS_OBJECT_NAME_NOT_FOUND : status;
    }

    status = RtlUnicodeStringPrintf(&link, L"\\DosDevices\\%wZ", &Ctx->PortName);
    if (!NT_SUCCESS(status)) return status;
    status = WdfDeviceCreateSymbolicLink(Ctx->Device, &link);
    if (!NT_SUCCESS(status)) {
        MUSB_ERR("CreateSymbolicLink %wZ failed 0x%08X", &link, status);
        return status;
    }

    /* HKLM\HARDWARE\DEVICEMAP\SERIALCOMM: "\Device\MUSBSerWdf0" = "COM5" */
    status = RtlWriteRegistryValue(RTL_REGISTRY_DEVICEMAP, L"SERIALCOMM",
                                   Ctx->DeviceName.Buffer, REG_SZ,
                                   Ctx->PortName.Buffer, Ctx->PortName.Length + sizeof(WCHAR));
    if (NT_SUCCESS(status)) {
        Ctx->SerialCommWritten = TRUE;
    } else {
        MUSB_ERR("SERIALCOMM write failed 0x%08X (not fatal)", status);
    }
    return STATUS_SUCCESS;
}

VOID
MusbEvtDeviceCleanup(_In_ WDFOBJECT Object)
{
    PDEVICE_CONTEXT ctx = GetDeviceContext((WDFDEVICE)Object);

    if (ctx->SerialCommWritten) {
        RtlDeleteRegistryValue(RTL_REGISTRY_DEVICEMAP, L"SERIALCOMM", ctx->DeviceName.Buffer);
        ctx->SerialCommWritten = FALSE;
    }
    if (ctx->Ring != NULL) {
        ExFreePoolWithTag(ctx->Ring, MUSB_TAG);
        ctx->Ring = NULL;
    }
}

/* ------------------------------------------------------------------ */
/* CDC class requests (only when the interface is CDC class 02)        */
/* ------------------------------------------------------------------ */

static NTSTATUS
MusbCdcRequest(_In_ PDEVICE_CONTEXT Ctx, _In_ UCHAR Request, _In_ USHORT Value,
               _In_opt_ PVOID Data, _In_ ULONG Length)
{
    WDF_USB_CONTROL_SETUP_PACKET pkt;
    WDF_MEMORY_DESCRIPTOR mem;
    WDF_REQUEST_SEND_OPTIONS opts;

    if (!Ctx->IsCdc || Ctx->UsbDevice == NULL) return STATUS_SUCCESS;

    WDF_USB_CONTROL_SETUP_PACKET_INIT_CLASS(&pkt, BmRequestHostToDevice, BmRequestToInterface,
                                            Request, Value, Ctx->CommInterfaceNumber);
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(1000));

    if (Data != NULL && Length != 0) {
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mem, Data, Length);
        return WdfUsbTargetDeviceSendControlTransferSynchronously(Ctx->UsbDevice, NULL, &opts,
                                                                  &pkt, &mem, NULL);
    }
    return WdfUsbTargetDeviceSendControlTransferSynchronously(Ctx->UsbDevice, NULL, &opts,
                                                              &pkt, NULL, NULL);
}

NTSTATUS
MusbCdcSetLineCoding(_In_ PDEVICE_CONTEXT Ctx)
{
    CDC_LINE_CODING lc;

    lc.dwDTERate   = Ctx->BaudRate;
    lc.bCharFormat = (Ctx->LineControl.StopBits == STOP_BITS_2) ? 2 :
                     (Ctx->LineControl.StopBits == STOP_BITS_1_5) ? 1 : 0;
    lc.bParityType = Ctx->LineControl.Parity;   /* NO/ODD/EVEN/MARK/SPACE match CDC 0..4 */
    lc.bDataBits   = Ctx->LineControl.WordLength;
    return MusbCdcRequest(Ctx, CDC_SET_LINE_CODING, 0, &lc, sizeof(lc));
}

NTSTATUS
MusbCdcSetControlLines(_In_ PDEVICE_CONTEXT Ctx)
{
    USHORT v = 0;
    if (Ctx->DtrRts & SERIAL_DTR_STATE) v |= 0x1;
    if (Ctx->DtrRts & SERIAL_RTS_STATE) v |= 0x2;
    return MusbCdcRequest(Ctx, CDC_SET_CONTROL_LINE_STATE, v, NULL, 0);
}

/* ------------------------------------------------------------------ */
/* Open / close                                                        */
/* ------------------------------------------------------------------ */

VOID
MusbEvtFileCreate(_In_ WDFDEVICE Device, _In_ WDFREQUEST Request, _In_ WDFFILEOBJECT FileObject)
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);
    UNREFERENCED_PARAMETER(FileObject);

    MusbPurgeRx(ctx);
    WdfSpinLockAcquire(ctx->Lock);
    ctx->WaitMask = 0;
    ctx->HistoryMask = 0;
    RtlZeroMemory(&ctx->Timeouts, sizeof(ctx->Timeouts));
    RtlZeroMemory(&ctx->Stats, sizeof(ctx->Stats));
    ctx->DeviceOpen = TRUE;
    ctx->DtrRts = SERIAL_DTR_STATE | SERIAL_RTS_STATE;
    WdfSpinLockRelease(ctx->Lock);

    MusbCdcSetLineCoding(ctx);
    MusbCdcSetControlLines(ctx);

    MUSB_DBG("open %wZ", &ctx->PortName);
    WdfRequestComplete(Request, STATUS_SUCCESS);
}

VOID
MusbEvtFileCleanup(_In_ WDFFILEOBJECT FileObject)
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(WdfFileObjectGetDevice(FileObject));

    /* Handle is closing: fail everything still waiting */
    MusbAbortReads(ctx, STATUS_CANCELLED);
    WdfIoQueuePurgeSynchronously(ctx->PendingWaits);
    WdfIoQueueStart(ctx->PendingWaits);
}

VOID
MusbEvtFileClose(_In_ WDFFILEOBJECT FileObject)
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(WdfFileObjectGetDevice(FileObject));

    WdfSpinLockAcquire(ctx->Lock);
    ctx->DeviceOpen = FALSE;
    ctx->DtrRts = 0;
    ctx->WaitMask = 0;
    WdfSpinLockRelease(ctx->Lock);
    MusbCdcSetControlLines(ctx);
    MUSB_DBG("close %wZ", &ctx->PortName);
}
