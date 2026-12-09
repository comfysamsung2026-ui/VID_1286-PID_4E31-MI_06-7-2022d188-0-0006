/*
 * MUSBSerWdf - KMDF USB-to-COM driver for Marvell VID_1286 PID_4E31 MI_06
 * Replacement for the legacy WDM driver MUSBSer.sys 1.5.1.0 (2013).
 *
 * The interface is treated as a raw bulk pipe pair (like the legacy driver):
 *   bulk IN  -> continuous reader -> ring buffer -> ReadFile()
 *   WriteFile() -> bulk OUT
 * If the interface turns out to be CDC (class 02), CDC class requests
 * (SET_LINE_CODING / SET_CONTROL_LINE_STATE) are sent as well.
 */
#pragma once

#include <ntddk.h>
#include <wdf.h>
#include <usb.h>
#include <usbdlib.h>
#include <wdfusb.h>
#include <ntddser.h>
#include <ntstrsafe.h>

#define MUSB_TAG             'BSUM'
#define MUSB_RING_SIZE       (64 * 1024)
#define MUSB_READ_CHUNK      4096
#define MUSB_NUM_READERS     2

/* CDC class requests (USB CDC PSTN 1.2) */
#define CDC_SET_LINE_CODING         0x20
#define CDC_SET_CONTROL_LINE_STATE  0x22
#define CDC_SEND_BREAK              0x23

#define MUSB_DBG(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "MUSBSerWdf: " fmt "\n", __VA_ARGS__)
#define MUSB_ERR(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "MUSBSerWdf: " fmt "\n", __VA_ARGS__)

#pragma pack(push, 1)
typedef struct _CDC_LINE_CODING {
    ULONG  dwDTERate;
    UCHAR  bCharFormat;   /* 0=1 stop, 1=1.5, 2=2 */
    UCHAR  bParityType;   /* 0=none 1=odd 2=even 3=mark 4=space */
    UCHAR  bDataBits;
} CDC_LINE_CODING;
#pragma pack(pop)

typedef struct _DEVICE_CONTEXT {
    WDFDEVICE           Device;

    /* USB */
    WDFUSBDEVICE        UsbDevice;
    WDFUSBPIPE          BulkIn;
    WDFUSBPIPE          BulkOut;
    BOOLEAN             IsCdc;
    UCHAR               CommInterfaceNumber;

    /* Queues */
    WDFQUEUE            DefaultQueue;   /* IOCTLs, passive level */
    WDFQUEUE            ReadQueue;      /* parallel: incoming reads */
    WDFQUEUE            WriteQueue;     /* parallel: incoming writes */
    WDFQUEUE            PendingReads;   /* manual: reads waiting for data */
    WDFQUEUE            PendingWaits;   /* manual: IOCTL_SERIAL_WAIT_ON_MASK */

    /* Ring buffer, protected by Lock */
    WDFSPINLOCK         Lock;
    PUCHAR              Ring;
    ULONG               RingHead;       /* write position */
    ULONG               RingTail;       /* read position  */
    ULONG               RingCount;

    /* Current read being filled (protected by Lock) */
    WDFREQUEST          CurrentRead;
    ULONG               CurrentReadFilled;
    WDFTIMER            ReadTotalTimer;
    WDFTIMER            ReadIntervalTimer;
    ULONGLONG           TotalDeadline;      /* ms, 0 = none */
    ULONGLONG           IntervalDeadline;   /* ms, 0 = none */

    /* Serial state */
    SERIAL_TIMEOUTS     Timeouts;
    SERIAL_LINE_CONTROL LineControl;
    SERIAL_HANDFLOW     HandFlow;
    SERIAL_CHARS        Chars;
    ULONG               BaudRate;
    ULONG               DtrRts;         /* SERIAL_DTR_STATE | SERIAL_RTS_STATE */
    ULONG               WaitMask;
    ULONG               HistoryMask;
    SERIALPERF_STATS    Stats;
    ULONG               WritesPending;
    BOOLEAN             DeviceOpen;

    /* Naming */
    UNICODE_STRING      PortName;       /* "COM5" */
    WCHAR               PortNameBuf[32];
    UNICODE_STRING      DeviceName;     /* "\Device\MUSBSerWdf0" */
    WCHAR               DeviceNameBuf[64];
    BOOLEAN             SerialCommWritten;
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, GetDeviceContext)

/* driver.c */
DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD MusbEvtDeviceAdd;

/* device.c */
EVT_WDF_DEVICE_PREPARE_HARDWARE MusbEvtPrepareHardware;
EVT_WDF_DEVICE_D0_ENTRY MusbEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT MusbEvtD0Exit;
EVT_WDF_OBJECT_CONTEXT_CLEANUP MusbEvtDeviceCleanup;
EVT_WDF_DEVICE_FILE_CREATE MusbEvtFileCreate;
EVT_WDF_FILE_CLOSE MusbEvtFileClose;
EVT_WDF_FILE_CLEANUP MusbEvtFileCleanup;
NTSTATUS MusbCreatePortName(_In_ PDEVICE_CONTEXT Ctx);
NTSTATUS MusbCdcSetLineCoding(_In_ PDEVICE_CONTEXT Ctx);
NTSTATUS MusbCdcSetControlLines(_In_ PDEVICE_CONTEXT Ctx);

/* readwrite.c */
NTSTATUS MusbQueuesInitialize(_In_ WDFDEVICE Device);
EVT_WDF_IO_QUEUE_IO_READ MusbEvtIoRead;
EVT_WDF_IO_QUEUE_IO_WRITE MusbEvtIoWrite;
EVT_WDF_USB_READER_COMPLETION_ROUTINE MusbEvtReadComplete;
EVT_WDF_USB_READERS_FAILED MusbEvtReadersFailed;
EVT_WDF_TIMER MusbEvtReadTotalTimeout;
EVT_WDF_TIMER MusbEvtReadIntervalTimeout;
VOID MusbPurgeRx(_In_ PDEVICE_CONTEXT Ctx);
VOID MusbAbortReads(_In_ PDEVICE_CONTEXT Ctx, _In_ NTSTATUS Status);
VOID MusbSignalEvents(_In_ PDEVICE_CONTEXT Ctx, _In_ ULONG Events);
ULONG MusbRxCount(_In_ PDEVICE_CONTEXT Ctx);

/* ioctl.c */
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL MusbEvtIoDeviceControl;
