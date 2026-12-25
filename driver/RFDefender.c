// USB-to-HID UMDF 2 minidriver. No desktop service or virtual bus.
// The physical USB interface stays 2563:0575. Its one HID gamepad collection
// speaks the Windows Sixaxis protocol for PCSX2 and RPCS3.
#include <windows.h>
#include <wdf.h>
#include <usb.h>
#include <wdfusb.h>
#include <hidport.h>
#include "protocol.h"
#include "recovery.h"

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD RfAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE RfPrepare;
EVT_WDF_DEVICE_D0_ENTRY RfStart;
EVT_WDF_DEVICE_D0_EXIT RfStop;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL RfIo;
static DWORD WINAPI RfReadLoop(void *context);

typedef struct RF_DEVICE {
    WDFUSBDEVICE usb;
    WDFUSBPIPE inPipe, outPipe;
    ULONG packetSize;
    BOOLEAN singleFunction;
    RF_RECOVERY recovery;
    WDFQUEUE pending;
    SRWLOCK lock, motors;
    RF_REPORTS report;
    BOOLEAN dirty, running;
    UCHAR previous[8];
    ULONGLONG retry;
    HANDLE worker, finish;
    volatile LONG completed, attempts, lastSize, errors, lastError, resetStatus, resetCount;
    volatile LONG portResult;
    LONG idleStatus, reportStatus;
    ULONG reportBytes;
} RF_DEVICE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(RF_DEVICE, RfDevice);
static void RfWriteMotorLocked(RF_DEVICE *, UCHAR *);

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG c;
    WDF_DRIVER_CONFIG_INIT(&c, RfAdd);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &c, WDF_NO_HANDLE);
}

NTSTATUS RfAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES a;
    WDF_IO_QUEUE_CONFIG q;
    WDFDEVICE device;
    RF_DEVICE *c;
    NTSTATUS s;
    UNREFERENCED_PARAMETER(driver);
    WdfFdoInitSetFilter(init);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = RfPrepare;
    pnp.EvtDeviceD0Entry = RfStart;
    pnp.EvtDeviceD0Exit = RfStop;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, RF_DEVICE);
    a.ExecutionLevel = WdfExecutionLevelPassive;
    s = WdfDeviceCreate(&init, &a, &device);
    if (!NT_SUCCESS(s)) return s;
    c = RfDevice(device);
    InitializeSRWLock(&c->lock);
    InitializeSRWLock(&c->motors);
    rf_neutral(&c->report);
    WDF_IO_QUEUE_CONFIG_INIT(&q,WdfIoQueueDispatchManual);
    q.PowerManaged = WdfFalse;
    s = WdfIoQueueCreate(device,&q,WDF_NO_OBJECT_ATTRIBUTES,&c->pending);
    if (!NT_SUCCESS(s)) return s;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&q,WdfIoQueueDispatchParallel);
    q.PowerManaged = WdfFalse;
    q.EvtIoDeviceControl = RfIo;
    return WdfIoQueueCreate(device,&q,WDF_NO_OBJECT_ATTRIBUTES,WDF_NO_HANDLE);
}

