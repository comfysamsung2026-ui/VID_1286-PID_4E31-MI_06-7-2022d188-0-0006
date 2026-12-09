#include "driver.h"

/*
 * Serial IOCTLs (subset used by Win32 COMM API: SetCommState, SetCommTimeouts,
 * WaitCommEvent, PurgeComm, ClearCommError, EscapeCommFunction ...).
 * Runs at PASSIVE_LEVEL (default queue ExecutionLevel = Passive).
 */

#define IN_BUF(T, p)  WdfRequestRetrieveInputBuffer(Request, sizeof(T), (PVOID *)&(p), NULL)
#define OUT_BUF(T, p) WdfRequestRetrieveOutputBuffer(Request, sizeof(T), (PVOID *)&(p), NULL)

VOID
MusbEvtIoDeviceControl(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request, _In_ size_t OutLen,
                       _In_ size_t InLen, _In_ ULONG Code)
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR info = 0;

    UNREFERENCED_PARAMETER(OutLen);
    UNREFERENCED_PARAMETER(InLen);

    switch (Code) {

    /* ---- baud rate / line control ---------------------------------- */
    case IOCTL_SERIAL_SET_BAUD_RATE: {
        PSERIAL_BAUD_RATE p;
        if (NT_SUCCESS(status = IN_BUF(SERIAL_BAUD_RATE, p))) {
            if (p->BaudRate == 0) { status = STATUS_INVALID_PARAMETER; break; }
            ctx->BaudRate = p->BaudRate;
            MusbCdcSetLineCoding(ctx);
        }
        break;
    }
    case IOCTL_SERIAL_GET_BAUD_RATE: {
        PSERIAL_BAUD_RATE p;
        if (NT_SUCCESS(status = OUT_BUF(SERIAL_BAUD_RATE, p))) {
            p->BaudRate = ctx->BaudRate;
            info = sizeof(*p);
        }
        break;
    }
    case IOCTL_SERIAL_SET_LINE_CONTROL: {
        PSERIAL_LINE_CONTROL p;
        if (NT_SUCCESS(status = IN_BUF(SERIAL_LINE_CONTROL, p))) {
            if (p->WordLength < 5 || p->WordLength > 8 || p->Parity > SPACE_PARITY ||
                p->StopBits > STOP_BITS_2) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            ctx->LineControl = *p;
            MusbCdcSetLineCoding(ctx);
        }
        break;
    }
    case IOCTL_SERIAL_GET_LINE_CONTROL: {
        PSERIAL_LINE_CONTROL p;
        if (NT_SUCCESS(status = OUT_BUF(SERIAL_LINE_CONTROL, p))) {
            *p = ctx->LineControl;
            info = sizeof(*p);
        }
        break;
    }

    /* ---- handshake / special chars ---------------------------------- */
    case IOCTL_SERIAL_SET_HANDFLOW: {
        PSERIAL_HANDFLOW p;
        if (NT_SUCCESS(status = IN_BUF(SERIAL_HANDFLOW, p))) ctx->HandFlow = *p;
        break;
    }
    case IOCTL_SERIAL_GET_HANDFLOW: {
        PSERIAL_HANDFLOW p;
        if (NT_SUCCESS(status = OUT_BUF(SERIAL_HANDFLOW, p))) { *p = ctx->HandFlow; info = sizeof(*p); }
        break;
    }
    case IOCTL_SERIAL_SET_CHARS: {
        PSERIAL_CHARS p;
        if (NT_SUCCESS(status = IN_BUF(SERIAL_CHARS, p))) {
            WdfSpinLockAcquire(ctx->Lock);
            ctx->Chars = *p;
            WdfSpinLockRelease(ctx->Lock);
        }
        break;
    }
    case IOCTL_SERIAL_GET_CHARS: {
        PSERIAL_CHARS p;
        if (NT_SUCCESS(status = OUT_BUF(SERIAL_CHARS, p))) { *p = ctx->Chars; info = sizeof(*p); }
        break;
    }

    /* ---- timeouts --------------------------------------------------- */
    case IOCTL_SERIAL_SET_TIMEOUTS: {
        PSERIAL_TIMEOUTS p;
        if (NT_SUCCESS(status = IN_BUF(SERIAL_TIMEOUTS, p))) {
            if (p->ReadIntervalTimeout == MAXULONG && p->ReadTotalTimeoutMultiplier == MAXULONG &&
                p->ReadTotalTimeoutConstant == MAXULONG) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            WdfSpinLockAcquire(ctx->Lock);
            ctx->Timeouts = *p;
            WdfSpinLockRelease(ctx->Lock);
        }
        break;
    }
    case IOCTL_SERIAL_GET_TIMEOUTS: {
        PSERIAL_TIMEOUTS p;
        if (NT_SUCCESS(status = OUT_BUF(SERIAL_TIMEOUTS, p))) {
            WdfSpinLockAcquire(ctx->Lock);
            *p = ctx->Timeouts;
            WdfSpinLockRelease(ctx->Lock);
            info = sizeof(*p);
        }
        break;
    }

    /* ---- modem lines ------------------------------------------------ */
    case IOCTL_SERIAL_SET_DTR:
    case IOCTL_SERIAL_CLR_DTR:
    case IOCTL_SERIAL_SET_RTS:
    case IOCTL_SERIAL_CLR_RTS:
        WdfSpinLockAcquire(ctx->Lock);
        if (Code == IOCTL_SERIAL_SET_DTR) ctx->DtrRts |= SERIAL_DTR_STATE;
        if (Code == IOCTL_SERIAL_CLR_DTR) ctx->DtrRts &= ~SERIAL_DTR_STATE;
        if (Code == IOCTL_SERIAL_SET_RTS) ctx->DtrRts |= SERIAL_RTS_STATE;
        if (Code == IOCTL_SERIAL_CLR_RTS) ctx->DtrRts &= ~SERIAL_RTS_STATE;
        WdfSpinLockRelease(ctx->Lock);
        MusbCdcSetControlLines(ctx);
        break;

    case IOCTL_SERIAL_GET_DTRRTS: {
        PULONG p;
        if (NT_SUCCESS(status = OUT_BUF(ULONG, p))) { *p = ctx->DtrRts; info = sizeof(ULONG); }
        break;
    }
    case IOCTL_SERIAL_GET_MODEMSTATUS: {
        PULONG p;
        /* No real modem lines on a bulk pipe: report CTS, DSR and DCD as active */
        if (NT_SUCCESS(status = OUT_BUF(ULONG, p))) {
            *p = SERIAL_CTS_STATE | SERIAL_DSR_STATE | SERIAL_DCD_STATE;
            info = sizeof(ULONG);
        }
        break;
    }
    case IOCTL_SERIAL_GET_MODEM_CONTROL: {
        PULONG p;
        if (NT_SUCCESS(status = OUT_BUF(ULONG, p))) {
            *p = ((ctx->DtrRts & SERIAL_DTR_STATE) ? 0x01 : 0) | ((ctx->DtrRts & SERIAL_RTS_STATE) ? 0x02 : 0);
            info = sizeof(ULONG);
        }
        break;
    }
    case IOCTL_SERIAL_SET_MODEM_CONTROL: {
        PULONG p;
        if (NT_SUCCESS(status = IN_BUF(ULONG, p))) {
            ctx->DtrRts = ((*p & 0x01) ? SERIAL_DTR_STATE : 0) | ((*p & 0x02) ? SERIAL_RTS_STATE : 0);
            MusbCdcSetControlLines(ctx);
        }
        break;
    }
    case IOCTL_SERIAL_SET_BREAK_ON:
    case IOCTL_SERIAL_SET_BREAK_OFF:
    case IOCTL_SERIAL_SET_XON:
    case IOCTL_SERIAL_SET_XOFF:
    case IOCTL_SERIAL_SET_FIFO_CONTROL:
    case IOCTL_SERIAL_RESET_DEVICE:
    case IOCTL_SERIAL_LSRMST_INSERT:
        break;   /* accepted, nothing to do on a bulk pipe */

    case IOCTL_SERIAL_IMMEDIATE_CHAR:
        status = STATUS_NOT_SUPPORTED;
        break;

    /* ---- status / properties --------------------------------------- */
    case IOCTL_SERIAL_GET_COMMSTATUS: {
        PSERIAL_STATUS p;
        if (NT_SUCCESS(status = OUT_BUF(SERIAL_STATUS, p))) {
            RtlZeroMemory(p, sizeof(*p));
            p->AmountInInQueue = MusbRxCount(ctx);
            WdfSpinLockAcquire(ctx->Lock);
            p->AmountInOutQueue = ctx->WritesPending ? 1 : 0;
            WdfSpinLockRelease(ctx->Lock);
            info = sizeof(*p);
        }
        break;
    }
    case IOCTL_SERIAL_GET_PROPERTIES: {
        PSERIAL_COMMPROP p;
        if (NT_SUCCESS(status = OUT_BUF(SERIAL_COMMPROP, p))) {
            RtlZeroMemory(p, sizeof(*p));
            p->PacketLength = (USHORT)sizeof(*p);
            p->PacketVersion = 2;
            p->ServiceMask = SERIAL_SP_SERIALCOMM;
            p->MaxTxQueue = 0;
            p->MaxRxQueue = MUSB_RING_SIZE;
            p->MaxBaud = SERIAL_BAUD_USER;
            p->ProvSubType = SERIAL_SP_RS232;
            p->ProvCapabilities = SERIAL_PCF_DTRDSR | SERIAL_PCF_RTSCTS | SERIAL_PCF_CD |
                                  SERIAL_PCF_TOTALTIMEOUTS | SERIAL_PCF_INTTIMEOUTS;
            p->SettableParams = SERIAL_SP_PARITY | SERIAL_SP_BAUD | SERIAL_SP_DATABITS |
                                SERIAL_SP_STOPBITS | SERIAL_SP_HANDSHAKING;
            p->SettableBaud = SERIAL_BAUD_9600 | SERIAL_BAUD_19200 | SERIAL_BAUD_38400 |
                              SERIAL_BAUD_57600 | SERIAL_BAUD_115200 | SERIAL_BAUD_USER;
            p->SettableData = SERIAL_DATABITS_7 | SERIAL_DATABITS_8;
            p->SettableStopParity = SERIAL_STOPBITS_10 | SERIAL_STOPBITS_20 | SERIAL_PARITY_NONE |
                                    SERIAL_PARITY_ODD | SERIAL_PARITY_EVEN;
            p->CurrentTxQueue = 0;
            p->CurrentRxQueue = MUSB_RING_SIZE;
            info = sizeof(*p);
        }
        break;
    }
    case IOCTL_SERIAL_SET_QUEUE_SIZE: {
        PSERIAL_QUEUE_SIZE p;
        status = IN_BUF(SERIAL_QUEUE_SIZE, p);   /* fixed 64 KB ring, accept any request */
        break;
    }
    case IOCTL_SERIAL_CONFIG_SIZE: {
        PULONG p;
        if (NT_SUCCESS(status = OUT_BUF(ULONG, p))) { *p = 0; info = sizeof(ULONG); }
        break;
    }
    case IOCTL_SERIAL_GET_STATS: {
        PSERIALPERF_STATS p;
        if (NT_SUCCESS(status = OUT_BUF(SERIALPERF_STATS, p))) {
            WdfSpinLockAcquire(ctx->Lock);
            *p = ctx->Stats;
            WdfSpinLockRelease(ctx->Lock);
            info = sizeof(*p);
        }
        break;
    }
    case IOCTL_SERIAL_CLEAR_STATS:
        WdfSpinLockAcquire(ctx->Lock);
        RtlZeroMemory(&ctx->Stats, sizeof(ctx->Stats));
        WdfSpinLockRelease(ctx->Lock);
        break;

    /* ---- purge ------------------------------------------------------ */
    case IOCTL_SERIAL_PURGE: {
        PULONG p;
        if (NT_SUCCESS(status = IN_BUF(ULONG, p))) {
            if (*p & SERIAL_PURGE_RXABORT) MusbAbortReads(ctx, STATUS_CANCELLED);
            if (*p & SERIAL_PURGE_RXCLEAR) MusbPurgeRx(ctx);
            /* TXABORT/TXCLEAR: writes go straight to USB, nothing buffered here */
        }
        break;
    }

    /* ---- wait events ------------------------------------------------ */
    case IOCTL_SERIAL_SET_WAIT_MASK: {
        PULONG p;
        WDFREQUEST w;
        if (NT_SUCCESS(status = IN_BUF(ULONG, p))) {
            WdfSpinLockAcquire(ctx->Lock);
            ctx->WaitMask = *p;
            ctx->HistoryMask = 0;
            WdfSpinLockRelease(ctx->Lock);
            /* A new mask completes any pending wait with 0 */
            while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(ctx->PendingWaits, &w))) {
                PULONG o;
                if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(w, sizeof(ULONG), (PVOID *)&o, NULL))) {
                    *o = 0;
                    WdfRequestCompleteWithInformation(w, STATUS_SUCCESS, sizeof(ULONG));
                } else {
                    WdfRequestComplete(w, STATUS_SUCCESS);
                }
            }
        }
        break;
    }
    case IOCTL_SERIAL_GET_WAIT_MASK: {
        PULONG p;
        if (NT_SUCCESS(status = OUT_BUF(ULONG, p))) { *p = ctx->WaitMask; info = sizeof(ULONG); }
        break;
    }
    case IOCTL_SERIAL_WAIT_ON_MASK: {
        PULONG p;
        ULONG hist, mask;
        if (!NT_SUCCESS(status = OUT_BUF(ULONG, p))) break;

        WdfSpinLockAcquire(ctx->Lock);
        mask = ctx->WaitMask;
        hist = ctx->HistoryMask;
        if (hist) ctx->HistoryMask = 0;
        WdfSpinLockRelease(ctx->Lock);

        if (mask == 0) { status = STATUS_INVALID_PARAMETER; break; }
        if (hist) { *p = hist; info = sizeof(ULONG); break; }

        status = WdfRequestForwardToIoQueue(Request, ctx->PendingWaits);
        if (NT_SUCCESS(status)) {
            /* An event may have been recorded in between: re-check history */
            MusbSignalEvents(ctx, 0);
            return;
        }
        break;
    }

    default:
        MUSB_DBG("unsupported IOCTL 0x%08X", Code);
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, info);
}
