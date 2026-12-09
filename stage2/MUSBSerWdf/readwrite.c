#include "driver.h"

/*
 * Read path
 * ---------
 * A continuous reader keeps MUSB_NUM_READERS bulk-IN transfers pending all
 * the time. Received bytes go into a ring buffer. ReadFile() requests are
 * parked in the manual queue PendingReads; the head one becomes CurrentRead
 * and is filled from the ring as data arrives, honouring SERIAL_TIMEOUTS.
 * Everything that touches the ring or CurrentRead holds ctx->Lock.
 */

static EVT_WDF_REQUEST_CANCEL MusbEvtReadCancel;
static EVT_WDF_REQUEST_COMPLETION_ROUTINE MusbWriteComplete;
static VOID MusbServiceReads(_In_ PDEVICE_CONTEXT Ctx);

/* ------------------------------------------------------------------ */
/* Queues and timers                                                   */
/* ------------------------------------------------------------------ */

NTSTATUS
MusbQueuesInitialize(_In_ WDFDEVICE Device)
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);
    WDF_IO_QUEUE_CONFIG qcfg;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_TIMER_CONFIG tcfg;
    NTSTATUS status;

    /* Default queue: IOCTLs at PASSIVE_LEVEL (CDC control transfers are synchronous) */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qcfg, WdfIoQueueDispatchParallel);
    qcfg.EvtIoDeviceControl = MusbEvtIoDeviceControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfIoQueueCreate(Device, &qcfg, &attr, &ctx->DefaultQueue);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG_INIT(&qcfg, WdfIoQueueDispatchParallel);
    qcfg.EvtIoRead = MusbEvtIoRead;
    status = WdfIoQueueCreate(Device, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->ReadQueue);
    if (!NT_SUCCESS(status)) return status;
    status = WdfDeviceConfigureRequestDispatching(Device, ctx->ReadQueue, WdfRequestTypeRead);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG_INIT(&qcfg, WdfIoQueueDispatchParallel);
    qcfg.EvtIoWrite = MusbEvtIoWrite;
    status = WdfIoQueueCreate(Device, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->WriteQueue);
    if (!NT_SUCCESS(status)) return status;
    status = WdfDeviceConfigureRequestDispatching(Device, ctx->WriteQueue, WdfRequestTypeWrite);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG_INIT(&qcfg, WdfIoQueueDispatchManual);
    status = WdfIoQueueCreate(Device, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->PendingReads);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG_INIT(&qcfg, WdfIoQueueDispatchManual);
    status = WdfIoQueueCreate(Device, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->PendingWaits);
    if (!NT_SUCCESS(status)) return status;

    WDF_TIMER_CONFIG_INIT(&tcfg, MusbEvtReadTotalTimeout);
    tcfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = Device;
    status = WdfTimerCreate(&tcfg, &attr, &ctx->ReadTotalTimer);
    if (!NT_SUCCESS(status)) return status;

    WDF_TIMER_CONFIG_INIT(&tcfg, MusbEvtReadIntervalTimeout);
    tcfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = Device;
    return WdfTimerCreate(&tcfg, &attr, &ctx->ReadIntervalTimer);
}

/* ------------------------------------------------------------------ */
/* Ring buffer helpers (caller holds Lock)                             */
/* ------------------------------------------------------------------ */

static ULONG
RingPut(_In_ PDEVICE_CONTEXT Ctx, _In_reads_bytes_(Len) const UCHAR *Data, _In_ ULONG Len)
{
    ULONG space = MUSB_RING_SIZE - Ctx->RingCount;
    ULONG n = min(Len, space), first;

    first = min(n, MUSB_RING_SIZE - Ctx->RingHead);
    RtlCopyMemory(Ctx->Ring + Ctx->RingHead, Data, first);
    RtlCopyMemory(Ctx->Ring, Data + first, n - first);
    Ctx->RingHead = (Ctx->RingHead + n) % MUSB_RING_SIZE;
    Ctx->RingCount += n;
    return n;
}