NTSTATUS RfPrepare(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    RF_DEVICE *c = RfDevice(device);
    USB_DEVICE_DESCRIPTOR desc;
    WDF_USB_DEVICE_SELECT_CONFIG_PARAMS cfg;
    WDFUSBINTERFACE iface;
    NTSTATUS s;
    UNREFERENCED_PARAMETER(raw);
    UNREFERENCED_PARAMETER(translated);
    if (c->inPipe) return STATUS_SUCCESS;
    if (!c->usb) {
        s = WdfUsbTargetDeviceCreate(device,WDF_NO_OBJECT_ATTRIBUTES,&c->usb);
        if (!NT_SUCCESS(s)) return s;
    }
    WdfUsbTargetDeviceGetDeviceDescriptor(c->usb,&desc);
    if (desc.idVendor!=0x2563 || desc.idProduct!=0x0575 || desc.bcdDevice!=0x0100)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    WDF_USB_DEVICE_SELECT_CONFIG_PARAMS_INIT_SINGLE_INTERFACE(&cfg);
    s = WdfUsbTargetDeviceSelectConfig(c->usb,WDF_NO_OBJECT_ATTRIBUTES,&cfg);
    if (!NT_SUCCESS(s)) return s;
    iface = cfg.Types.SingleInterface.ConfiguredUsbInterface;
    c->singleFunction=(WdfUsbTargetDeviceGetNumInterfaces(c->usb)==1 &&
                       WdfUsbInterfaceGetNumConfiguredPipes(iface)<=2);
    for (UCHAR i=0; i<WdfUsbInterfaceGetNumConfiguredPipes(iface); ++i) {
        WDF_USB_PIPE_INFORMATION info;
        WDF_USB_PIPE_INFORMATION_INIT(&info);
        WDFUSBPIPE pipe = WdfUsbInterfaceGetConfiguredPipe(iface,i,&info);
        if (!pipe || info.PipeType!=WdfUsbPipeTypeInterrupt) continue;
        if (WdfUsbTargetPipeIsInEndpoint(pipe) && info.MaximumPacketSize>=RF_RAW_SIZE &&
            info.MaximumPacketSize<=64) {
            c->packetSize=info.MaximumPacketSize;
            c->inPipe = pipe;
        } else if (WdfUsbTargetPipeIsOutEndpoint(pipe) && info.MaximumPacketSize>=8) {
            WdfUsbTargetPipeSetNoMaximumPacketSizeCheck(pipe);
            c->outPipe = pipe;
        }
    }
    if (!c->inPipe) return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

// Mirror the ordinary HidUsb class handshake for this receiver. No vendor
// writes or DS3 pairing commands. A failed SET_IDLE is optional per HID.
static NTSTATUS RfReadDescriptor(RF_DEVICE *c, WDF_REQUEST_SEND_OPTIONS *opt, ULONG *received)
{
    WDF_MEMORY_DESCRIPTOR m;
    WDF_USB_CONTROL_SETUP_PACKET setup;
    UCHAR buffer[201]={0};
    WDF_USB_CONTROL_SETUP_PACKET_INIT_CLASS(&setup,BmRequestDeviceToHost,BmRequestToInterface,USB_REQUEST_GET_DESCRIPTOR,0x2200,0);
    setup.Packet.bm.Request.Type=BmRequestStandard;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&m,buffer,sizeof(buffer));
    return WdfUsbTargetDeviceSendControlTransferSynchronously(c->usb,NULL,opt,&setup,&m,received);
}

static void RfHidStart(RF_DEVICE *c)
{
    WDF_REQUEST_SEND_OPTIONS opt;
    WDF_USB_CONTROL_SETUP_PACKET setup;
    ULONG n=0;
    WDF_REQUEST_SEND_OPTIONS_INIT(&opt,WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opt,WDF_REL_TIMEOUT_IN_MS(500));
    WDF_USB_CONTROL_SETUP_PACKET_INIT_CLASS(&setup,BmRequestHostToDevice,BmRequestToInterface,0x0a,0,0);
    c->idleStatus=WdfUsbTargetDeviceSendControlTransferSynchronously(c->usb,NULL,&opt,&setup,NULL,&n);
    c->reportStatus=RfReadDescriptor(c,&opt,&c->reportBytes);
}

