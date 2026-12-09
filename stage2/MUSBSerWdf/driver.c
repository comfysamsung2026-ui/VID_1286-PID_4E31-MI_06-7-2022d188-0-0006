#include "driver.h"
#include <initguid.h>

/* {86E0D1E0-8089-11D0-9CE4-08003E301F73} = GUID_DEVINTERFACE_COMPORT */
DEFINE_GUID(MUSB_GUID_DEVINTERFACE_COMPORT,
            0x86E0D1E0L, 0x8089, 0x11D0, 0x9C, 0xE4, 0x08, 0x00, 0x3E, 0x30, 0x1F, 0x73);

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, MusbEvtDeviceAdd)
#endif

NTSTATUS
DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    WDF_DRIVER_CONFIG_INIT(&config, MusbEvtDeviceAdd);
    config.DriverPoolTag = MUSB_TAG;

    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES,
                             &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        MUSB_ERR("WdfDriverCreate failed 0x%08X", status);
    }
    return status;
}

static LONG g_DeviceIndex = -1;

NTSTATUS
MusbEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_FILEOBJECT_CONFIG fileCfg;
    WDF_OBJECT_ATTRIBUTES attr;
    WDFDEVICE device;
    PDEVICE_CONTEXT ctx;
    DECLARE_UNICODE_STRING_SIZE(devName, 64);
    NTSTATUS status;
    LONG index;

    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_SERIAL_PORT);
    WdfDeviceInitSetExclusive(DeviceInit, TRUE);
    WdfDeviceInitSetIoType(DeviceInit, WdfDeviceIoBuffered);

    /* Named device object: needed for SERIALCOMM and the COMx symbolic link */
    index = InterlockedIncrement(&g_DeviceIndex);
    status = RtlUnicodeStringPrintf(&devName, L"\\Device\\MUSBSerWdf%d", index);
    if (!NT_SUCCESS(status)) return status;
    status = WdfDeviceInitAssignName(DeviceInit, &devName);
    if (!NT_SUCCESS(status)) return status;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = MusbEvtPrepareHardware;
    pnp.EvtDeviceD0Entry         = MusbEvtD0Entry;
    pnp.EvtDeviceD0Exit          = MusbEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_FILEOBJECT_CONFIG_INIT(&fileCfg, MusbEvtFileCreate, MusbEvtFileClose, MusbEvtFileCleanup);
    WdfDeviceInitSetFileObjectConfig(DeviceInit, &fileCfg, WDF_NO_OBJECT_ATTRIBUTES);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, DEVICE_CONTEXT);
    attr.EvtCleanupCallback = MusbEvtDeviceCleanup;

    status = WdfDeviceCreate(&DeviceInit, &attr, &device);
    if (!NT_SUCCESS(status)) {
        MUSB_ERR("WdfDeviceCreate failed 0x%08X", status);
        return status;
    }

    ctx = GetDeviceContext(device);
    ctx->Device = device;
    RtlInitEmptyUnicodeString(&ctx->DeviceName, ctx->DeviceNameBuf, sizeof(ctx->DeviceNameBuf));
    RtlCopyUnicodeString(&ctx->DeviceName, &devName);
    RtlInitEmptyUnicodeString(&ctx->PortName, ctx->PortNameBuf, sizeof(ctx->PortNameBuf));

    /* Default serial settings */
    ctx->BaudRate = 115200;
    ctx->LineControl.WordLength = 8;
    ctx->LineControl.Parity = NO_PARITY;
    ctx->LineControl.StopBits = STOP_BIT_1;
    ctx->HandFlow.ControlHandShake = SERIAL_DTR_CONTROL;
    ctx->HandFlow.FlowReplace = SERIAL_RTS_CONTROL;
    ctx->HandFlow.XonLimit = MUSB_RING_SIZE / 4;
    ctx->HandFlow.XoffLimit = MUSB_RING_SIZE / 4;
    ctx->Chars.XonChar = 0x11;
    ctx->Chars.XoffChar = 0x13;

    ctx->Ring = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, MUSB_RING_SIZE, MUSB_TAG);
    if (ctx->Ring == NULL) return STATUS_INSUFFICIENT_RESOURCES;

    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = device;
    status = WdfSpinLockCreate(&attr, &ctx->Lock);
    if (!NT_SUCCESS(status)) return status;

    status = MusbQueuesInitialize(device);
    if (!NT_SUCCESS(status)) return status;

    status = WdfDeviceCreateDeviceInterface(device, &MUSB_GUID_DEVINTERFACE_COMPORT, NULL);
    if (!NT_SUCCESS(status)) {
        MUSB_ERR("CreateDeviceInterface failed 0x%08X", status);
        return status;
    }

    status = MusbCreatePortName(ctx);
    if (!NT_SUCCESS(status)) {
        MUSB_ERR("MusbCreatePortName failed 0x%08X", status);
        return status;
    }

    MUSB_DBG("device %wZ added as %wZ", &ctx->DeviceName, &ctx->PortName);
    return STATUS_SUCCESS;
}