static ULONG
RingGet(_In_ PDEVICE_CONTEXT Ctx, _Out_writes_bytes_(Len) UCHAR *Out, _In_ ULONG Len)
{
    ULONG n = min(Len, Ctx->RingCount), first;

    first = min(n, MUSB_RING_SIZE - Ctx->RingTail);
    RtlCopyMemory(Out, Ctx->Ring + Ctx->RingTail, first);
    RtlCopyMemory(Out + first, Ctx->Ring, n - first);
    Ctx->RingTail = (Ctx->RingTail + n) % MUSB_RING_SIZE;
    Ctx->RingCount -= n;
    return n;
}

ULONG
MusbRxCount(_In_ PDEVICE_CONTEXT Ctx)
{
    ULONG n;
    WdfSpinLockAcquire(Ctx->Lock);
    n = Ctx->RingCount;
    WdfSpinLockRelease(Ctx->Lock);
    return n;
}

VOID
MusbPurgeRx(_In_ PDEVICE_CONTEXT Ctx)
{
    WdfSpinLockAcquire(Ctx->Lock);
    Ctx->RingHead = Ctx->RingTail = Ctx->RingCount = 0;
    WdfSpinLockRelease(Ctx->Lock);
}

/* ------------------------------------------------------------------ */
/* Bulk IN: continuous reader                                          */
/* ------------------------------------------------------------------ */

VOID
MusbEvtReadComplete(_In_ WDFUSBPIPE Pipe, _In_ WDFMEMORY Buffer, _In_ size_t NumBytes,
                    _In_ WDFCONTEXT Context)
{
    PDEVICE_CONTEXT ctx = (PDEVICE_CONTEXT)Context;
    const UCHAR *data;
    ULONG stored, events = 0, i;

    UNREFERENCED_PARAMETER(Pipe);
    if (NumBytes == 0) return;

    data = (const UCHAR *)WdfMemoryGetBuffer(Buffer, NULL);

    WdfSpinLockAcquire(ctx->Lock);
    stored = RingPut(ctx, data, (ULONG)NumBytes);
    ctx->Stats.ReceivedCount += stored;
    if (stored < NumBytes) {
        ctx->Stats.BufferOverrunErrorCount += (ULONG)NumBytes - stored;
        events |= SERIAL_EV_ERR;
    }
    if (ctx->WaitMask & SERIAL_EV_RXFLAG) {
        for (i = 0; i < NumBytes; i++) {
            if (data[i] == ctx->Chars.EventChar) { events |= SERIAL_EV_RXFLAG; break; }
        }
    }
    if (ctx->RingCount >= (MUSB_RING_SIZE * 8) / 10) events |= SERIAL_EV_RX80FULL;
    WdfSpinLockRelease(ctx->Lock);

    MusbServiceReads(ctx);
    MusbSignalEvents(ctx, events | SERIAL_EV_RXCHAR);
}

BOOLEAN
MusbEvtReadersFailed(_In_ WDFUSBPIPE Pipe, _In_ NTSTATUS Status, _In_ USBD_STATUS UsbdStatus)
{
    UNREFERENCED_PARAMETER(Pipe);
    MUSB_ERR("bulk IN reader failed 0x%08X usbd 0x%08X, restarting", Status, UsbdStatus);
    return TRUE;   /* framework resets the pipe and restarts the readers */
}

/* ------------------------------------------------------------------ */
/* ReadFile()                                                          */
/* ------------------------------------------------------------------ */

VOID
MusbEvtIoRead(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request, _In_ size_t Length)
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS status;

    if (Length == 0) {
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, 0);
        return;
    }
    status = WdfRequestForwardToIoQueue(Request, ctx->PendingReads);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    MusbServiceReads(ctx);
}

static ULONGLONG
NowMs(VOID)
{
    return KeQueryInterruptTime() / 10000ULL;
}