NTSTATUS RfStart(WDFDEVICE device,WDF_POWER_DEVICE_STATE from)
{
    RF_DEVICE *c=RfDevice(device);
    UNREFERENCED_PARAMETER(from);
    rf_quiet(&c->recovery);
    RfHidStart(c);
    AcquireSRWLockExclusive(&c->lock);
    rf_neutral(&c->report);
    c->dirty=TRUE;
    ReleaseSRWLockExclusive(&c->lock);
    NTSTATUS s=WdfIoTargetStart(WdfUsbTargetPipeGetIoTarget(c->inPipe));
    if (NT_SUCCESS(s)) {
        c->finish=CreateEventW(NULL,TRUE,FALSE,NULL);
        if (c->finish) c->worker=CreateThread(NULL,0,RfReadLoop,c,0,NULL);
        if (!c->finish || !c->worker) {
            if (c->finish) CloseHandle(c->finish);
            c->finish=NULL;
            WdfIoTargetStop(WdfUsbTargetPipeGetIoTarget(c->inPipe),WdfIoTargetCancelSentIo);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        AcquireSRWLockExclusive(&c->motors);
        c->running=TRUE;
        c->retry=0;
        ZeroMemory(c->previous,sizeof(c->previous));
        ReleaseSRWLockExclusive(&c->motors);
    }
    return s;
}

NTSTATUS RfStop(WDFDEVICE device,WDF_POWER_DEVICE_STATE to)
{
    RF_DEVICE *c=RfDevice(device);
    UNREFERENCED_PARAMETER(to);
    if (c->finish) SetEvent(c->finish);
    AcquireSRWLockExclusive(&c->motors);
    if (c->running && c->outPipe && (c->previous[2] || c->previous[3])) {
        UCHAR stop[8]={2,8,0,0,255,0,0,0};
        RfWriteMotorLocked(c,stop);
    }
    c->running=FALSE;
    ReleaseSRWLockExclusive(&c->motors);
    WdfIoTargetStop(WdfUsbTargetPipeGetIoTarget(c->inPipe),WdfIoTargetCancelSentIo);
    if (c->worker) {
        WaitForSingleObject(c->worker,INFINITE);
        CloseHandle(c->worker);
        c->worker=NULL;
    }
    if (c->finish) { CloseHandle(c->finish); c->finish=NULL; }
    AcquireSRWLockExclusive(&c->lock);
    rf_neutral(&c->report);
    c->dirty=TRUE;
    ReleaseSRWLockExclusive(&c->lock);
    return STATUS_SUCCESS;
}

static void RfCopy(WDFREQUEST req,const void* src,size_t len)
{
    PVOID dst=NULL;
    NTSTATUS s=WdfRequestRetrieveOutputBuffer(req,len,&dst,NULL);
    if (NT_SUCCESS(s)) CopyMemory(dst,src,len);
    WdfRequestCompleteWithInformation(req,s,NT_SUCCESS(s)?len:0);
}

static void RfPublish(RF_DEVICE *c, const RF_REPORTS *updated)
{
    WDFREQUEST req=NULL;
    AcquireSRWLockExclusive(&c->lock);
    c->report=*updated;
    c->dirty=!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->pending,&req));
    ReleaseSRWLockExclusive(&c->lock);
    if (req) RfCopy(req,updated->input,sizeof(updated->input));
}

static BOOLEAN RfPacket(RF_DEVICE *c, const UCHAR *raw, ULONG bytes)
{
    RF_REPORTS updated;
    // Only the first 19 bytes contain controls. A short transfer may omit
    // trailing sensor bytes. Accept it only when all pressures were received.
    if (bytes < 19 || bytes > c->packetSize) return FALSE;
    UCHAR packet[RF_RAW_SIZE]={0};
    CopyMemory(packet,raw,19);
    if (!rf_convert(packet,RF_RAW_SIZE,&updated)) return FALSE;
    InterlockedIncrement(&c->completed);
    InterlockedExchange(&c->lastSize,(LONG)bytes);
    if (c->portResult & 0x10) InterlockedAnd(&c->portResult,~0x10);
    RfPublish(c,&updated);
    return TRUE;
}

static BOOLEAN RfStopping(RF_DEVICE *c)
{
    return WaitForSingleObject(c->finish,0)!=WAIT_TIMEOUT;
}

// UMDF has no IsConnectedSynchronous. Confirm the device still answers a
// standard, read-only control request before escalating to a USB port reset.
static BOOLEAN RfResponds(RF_DEVICE *c)
{
    WDF_USB_CONTROL_SETUP_PACKET setup;
    WDF_MEMORY_DESCRIPTOR mem;
    WDF_REQUEST_SEND_OPTIONS opt;
    USHORT flags=0;
    ULONG n=0;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mem,&flags,sizeof(flags));
    WDF_USB_CONTROL_SETUP_PACKET_INIT_GET_STATUS(&setup,BmRequestToDevice,0);
    WDF_REQUEST_SEND_OPTIONS_INIT(&opt,WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opt,WDF_REL_TIMEOUT_IN_MS(250));
    NTSTATUS s=WdfUsbTargetDeviceSendControlTransferSynchronously(c->usb,NULL,&opt,&setup,&mem,&n);
    if (NT_SUCCESS(s) && n==sizeof(flags)) return TRUE;
    if (RfStopping(c) || s==STATUS_NO_SUCH_DEVICE || s==STATUS_DEVICE_NOT_CONNECTED ||
        s==STATUS_DELETE_PENDING || s==STATUS_DEVICE_REMOVED) return FALSE;
    n=0;
    s=RfReadDescriptor(c,&opt,&n);
    return NT_SUCCESS(s) && n>0 && n==c->reportBytes;
}

// Called only by the single reader after the previous transfer completed.
// Serialize with OUT and D0 exit. Never reset the parent hub or cycle power.
static void RfRecover(RF_DEVICE *c, int escalate)
{
    WDFIOTARGET in=WdfUsbTargetPipeGetIoTarget(c->inPipe);
    WDFIOTARGET out=c->outPipe ? WdfUsbTargetPipeGetIoTarget(c->outPipe) : NULL;
    WDF_REQUEST_SEND_OPTIONS opt;
    NTSTATUS s=STATUS_CANCELLED, started;
    AcquireSRWLockExclusive(&c->motors);
    if (RfStopping(c)) goto done;
    if (escalate && (!c->singleFunction || !RfResponds(c))) {
        InterlockedExchange(&c->portResult,0x20 | 0x10);
        escalate=0;
    }
    if (RfStopping(c)) goto done;
    WdfIoTargetStop(in,WdfIoTargetCancelSentIo);
    InterlockedIncrement(&c->resetCount);
    if (escalate) {
        // Follow the WDF USB-pipes sample: quiesce all data pipes, leave
        // the control target running for the reset. UMDF sends its reset
        // through this target without IGNORE_TARGET_STATE. There is no
        // concurrent control request; the D0 reader performs all of them.
        if (out) WdfIoTargetStop(out,WdfIoTargetCancelSentIo);
        if (!RfStopping(c)) s=WdfUsbTargetDeviceResetPortSynchronously(c->usb);
        if (out) {
            started=WdfIoTargetStart(out);
            if (!NT_SUCCESS(started)) s=started;
        }
        if (!RfStopping(c) && s!=STATUS_DEVICE_NOT_CONNECTED && s!=STATUS_NO_SUCH_DEVICE &&
            s!=STATUS_DEVICE_REMOVED && s!=STATUS_DELETE_PENDING) {
            RfHidStart(c);
            if (NT_SUCCESS(s)) {
                ZeroMemory(c->previous,sizeof(c->previous));
                c->retry=0;
            }
        }
    } else {
        WDF_REQUEST_SEND_OPTIONS_INIT(&opt,WDF_REQUEST_SEND_OPTION_TIMEOUT |
                                          WDF_REQUEST_SEND_OPTION_IGNORE_TARGET_STATE);
        WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opt,WDF_REL_TIMEOUT_IN_MS(250));
        if (!RfStopping(c)) s=WdfUsbTargetPipeAbortSynchronously(c->inPipe,NULL,&opt);
        if (!RfStopping(c) && s!=STATUS_NO_SUCH_DEVICE && s!=STATUS_DEVICE_NOT_CONNECTED)
            s=WdfUsbTargetPipeResetSynchronously(c->inPipe,NULL,&opt);
    }
    if (!RfStopping(c)) {
        started=WdfIoTargetStart(in);
        if (!NT_SUCCESS(started)) s=started;
        if (escalate) InterlockedExchange(&c->portResult,(NT_SUCCESS(s) ? 0x80 : 0x40) | 0x10);
    }
    InterlockedExchange(&c->resetStatus,s);
done:
    ReleaseSRWLockExclusive(&c->motors);
}