/* Detach CurrentRead under the lock. Returns the request to complete, or NULL. */
static WDFREQUEST
DetachCurrentRead(_In_ PDEVICE_CONTEXT Ctx, _Out_ PULONG Filled)
{
    WDFREQUEST req = Ctx->CurrentRead;
    *Filled = 0;
    if (req == NULL) return NULL;

    *Filled = Ctx->CurrentReadFilled;
    Ctx->CurrentRead = NULL;
    Ctx->CurrentReadFilled = 0;
    Ctx->TotalDeadline = 0;
    Ctx->IntervalDeadline = 0;
    WdfTimerStop(Ctx->ReadTotalTimer, FALSE);
    WdfTimerStop(Ctx->ReadIntervalTimer, FALSE);

    /* If the cancel routine already owns the request, it completes it */
    if (WdfRequestUnmarkCancelable(req) == STATUS_CANCELLED) return NULL;
    return req;
}

static VOID
MusbServiceReads(_In_ PDEVICE_CONTEXT Ctx)
{
    for (;;) {
        WDFREQUEST req, done = NULL;
        NTSTATUS status;
        PUCHAR buf;
        size_t len;
        ULONG got, filled = 0;
        BOOLEAN isNew = FALSE, immediate, anyMode;
        SERIAL_TIMEOUTS t;

        WdfSpinLockAcquire(Ctx->Lock);

        if (Ctx->CurrentRead == NULL) {
            status = WdfIoQueueRetrieveNextRequest(Ctx->PendingReads, &req);
            if (!NT_SUCCESS(status)) {
                WdfSpinLockRelease(Ctx->Lock);
                return;
            }
            status = WdfRequestMarkCancelableEx(req, MusbEvtReadCancel);
            if (!NT_SUCCESS(status)) {
                WdfSpinLockRelease(Ctx->Lock);
                WdfRequestCompleteWithInformation(req, status, 0);
                continue;
            }
            Ctx->CurrentRead = req;
            Ctx->CurrentReadFilled = 0;
            isNew = TRUE;
        }

        req = Ctx->CurrentRead;
        status = WdfRequestRetrieveOutputBuffer(req, 1, (PVOID *)&buf, &len);
        if (!NT_SUCCESS(status)) {
            done = DetachCurrentRead(Ctx, &filled);
            WdfSpinLockRelease(Ctx->Lock);
            if (done) WdfRequestCompleteWithInformation(done, status, 0);
            continue;
        }

        got = RingGet(Ctx, buf + Ctx->CurrentReadFilled, (ULONG)len - Ctx->CurrentReadFilled);
        Ctx->CurrentReadFilled += got;

        t = Ctx->Timeouts;
        immediate = (t.ReadIntervalTimeout == MAXULONG &&
                     t.ReadTotalTimeoutMultiplier == 0 && t.ReadTotalTimeoutConstant == 0);
        anyMode   = (t.ReadIntervalTimeout == MAXULONG &&
                     t.ReadTotalTimeoutMultiplier == MAXULONG &&
                     t.ReadTotalTimeoutConstant != 0 && t.ReadTotalTimeoutConstant != MAXULONG);

        if (Ctx->CurrentReadFilled == len || immediate ||
            (anyMode && Ctx->CurrentReadFilled > 0)) {
            done = DetachCurrentRead(Ctx, &filled);
            WdfSpinLockRelease(Ctx->Lock);
            if (done) WdfRequestCompleteWithInformation(done, STATUS_SUCCESS, filled);
            continue;   /* maybe the next read can be served too */
        }

        if (isNew) {
            ULONGLONG total = 0;
            if (anyMode) {
                total = t.ReadTotalTimeoutConstant;
            } else if (t.ReadTotalTimeoutMultiplier || t.ReadTotalTimeoutConstant) {
                total = (ULONGLONG)t.ReadTotalTimeoutMultiplier * len + t.ReadTotalTimeoutConstant;
            }
            if (total != 0) {
                Ctx->TotalDeadline = NowMs() + total;
                WdfTimerStart(Ctx->ReadTotalTimer, WDF_REL_TIMEOUT_IN_MS(total));
            }
        }
        if (got > 0 && Ctx->CurrentReadFilled > 0 &&
            t.ReadIntervalTimeout != 0 && t.ReadIntervalTimeout != MAXULONG) {
            Ctx->IntervalDeadline = NowMs() + t.ReadIntervalTimeout;
            WdfTimerStart(Ctx->ReadIntervalTimer, WDF_REL_TIMEOUT_IN_MS(t.ReadIntervalTimeout));
        }

        WdfSpinLockRelease(Ctx->Lock);
        return;   /* wait for more data or a timeout */
    }
}