// One bounded interrupt transfer at a time. Owned by the device only in D0.
// The dongle can stay silent for seconds while no controls have changed.
static DWORD WINAPI RfReadLoop(void *context)
{
    RF_DEVICE *c=(RF_DEVICE*)context;
    UCHAR data[64];
    WDF_REQUEST_SEND_OPTIONS opt;
    WDF_MEMORY_DESCRIPTOR m;
    WDF_REQUEST_SEND_OPTIONS_INIT(&opt,WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opt,WDF_REL_TIMEOUT_IN_MS(500));
    if (WaitForSingleObject(c->finish,180)!=WAIT_TIMEOUT) return 0;
    while (!RfStopping(c)) {
        ULONG n=0;
        InterlockedIncrement(&c->attempts);
        // Match wMaxPacketSize. A normal report is a 27-byte short transfer.
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&m,data,c->packetSize);
        NTSTATUS status=WdfUsbTargetPipeReadSynchronously(c->inPipe,NULL,&opt,&m,&n);
        if (RfStopping(c)) break;
        if (status==STATUS_IO_TIMEOUT || status==STATUS_TIMEOUT || status==STATUS_CANCELLED) {
            rf_quiet(&c->recovery);
            if (status==STATUS_CANCELLED && WaitForSingleObject(c->finish,20)!=WAIT_TIMEOUT) break;
            continue;
        }
        if (NT_SUCCESS(status)) {
            if (RfPacket(c,data,n)) { rf_received(&c->recovery); continue; }
            status=STATUS_DEVICE_DATA_ERROR;
        }
        InterlockedIncrement(&c->errors);
        InterlockedExchange(&c->lastError,status);
        BOOLEAN removed=(status==STATUS_DEVICE_NOT_CONNECTED || status==STATUS_NO_SUCH_DEVICE ||
                         status==STATUS_DELETE_PENDING || status==STATUS_DEVICE_REMOVED);
        RF_ACTION action=rf_failed(&c->recovery,GetTickCount64());
        if (action.release || removed) {
            RF_REPORTS neutral;
            InterlockedOr(&c->portResult,0x10);
            rf_neutral(&neutral);
            RfPublish(c,&neutral);
        }
        if (removed) break;
        if (action.delay_ms && WaitForSingleObject(c->finish,action.delay_ms)!=WAIT_TIMEOUT) break;
        RfRecover(c,action.reset_port);
    }
    return 0;
}

static void RfWriteMotorLocked(RF_DEVICE *c, UCHAR *data)
{
    WDF_MEMORY_DESCRIPTOR mem;
    WDF_REQUEST_SEND_OPTIONS opt;
    ULONG sent=0;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mem,data,RF_RUMBLE_SIZE);
    WDF_REQUEST_SEND_OPTIONS_INIT(&opt,WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opt,WDF_REL_TIMEOUT_IN_MS(80));
    NTSTATUS s=WdfUsbTargetPipeWriteSynchronously(c->outPipe,NULL,&opt,&mem,&sent);
    if (NT_SUCCESS(s) && sent==RF_RUMBLE_SIZE) CopyMemory(c->previous,data,RF_RUMBLE_SIZE);
    else c->retry=GetTickCount64()+1000;
}

static void RfMotor(RF_DEVICE* c,const UCHAR* src,size_t bytes)
{
    UCHAR data[RF_RUMBLE_SIZE];
    if (!rf_rumble(src,bytes,data)) return;
    AcquireSRWLockExclusive(&c->motors);
    if (c->running && c->outPipe && GetTickCount64()>=c->retry &&
        (data[2]!=c->previous[2] || data[3]!=c->previous[3])) {
        RfWriteMotorLocked(c,data);
    }
    ReleaseSRWLockExclusive(&c->motors);
}