static VOID
MusbEvtReadCancel(_In_ WDFREQUEST Request)
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(WdfIoQueueGetDevice(WdfRequestGetIoQueue(Request)));
    ULONG filled = 0;

    WdfSpinLockAcquire(ctx->Lock);
    if (ctx->CurrentRead == Request) {
        filled = ctx->CurrentReadFilled;
        ctx->CurrentRead = NULL;
        ctx->CurrentReadFilled = 0;
        ctx->TotalDeadline = 0;
        ctx->IntervalDeadline = 0;
        WdfTimerStop(ctx->ReadTotalTimer, FALSE);
        WdfTimerStop(ctx->ReadIntervalTimer, FALSE);
    }
    WdfSpinLockRelease(ctx->Lock);

    WdfRequestCompleteWithInformation(Request, STATUS_CANCELLED, filled);
    MusbServiceReads(ctx);
}

static VOID
ReadTimeoutCommon(_In_ PDEVICE_CONTEXT Ctx, _In_ BOOLEAN Total)
{
    WDFREQUEST done;
    ULONG filled;
    ULONGLONG deadline;

    WdfSpinLockAcquire(Ctx->Lock);
    deadline = Total ? Ctx->TotalDeadline : Ctx->IntervalDeadline;
    /* Ignore a stale timer that belonged to an already finished read */
    if (Ctx->CurrentRead == NULL || deadline == 0 || NowMs() + 2 < deadline) {
        WdfSpinLockRelease(Ctx->Lock);
        return;
    }
    done = DetachCurrentRead(Ctx, &filled);
    WdfSpinLockRelease(Ctx->Lock);

    if (done) {
        WdfRequestCompleteWithInformation(done, Total ? STATUS_TIMEOUT : STATUS_SUCCESS, filled);
    }
    MusbServiceReads(Ctx);
}

VOID
MusbEvtReadTotalTimeout(_In_ WDFTIMER Timer)
{
    ReadTimeoutCommon(GetDeviceContext((WDFDEVICE)WdfTimerGetParentObject(Timer)), TRUE);
}

VOID
MusbEvtReadIntervalTimeout(_In_ WDFTIMER Timer)
{
    ReadTimeoutCommon(GetDeviceContext((WDFDEVICE)WdfTimerGetParentObject(Timer)), FALSE);
}

VOID
MusbAbortReads(_In_ PDEVICE_CONTEXT Ctx, _In_ NTSTATUS Status)
{
    WDFREQUEST req;
    ULONG filled;

    WdfSpinLockAcquire(Ctx->Lock);
    req = DetachCurrentRead(Ctx, &filled);
    WdfSpinLockRelease(Ctx->Lock);
    if (req) WdfRequestCompleteWithInformation(req, Status, filled);

    while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(Ctx->PendingReads, &req))) {
        WdfRequestCompleteWithInformation(req, Status, 0);
    }
}

/* ------------------------------------------------------------------ */
/* WaitCommEvent() support                                             */
/* ------------------------------------------------------------------ */

VOID
MusbSignalEvents(_In_ PDEVICE_CONTEXT Ctx, _In_ ULONG Events)
{
    WDFREQUEST req;
    PULONG out;
    ULONG mask;

    WdfSpinLockAcquire(Ctx->Lock);
    Events &= Ctx->WaitMask;
    Ctx->HistoryMask |= Events;
    mask = Ctx->HistoryMask;
    WdfSpinLockRelease(Ctx->Lock);
    if (mask == 0) return;

    if (!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(Ctx->PendingWaits, &req))) return;

    WdfSpinLockAcquire(Ctx->Lock);
    mask = Ctx->HistoryMask;
    Ctx->HistoryMask = 0;
    WdfSpinLockRelease(Ctx->Lock);

    if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(req, sizeof(ULONG), (PVOID *)&out, NULL))) {
        *out = mask;
        WdfRequestCompleteWithInformation(req, STATUS_SUCCESS, sizeof(ULONG));
    } else {
        WdfRequestComplete(req, STATUS_BUFFER_TOO_SMALL);
    }
}

/* ------------------------------------------------------------------ */
/* WriteFile() -> bulk OUT                                             */
/* ------------------------------------------------------------------ */

VOID
MusbEvtIoWrite(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request, _In_ size_t Length)
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(WdfIoQueueGetDevice(Queue));
    WDF_REQUEST_SEND_OPTIONS opts;
    PWDF_REQUEST_SEND_OPTIONS pOpts = NULL;
    WDFMEMORY mem;
    ULONG timeoutMs;
    NTSTATUS status;

    if (Length == 0) {
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, 0);
        return;
    }

    status = WdfRequestRetrieveInputMemory(Request, &mem);
    if (!NT_SUCCESS(status)) goto fail;

    status = WdfUsbTargetPipeFormatRequestForWrite(ctx->BulkOut, Request, mem, NULL);
    if (!NT_SUCCESS(status)) goto fail;

    WdfSpinLockAcquire(ctx->Lock);
    timeoutMs = ctx->Timeouts.WriteTotalTimeoutMultiplier * (ULONG)Length +
                ctx->Timeouts.WriteTotalTimeoutConstant;
    ctx->WritesPending++;
    WdfSpinLockRelease(ctx->Lock);

    if (timeoutMs != 0) {
        WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
        WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(timeoutMs));
        pOpts = &opts;
    }

    WdfRequestSetCompletionRoutine(Request, MusbWriteComplete, ctx);
    if (!WdfRequestSend(Request, WdfUsbTargetPipeGetIoTarget(ctx->BulkOut), pOpts)) {
        status = WdfRequestGetStatus(Request);
        WdfSpinLockAcquire(ctx->Lock);
        ctx->WritesPending--;
        WdfSpinLockRelease(ctx->Lock);
        goto fail;
    }
    return;

fail:
    MUSB_ERR("write failed 0x%08X", status);
    WdfRequestComplete(Request, status);
}

static VOID
MusbWriteComplete(_In_ WDFREQUEST Request, _In_ WDFIOTARGET Target,
                  _In_ PWDF_REQUEST_COMPLETION_PARAMS Params, _In_ WDFCONTEXT Context)
{
    PDEVICE_CONTEXT ctx = (PDEVICE_CONTEXT)Context;
    NTSTATUS status = Params->IoStatus.Status;
    ULONG_PTR written = 0;
    BOOLEAN empty;

    UNREFERENCED_PARAMETER(Target);
    if (Params->Parameters.Usb.Completion != NULL) {
        written = Params->Parameters.Usb.Completion->Parameters.PipeWrite.Length;
    }
    if (status == STATUS_IO_TIMEOUT) status = STATUS_TIMEOUT;   /* serial semantics */

    WdfSpinLockAcquire(ctx->Lock);
    ctx->Stats.TransmittedCount += (ULONG)written;
    empty = (--ctx->WritesPending == 0);
    WdfSpinLockRelease(ctx->Lock);

    WdfRequestCompleteWithInformation(Request, status, written);
    if (empty) MusbSignalEvents(ctx, SERIAL_EV_TXEMPTY);
}