void RfIo(WDFQUEUE queue,WDFREQUEST r,size_t outBytes,size_t inBytes,ULONG code)
{
    static const HID_DESCRIPTOR desc={
        sizeof(HID_DESCRIPTOR),HID_HID_DESCRIPTOR_TYPE,0x0111,0,1,
        {{HID_REPORT_DESCRIPTOR_TYPE,sizeof(rf_report_descriptor)}}
    };
    static const HID_DEVICE_ATTRIBUTES attrs={sizeof(HID_DEVICE_ATTRIBUTES),0x054c,0x0268,0x0100,{0}};
    static const WCHAR name[]=L"Retro Fighters Defender";
    static const WCHAR maker[]=L"Retro Fighters";
    RF_DEVICE *c=RfDevice(WdfIoQueueGetDevice(queue));
    RF_REPORTS snap;
    NTSTATUS s=STATUS_NOT_SUPPORTED;
    PVOID src=NULL;
    size_t bytes=0;
    UNREFERENCED_PARAMETER(outBytes);
    UNREFERENCED_PARAMETER(inBytes);
    switch (code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR: RfCopy(r,&desc,sizeof(desc)); return;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES: RfCopy(r,&attrs,sizeof(attrs)); return;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR: RfCopy(r,rf_report_descriptor,sizeof(rf_report_descriptor)); return;
    case IOCTL_HID_GET_STRING:
        s=WdfRequestRetrieveInputBuffer(r,sizeof(ULONG),&src,NULL);
        if (NT_SUCCESS(s)) {
            ULONG id=0;
            CopyMemory(&id,src,sizeof(id));
            switch (id & 0xffff) {
            case HID_STRING_ID_IPRODUCT: RfCopy(r,name,sizeof(name)); return;
            case HID_STRING_ID_IMANUFACTURER: RfCopy(r,maker,sizeof(maker)); return;
            default: s=STATUS_NOT_SUPPORTED; break;
            }
        }
        break;
    case IOCTL_HID_READ_REPORT:
        AcquireSRWLockExclusive(&c->lock);
        if (c->dirty) {
            snap=c->report;
            c->dirty=FALSE;
            ReleaseSRWLockExclusive(&c->lock);
            RfCopy(r,snap.input,sizeof(snap.input));
            return;
        }
        s=WdfRequestForwardToIoQueue(r,c->pending);
        ReleaseSRWLockExclusive(&c->lock);
        if (NT_SUCCESS(s)) return;
        break;
    case IOCTL_UMDF_HID_GET_INPUT_REPORT:
    case IOCTL_UMDF_HID_GET_FEATURE:
        AcquireSRWLockShared(&c->lock);
        snap=c->report;
        ReleaseSRWLockShared(&c->lock);
        if (code==IOCTL_UMDF_HID_GET_FEATURE) {
            // Driver telemetry in the unused bytes after the battery state
            // and before sensors. HIDClass forces ReportID 0 on this device.
            UCHAR *diag=snap.feature+31;
            diag[0]=(UCHAR)c->attempts;
            diag[1]=(UCHAR)c->completed;
            diag[2]=(UCHAR)(c->completed>>8);
            diag[3]=(UCHAR)c->resetCount;
            // Last port request: 80 completed, 40 failed, 20 skipped.
            // Bit 10 stays set until a new valid USB report confirms recovery.
            diag[4]=(UCHAR)(c->portResult | (!NT_SUCCESS(c->resetStatus) ? 1 : 0));
            diag[5]=(UCHAR)c->lastSize;
            diag[6]=(UCHAR)c->errors;
            diag[7]=(UCHAR)c->lastError;
            diag[8]=(UCHAR)(c->lastError>>8);
            diag[9]=(UCHAR)c->reportBytes;
            RfCopy(r,snap.feature,sizeof(snap.feature));
        }
        else RfCopy(r,snap.input,sizeof(snap.input));
        return;
    case IOCTL_HID_WRITE_REPORT:
    case IOCTL_UMDF_HID_SET_OUTPUT_REPORT:
        s=WdfRequestRetrieveInputBuffer(r,1,&src,&bytes);
        if (NT_SUCCESS(s)) {
            RfMotor(c,(const UCHAR*)src,bytes);
            WdfRequestCompleteWithInformation(r,STATUS_SUCCESS,bytes);
            return;
        }
        break;
    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
        s=STATUS_SUCCESS;
        break;
    }
    WdfRequestComplete(r,s);
}
