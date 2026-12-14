/*++

Copyright (c) Microsoft Corporation

Modified by Vibe42, LLC: derived from the IndirectDisplay sample (IddSampleDriver) in
microsoft/Windows-driver-samples. Changes:
    * two monitors, plugged and unplugged by requests on the GUID_DEVINTERFACE_VIBE42_DISPLAY interface: a main one
      with a fixed EDID, and a custody one whose size and identity come with the request;
    * the swap-chain loop waits on both the new-frame and the terminate event, retries
      DXGI_ERROR_ACCESS_LOST with backoff, reuses the D3D device per render adapter LUID and
      deletes the swap chain when no device can be created (ported from Virtual Display Driver, MIT);
    * no C++ exceptions, no tracing, no file, registry or pipe access.

Environment:

    User Mode, UMDF

--*/

#include "Driver.h"
#include "Edid.h"

#include <new>
#include <initguid.h>
#include "Ioctl.h"

using namespace Vibe42;
using namespace Microsoft::WRL;

static_assert(IOCTL_VIBE42_DISPLAY_GET_STATE == 0xA0426000, "GET_STATE code mismatch");
static_assert(IOCTL_VIBE42_DISPLAY_PLUG == 0xA042A004, "PLUG code mismatch");
static_assert(IOCTL_VIBE42_DISPLAY_UNPLUG == 0xA042A008, "UNPLUG code mismatch");
static_assert(IOCTL_VIBE42_DISPLAY_PLUG_CUSTODY == 0xA042A00C, "PLUG_CUSTODY code mismatch");
static_assert(IOCTL_VIBE42_DISPLAY_UNPLUG_CUSTODY == 0xA042A010, "UNPLUG_CUSTODY code mismatch");
static_assert(sizeof(VIBE42_DISPLAY_STATE) == 8, "state must be 8 bytes");
static_assert(sizeof(VIBE42_DISPLAY_CUSTODY) == 20, "custody request must be 20 bytes");

namespace
{
    struct MonitorMode
    {
        DWORD Width;
        DWORD Height;
        DWORD VSync;
    };

    constexpr MonitorMode s_Modes[] =
    {
        { 1920, 1080, 60 },
        { 2560, 1440, 60 },
        { 1600,  900, 60 },
        { 1280,  720, 60 },
    };

    constexpr DWORD s_PreferredModeIndex = 0;

    // {4c42062a-7c7f-48ed-98e3-6dca0f47bd3d}
    constexpr GUID s_MonitorContainerId =
        { 0x4c42062a, 0x7c7f, 0x48ed, { 0x98, 0xe3, 0x6d, 0xca, 0x0f, 0x47, 0xbd, 0x3d } };

    // Data1 is replaced by the serial number, so that every identity is a separate physical device to the OS.
    // {00000000-2b8e-4f1b-9d5a-61c7e0a4d92f}
    constexpr GUID s_CustodyContainerId =
        { 0x00000000, 0x2b8e, 0x4f1b, { 0x9d, 0x5a, 0x61, 0xc7, 0xe0, 0xa4, 0xd9, 0x2f } };

    constexpr DWORD s_AccessLostMaxRetries = 5;
    constexpr DWORD s_AccessLostMaxDelayMs = 100;
}

#pragma region helpers

static inline void FillSignalInfo(DISPLAYCONFIG_VIDEO_SIGNAL_INFO& Mode, DWORD Width, DWORD Height, DWORD VSync, bool bMonitorMode)
{
    Mode.totalSize.cx = Mode.activeSize.cx = Width;
    Mode.totalSize.cy = Mode.activeSize.cy = Height;

    // See https://docs.microsoft.com/en-us/windows/win32/api/wingdi/ns-wingdi-displayconfig_video_signal_info
    Mode.AdditionalSignalInfo.vSyncFreqDivider = bMonitorMode ? 0 : 1;
    Mode.AdditionalSignalInfo.videoStandard = 255;

    Mode.vSyncFreq.Numerator = VSync;
    Mode.vSyncFreq.Denominator = 1;
    Mode.hSyncFreq.Numerator = VSync * Height;
    Mode.hSyncFreq.Denominator = 1;

    Mode.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;

    Mode.pixelRate = ((UINT64) VSync) * ((UINT64) Width) * ((UINT64) Height);
}

static IDDCX_MONITOR_MODE CreateIddCxMonitorMode(DWORD Width, DWORD Height, DWORD VSync, IDDCX_MONITOR_MODE_ORIGIN Origin)
{
    IDDCX_MONITOR_MODE Mode = {};

    Mode.Size = sizeof(Mode);
    Mode.Origin = Origin;
    FillSignalInfo(Mode.MonitorVideoSignalInfo, Width, Height, VSync, true);

    return Mode;
}

static IDDCX_TARGET_MODE CreateIddCxTargetMode(DWORD Width, DWORD Height, DWORD VSync)
{
    IDDCX_TARGET_MODE Mode = {};

    Mode.Size = sizeof(Mode);
    FillSignalInfo(Mode.TargetVideoSignalInfo.targetVideoSignalInfo, Width, Height, VSync, false);

    return Mode;
}

#pragma endregion

extern "C" DRIVER_INITIALIZE DriverEntry;

EVT_WDF_DRIVER_DEVICE_ADD Vibe42DisplayDeviceAdd;
EVT_WDF_DEVICE_D0_ENTRY Vibe42DisplayDeviceD0Entry;

EVT_IDD_CX_DEVICE_IO_CONTROL Vibe42DisplayIoDeviceControl;

EVT_IDD_CX_ADAPTER_INIT_FINISHED Vibe42DisplayAdapterInitFinished;
EVT_IDD_CX_ADAPTER_COMMIT_MODES Vibe42DisplayAdapterCommitModes;

EVT_IDD_CX_PARSE_MONITOR_DESCRIPTION Vibe42DisplayParseMonitorDescription;
EVT_IDD_CX_MONITOR_GET_DEFAULT_DESCRIPTION_MODES Vibe42DisplayMonitorGetDefaultModes;
EVT_IDD_CX_MONITOR_QUERY_TARGET_MODES Vibe42DisplayMonitorQueryModes;

EVT_IDD_CX_MONITOR_ASSIGN_SWAPCHAIN Vibe42DisplayMonitorAssignSwapChain;
EVT_IDD_CX_MONITOR_UNASSIGN_SWAPCHAIN Vibe42DisplayMonitorUnassignSwapChain;

struct IndirectDeviceContextWrapper
{
    IndirectDeviceContext* pContext;

    void Cleanup()
    {
        delete pContext;
        pContext = nullptr;
    }
};

struct IndirectMonitorContextWrapper
{
    IndirectMonitorContext* pContext;

    void Cleanup()
    {
        delete pContext;
        pContext = nullptr;
    }
};

WDF_DECLARE_CONTEXT_TYPE(IndirectDeviceContextWrapper);

WDF_DECLARE_CONTEXT_TYPE(IndirectMonitorContextWrapper);

static IndirectDeviceContext* GetDeviceContext(WDFOBJECT Object)
{
    auto* pWrapper = WdfObjectGet_IndirectDeviceContextWrapper(Object);
    return pWrapper ? pWrapper->pContext : nullptr;
}

static IndirectMonitorContext* GetMonitorContext(WDFOBJECT Object)
{
    auto* pWrapper = WdfObjectGet_IndirectMonitorContextWrapper(Object);
    return pWrapper ? pWrapper->pContext : nullptr;
}

extern "C" BOOL WINAPI DllMain(
    _In_ HINSTANCE hInstance,
    _In_ UINT dwReason,
    _In_opt_ LPVOID lpReserved)
{
    UNREFERENCED_PARAMETER(hInstance);
    UNREFERENCED_PARAMETER(lpReserved);
    UNREFERENCED_PARAMETER(dwReason);

    return TRUE;
}

_Use_decl_annotations_
extern "C" NTSTATUS DriverEntry(
    PDRIVER_OBJECT  pDriverObject,
    PUNICODE_STRING pRegistryPath
)
{
    WDF_DRIVER_CONFIG Config;

    WDF_OBJECT_ATTRIBUTES Attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&Attributes);

    WDF_DRIVER_CONFIG_INIT(&Config, Vibe42DisplayDeviceAdd);

    return WdfDriverCreate(pDriverObject, pRegistryPath, &Attributes, &Config, WDF_NO_HANDLE);
}

_Use_decl_annotations_
NTSTATUS Vibe42DisplayDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT pDeviceInit)
{
    NTSTATUS Status = STATUS_SUCCESS;
    WDF_PNPPOWER_EVENT_CALLBACKS PnpPowerCallbacks;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&PnpPowerCallbacks);
    PnpPowerCallbacks.EvtDeviceD0Entry = Vibe42DisplayDeviceD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(pDeviceInit, &PnpPowerCallbacks);

    IDD_CX_CLIENT_CONFIG IddConfig;
    IDD_CX_CLIENT_CONFIG_INIT(&IddConfig);

    // IddCx redirects IoDeviceControl requests to an internal queue, so custom requests arrive through this callback.
    IddConfig.EvtIddCxDeviceIoControl = Vibe42DisplayIoDeviceControl;

    IddConfig.EvtIddCxAdapterInitFinished = Vibe42DisplayAdapterInitFinished;

    IddConfig.EvtIddCxParseMonitorDescription = Vibe42DisplayParseMonitorDescription;
    IddConfig.EvtIddCxMonitorGetDefaultDescriptionModes = Vibe42DisplayMonitorGetDefaultModes;
    IddConfig.EvtIddCxMonitorQueryTargetModes = Vibe42DisplayMonitorQueryModes;
    IddConfig.EvtIddCxAdapterCommitModes = Vibe42DisplayAdapterCommitModes;
    IddConfig.EvtIddCxMonitorAssignSwapChain = Vibe42DisplayMonitorAssignSwapChain;
    IddConfig.EvtIddCxMonitorUnassignSwapChain = Vibe42DisplayMonitorUnassignSwapChain;

    Status = IddCxDeviceInitConfig(pDeviceInit, &IddConfig);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    WDF_OBJECT_ATTRIBUTES Attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attr, IndirectDeviceContextWrapper);
    Attr.EvtCleanupCallback = [](WDFOBJECT Object)
    {
        auto* pWrapper = WdfObjectGet_IndirectDeviceContextWrapper(Object);
        if (pWrapper)
        {
            pWrapper->Cleanup();
        }
    };

    WDFDEVICE Device = nullptr;
    Status = WdfDeviceCreate(&pDeviceInit, &Attr, &Device);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = WdfDeviceCreateDeviceInterface(Device, &GUID_DEVINTERFACE_VIBE42_DISPLAY, nullptr);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = IddCxDeviceInitialize(Device);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    auto* pWrapper = WdfObjectGet_IndirectDeviceContextWrapper(Device);
    if (!pWrapper)
    {
        return STATUS_INTERNAL_ERROR;
    }

    pWrapper->pContext = new (std::nothrow) IndirectDeviceContext(Device);
    if (!pWrapper->pContext)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS Vibe42DisplayDeviceD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    UNREFERENCED_PARAMETER(PreviousState);

    auto* pContext = GetDeviceContext(Device);
    if (!pContext)
    {
        return STATUS_INTERNAL_ERROR;
    }

    pContext->InitAdapter();

    return STATUS_SUCCESS;
}

#pragma region Direct3DDevice

HRESULT Direct3DDevice::Init(LUID RenderAdapterLuid)
{
    AdapterLuid = RenderAdapterLuid;
    DeviceContext.Reset();
    Device.Reset();
    Adapter.Reset();
    DxgiFactory.Reset();

    // The DXGI factory could be cached, but if a new render adapter appears on the system, a new factory needs to be
    // created. If caching is desired, check DxgiFactory->IsCurrent() each time and recreate the factory if !IsCurrent.
    HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&DxgiFactory));
    if (FAILED(hr))
    {
        return hr;
    }

    hr = DxgiFactory->EnumAdapterByLuid(AdapterLuid, IID_PPV_ARGS(&Adapter));
    if (FAILED(hr))
    {
        return hr;
    }

    // Create a D3D device using the render adapter. BGRA support is required by the WHQL test suite.
    hr = D3D11CreateDevice(Adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &Device, nullptr, &DeviceContext);
    if (FAILED(hr))
    {
        // If creating the D3D device failed, it's possible the render GPU was lost (e.g. detachable GPU) or else the
        // system is in a transient state.
        Device.Reset();
        DeviceContext.Reset();
        return hr;
    }

    return S_OK;
}

bool Direct3DDevice::IsUsableFor(LUID RenderAdapterLuid) const
{
    return Device
        && AdapterLuid.LowPart == RenderAdapterLuid.LowPart
        && AdapterLuid.HighPart == RenderAdapterLuid.HighPart
        && SUCCEEDED(Device->GetDeviceRemovedReason());
}

#pragma endregion

#pragma region SwapChainProcessor

SwapChainProcessor::SwapChainProcessor(IDDCX_SWAPCHAIN hSwapChain, ComPtr<ID3D11Device> Device, HANDLE NewFrameEvent)
    : m_hSwapChain(hSwapChain), m_Device(Device), m_hAvailableBufferEvent(NewFrameEvent)
{
}

SwapChainProcessor::~SwapChainProcessor()
{
    if (m_hThread.IsValid())
    {
        SetEvent(m_hTerminateEvent.Get());
        WaitForSingleObject(m_hThread.Get(), INFINITE);
    }
}

HRESULT SwapChainProcessor::Start()
{
    if (!m_hSwapChain || !m_Device || !m_hAvailableBufferEvent)
    {
        return E_INVALIDARG;
    }

    m_hTerminateEvent.Attach(CreateEvent(nullptr, FALSE, FALSE, nullptr));
    if (!m_hTerminateEvent.IsValid())
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    m_hThread.Attach(CreateThread(nullptr, 0, RunThread, this, 0, nullptr));
    if (!m_hThread.IsValid())
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    return S_OK;
}

DWORD CALLBACK SwapChainProcessor::RunThread(LPVOID Argument)
{
    reinterpret_cast<SwapChainProcessor*>(Argument)->Run();
    return 0;
}

void SwapChainProcessor::Run()
{
    // For improved performance, make use of the Multimedia Class Scheduler Service, which will intelligently
    // prioritize this thread for improved throughput in high CPU-load scenarios.
    DWORD AvTask = 0;
    HANDLE AvTaskHandle = AvSetMmThreadCharacteristicsW(L"Distribution", &AvTask);

    RunCore();

    // Always delete the swap-chain object when swap-chain processing loop terminates in order to kick the system to
    // provide a new swap-chain if necessary.
    if (m_hSwapChain)
    {
        WdfObjectDelete((WDFOBJECT)m_hSwapChain);
        m_hSwapChain = nullptr;
    }

    if (AvTaskHandle)
    {
        AvRevertMmThreadCharacteristics(AvTaskHandle);
    }
}

bool SwapChainProcessor::WaitForTerminate(DWORD Milliseconds)
{
    return WaitForSingleObject(m_hTerminateEvent.Get(), Milliseconds) != WAIT_TIMEOUT;
}

void SwapChainProcessor::RunCore()
{
    ComPtr<IDXGIDevice> DxgiDevice;
    HRESULT hr = m_Device.As(&DxgiDevice);
    if (FAILED(hr))
    {
        return;
    }

    IDARG_IN_SWAPCHAINSETDEVICE SetDevice = {};
    SetDevice.pDevice = DxgiDevice.Get();

    hr = IddCxSwapChainSetDevice(m_hSwapChain, &SetDevice);
    if (FAILED(hr))
    {
        return;
    }

    DWORD RetryDelayMs = 1;
    DWORD RetryCount = 0;

    for (;;)
    {
        ComPtr<IDXGIResource> AcquiredBuffer;

        IDARG_OUT_RELEASEANDACQUIREBUFFER Buffer = {};
        hr = IddCxSwapChainReleaseAndAcquireBuffer(m_hSwapChain, &Buffer);

        // AcquireBuffer immediately returns STATUS_PENDING if no buffer is yet available
        if (hr == E_PENDING)
        {
            HANDLE WaitHandles[] =
            {
                m_hAvailableBufferEvent,
                m_hTerminateEvent.Get()
            };
            DWORD WaitResult = WaitForMultipleObjects(ARRAYSIZE(WaitHandles), WaitHandles, FALSE, INFINITE);
            if (WaitResult == WAIT_OBJECT_0)
            {
                continue;
            }

            // Terminate requested, or the wait was abandoned or failed.
            break;
        }
        else if (SUCCEEDED(hr))
        {
            RetryDelayMs = 1;
            RetryCount = 0;

            // The surface carries a reference that the driver has to release. Frames are not consumed: the OS
            // composes the desktop and screen capture reads it back through Desktop Duplication.
            AcquiredBuffer.Attach(Buffer.MetaData.pSurface);
            AcquiredBuffer.Reset();

            hr = IddCxSwapChainFinishedProcessingFrame(m_hSwapChain);
            if (FAILED(hr))
            {
                break;
            }
        }
        else if (hr == DXGI_ERROR_ACCESS_LOST && RetryCount < s_AccessLostMaxRetries)
        {
            if (WaitForTerminate(RetryDelayMs))
            {
                break;
            }
            RetryDelayMs = RetryDelayMs * 2 > s_AccessLostMaxDelayMs ? s_AccessLostMaxDelayMs : RetryDelayMs * 2;
            RetryCount++;
        }
        else
        {
            // The swap-chain was likely abandoned (e.g. DXGI_ERROR_ACCESS_LOST), so exit the processing loop
            break;
        }
    }
}

#pragma endregion

#pragma region IndirectDeviceContext

IndirectDeviceContext::IndirectDeviceContext(_In_ WDFDEVICE WdfDevice) :
    m_WdfDevice(WdfDevice),
    m_Adapter(nullptr),
    m_Monitors{},
    m_AdapterReady(false)
{
    InitializeSRWLock(&m_MonitorLock);
    InitializeSRWLock(&m_DeviceLock);
}

IndirectDeviceContext::~IndirectDeviceContext()
{
}

void IndirectDeviceContext::InitAdapter()
{
    AcquireSRWLockExclusive(&m_MonitorLock);
    const bool AlreadyInitialized = m_Adapter != nullptr;
    ReleaseSRWLockExclusive(&m_MonitorLock);
    if (AlreadyInitialized)
    {
        return;
    }

    IDDCX_ADAPTER_CAPS AdapterCaps = {};
    AdapterCaps.Size = sizeof(AdapterCaps);

    AdapterCaps.MaxMonitorsSupported = MonitorCount;
    AdapterCaps.EndPointDiagnostics.Size = sizeof(AdapterCaps.EndPointDiagnostics);
    AdapterCaps.EndPointDiagnostics.GammaSupport = IDDCX_FEATURE_IMPLEMENTATION_NONE;
    AdapterCaps.EndPointDiagnostics.TransmissionType = IDDCX_TRANSMISSION_TYPE_WIRED_OTHER;

    AdapterCaps.EndPointDiagnostics.pEndPointFriendlyName = L"Vibe42 Display";
    AdapterCaps.EndPointDiagnostics.pEndPointManufacturerName = L"Vibe42, LLC";
    AdapterCaps.EndPointDiagnostics.pEndPointModelName = L"Vibe42 Display";

    IDDCX_ENDPOINT_VERSION Version = {};
    Version.Size = sizeof(Version);
    Version.MajorVer = 1;
    AdapterCaps.EndPointDiagnostics.pFirmwareVersion = &Version;
    AdapterCaps.EndPointDiagnostics.pHardwareVersion = &Version;

    WDF_OBJECT_ATTRIBUTES Attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attr, IndirectDeviceContextWrapper);

    IDARG_IN_ADAPTER_INIT AdapterInit = {};
    AdapterInit.WdfDevice = m_WdfDevice;
    AdapterInit.pCaps = &AdapterCaps;
    AdapterInit.ObjectAttributes = &Attr;

    // Start the initialization of the adapter, which will trigger the AdapterFinishInit callback later
    IDARG_OUT_ADAPTER_INIT AdapterInitOut = {};
    NTSTATUS Status = IddCxAdapterInitAsync(&AdapterInit, &AdapterInitOut);

    if (NT_SUCCESS(Status))
    {
        auto* pWrapper = WdfObjectGet_IndirectDeviceContextWrapper(AdapterInitOut.AdapterObject);
        if (pWrapper)
        {
            pWrapper->pContext = this;
        }

        AcquireSRWLockExclusive(&m_MonitorLock);
        m_Adapter = AdapterInitOut.AdapterObject;
        ReleaseSRWLockExclusive(&m_MonitorLock);
    }
}

void IndirectDeviceContext::FinishInit(IDDCX_ADAPTER AdapterObject, NTSTATUS AdapterInitStatus)
{
    AcquireSRWLockExclusive(&m_MonitorLock);
    m_Adapter = AdapterObject;
    m_AdapterReady = NT_SUCCESS(AdapterInitStatus) && AdapterObject != nullptr;
    ReleaseSRWLockExclusive(&m_MonitorLock);
}

NTSTATUS IndirectDeviceContext::CreateMonitorLocked(MonitorIndex Index, const BYTE* pEdid, const GUID& ContainerId, SIZE CustodySize)
{
    WDF_OBJECT_ATTRIBUTES Attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attr, IndirectMonitorContextWrapper);
    Attr.EvtCleanupCallback = [](WDFOBJECT Object)
    {
        auto* pWrapper = WdfObjectGet_IndirectMonitorContextWrapper(Object);
        if (pWrapper)
        {
            pWrapper->Cleanup();
        }
    };

    IDDCX_MONITOR_INFO MonitorInfo = {};
    MonitorInfo.Size = sizeof(MonitorInfo);
    MonitorInfo.MonitorType = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI;
    MonitorInfo.ConnectorIndex = Index;

    MonitorInfo.MonitorDescription.Size = sizeof(MonitorInfo.MonitorDescription);
    MonitorInfo.MonitorDescription.Type = IDDCX_MONITOR_DESCRIPTION_TYPE_EDID;
    MonitorInfo.MonitorDescription.DataSize = Vibe42Edid::BlockSize;
    MonitorInfo.MonitorDescription.pData = const_cast<BYTE*>(pEdid);

    MonitorInfo.MonitorContainerId = ContainerId;

    IDARG_IN_MONITORCREATE MonitorCreate = {};
    MonitorCreate.ObjectAttributes = &Attr;
    MonitorCreate.pMonitorInfo = &MonitorInfo;

    IDARG_OUT_MONITORCREATE MonitorCreateOut = {};
    NTSTATUS Status = IddCxMonitorCreate(m_Adapter, &MonitorCreate, &MonitorCreateOut);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    auto* pWrapper = WdfObjectGet_IndirectMonitorContextWrapper(MonitorCreateOut.MonitorObject);
    if (!pWrapper)
    {
        WdfObjectDelete(MonitorCreateOut.MonitorObject);
        return STATUS_INTERNAL_ERROR;
    }

    pWrapper->pContext = new (std::nothrow) IndirectMonitorContext(MonitorCreateOut.MonitorObject, this, CustodySize);
    if (!pWrapper->pContext)
    {
        WdfObjectDelete(MonitorCreateOut.MonitorObject);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    IDARG_OUT_MONITORARRIVAL ArrivalOut = {};
    Status = IddCxMonitorArrival(MonitorCreateOut.MonitorObject, &ArrivalOut);
    if (!NT_SUCCESS(Status))
    {
        WdfObjectDelete(MonitorCreateOut.MonitorObject);
        return Status;
    }

    m_Monitors[Index] = MonitorCreateOut.MonitorObject;
    return STATUS_SUCCESS;
}

NTSTATUS IndirectDeviceContext::PlugMainMonitor()
{
    // A stable container ID and EDID serial let the OS topology database remember this monitor.
    return PlugMonitor(MainMonitor, Vibe42Edid::Value.Data, s_MonitorContainerId, SIZE{});
}

NTSTATUS IndirectDeviceContext::PlugCustodyMonitor(const VIBE42_DISPLAY_CUSTODY& Custody)
{
    if (!Vibe42Edid::IsValidCustody(Custody))
    {
        return STATUS_INVALID_PARAMETER;
    }

    const Vibe42Edid::Block Edid = Vibe42Edid::MakeCustody(Custody);
    GUID ContainerId = s_CustodyContainerId;
    ContainerId.Data1 = Custody.SerialNumber;
    const SIZE Size = { static_cast<LONG>(Custody.Width), static_cast<LONG>(Custody.Height) };
    return PlugMonitor(CustodyMonitor, Edid.Data, ContainerId, Size);
}

NTSTATUS IndirectDeviceContext::PlugMonitor(MonitorIndex Index, const BYTE* pEdid, const GUID& ContainerId, SIZE CustodySize)
{
    NTSTATUS Status;

    AcquireSRWLockExclusive(&m_MonitorLock);
    if (!m_AdapterReady)
    {
        Status = STATUS_DEVICE_NOT_READY;
    }
    else if (m_Monitors[Index])
    {
        Status = STATUS_SUCCESS;
    }
    else
    {
        Status = CreateMonitorLocked(Index, pEdid, ContainerId, CustodySize);
    }
    ReleaseSRWLockExclusive(&m_MonitorLock);

    return Status;
}

NTSTATUS IndirectDeviceContext::UnplugMonitor(MonitorIndex Index)
{
    NTSTATUS Status;

    AcquireSRWLockExclusive(&m_MonitorLock);
    if (!m_AdapterReady)
    {
        Status = STATUS_DEVICE_NOT_READY;
    }
    else if (!m_Monitors[Index])
    {
        Status = STATUS_SUCCESS;
    }
    else
    {
        Status = IddCxMonitorDeparture(m_Monitors[Index]);
        if (NT_SUCCESS(Status))
        {
            m_Monitors[Index] = nullptr;
        }
    }
    ReleaseSRWLockExclusive(&m_MonitorLock);

    return Status;
}

VIBE42_DISPLAY_STATE IndirectDeviceContext::QueryState()
{
    VIBE42_DISPLAY_STATE State = {};
    State.ProtocolVersion = VIBE42_DISPLAY_PROTOCOL_VERSION;
    State.Flags = VIBE42_DISPLAY_STATE_CUSTODY;

    AcquireSRWLockShared(&m_MonitorLock);
    if (m_AdapterReady)
    {
        State.Flags |= VIBE42_DISPLAY_STATE_ADAPTER_READY;
    }
    if (m_Monitors[MainMonitor])
    {
        State.Flags |= VIBE42_DISPLAY_STATE_PLUGGED;
    }
    if (m_Monitors[CustodyMonitor])
    {
        State.Flags |= VIBE42_DISPLAY_STATE_CUSTODY_PLUGGED;
    }
    ReleaseSRWLockShared(&m_MonitorLock);

    return State;
}

HRESULT IndirectDeviceContext::GetOrCreateDevice(LUID RenderAdapterLuid, ComPtr<ID3D11Device>& Device)
{
    HRESULT hr = S_OK;

    AcquireSRWLockExclusive(&m_DeviceLock);
    if (!m_Direct3DDevice.IsUsableFor(RenderAdapterLuid))
    {
        hr = m_Direct3DDevice.Init(RenderAdapterLuid);
    }
    if (SUCCEEDED(hr))
    {
        Device = m_Direct3DDevice.Device;
    }
    ReleaseSRWLockExclusive(&m_DeviceLock);

    return hr;
}

#pragma endregion

#pragma region IndirectMonitorContext

IndirectMonitorContext::IndirectMonitorContext(_In_ IDDCX_MONITOR Monitor, _In_ IndirectDeviceContext* DeviceContext, SIZE CustodySize) :
    CustodySize(CustodySize),
    m_Monitor(Monitor),
    m_DeviceContext(DeviceContext),
    m_ProcessingThread(nullptr)
{
}

IndirectMonitorContext::~IndirectMonitorContext()
{
    UnassignSwapChain();
}

void IndirectMonitorContext::AssignSwapChain(IDDCX_SWAPCHAIN SwapChain, LUID RenderAdapter, HANDLE NewFrameEvent)
{
    UnassignSwapChain();

    ComPtr<ID3D11Device> Device;
    if (!m_DeviceContext || FAILED(m_DeviceContext->GetOrCreateDevice(RenderAdapter, Device)))
    {
        // It's important to delete the swap-chain if D3D initialization fails, so that the OS knows to generate a new
        // swap-chain and try again.
        WdfObjectDelete(SwapChain);
        return;
    }

    auto* pProcessor = new (std::nothrow) SwapChainProcessor(SwapChain, Device, NewFrameEvent);
    if (!pProcessor)
    {
        WdfObjectDelete(SwapChain);
        return;
    }

    if (FAILED(pProcessor->Start()))
    {
        delete pProcessor;
        WdfObjectDelete(SwapChain);
        return;
    }

    m_ProcessingThread = pProcessor;
}

void IndirectMonitorContext::UnassignSwapChain()
{
    // Stops the processing thread, which deletes the swap chain on exit.
    delete m_ProcessingThread;
    m_ProcessingThread = nullptr;
}

#pragma endregion

#pragma region DDI Callbacks

_Use_decl_annotations_
VOID Vibe42DisplayIoDeviceControl(
    WDFDEVICE Device,
    WDFREQUEST Request,
    size_t OutputBufferLength,
    size_t InputBufferLength,
    ULONG IoControlCode)
{
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;
    size_t BytesReturned = 0;
    auto* pContext = GetDeviceContext(Device);

    switch (IoControlCode)
    {
    case IOCTL_VIBE42_DISPLAY_GET_STATE:
    {
        if (InputBufferLength != 0)
        {
            Status = STATUS_INVALID_PARAMETER;
            break;
        }
        if (OutputBufferLength < sizeof(VIBE42_DISPLAY_STATE))
        {
            Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }

        PVOID pOutput = nullptr;
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(VIBE42_DISPLAY_STATE), &pOutput, nullptr);
        if (!NT_SUCCESS(Status))
        {
            break;
        }

        VIBE42_DISPLAY_STATE State = {};
        State.ProtocolVersion = VIBE42_DISPLAY_PROTOCOL_VERSION;
        if (pContext)
        {
            State = pContext->QueryState();
        }
        memcpy(pOutput, &State, sizeof(State));
        BytesReturned = sizeof(State);
        break;
    }
    case IOCTL_VIBE42_DISPLAY_PLUG_CUSTODY:
    {
        if (InputBufferLength != sizeof(VIBE42_DISPLAY_CUSTODY) || OutputBufferLength != 0)
        {
            Status = STATUS_INVALID_PARAMETER;
            break;
        }
        if (!pContext)
        {
            Status = STATUS_DEVICE_NOT_READY;
            break;
        }

        PVOID pInput = nullptr;
        Status = WdfRequestRetrieveInputBuffer(Request, sizeof(VIBE42_DISPLAY_CUSTODY), &pInput, nullptr);
        if (!NT_SUCCESS(Status))
        {
            break;
        }

        VIBE42_DISPLAY_CUSTODY Custody = {};
        memcpy(&Custody, pInput, sizeof(Custody));
        Status = pContext->PlugCustodyMonitor(Custody);
        break;
    }
    case IOCTL_VIBE42_DISPLAY_PLUG:
    case IOCTL_VIBE42_DISPLAY_UNPLUG:
    case IOCTL_VIBE42_DISPLAY_UNPLUG_CUSTODY:
    {
        if (InputBufferLength != 0 || OutputBufferLength != 0)
        {
            Status = STATUS_INVALID_PARAMETER;
            break;
        }
        if (!pContext)
        {
            Status = STATUS_DEVICE_NOT_READY;
            break;
        }

        if (IoControlCode == IOCTL_VIBE42_DISPLAY_PLUG)
        {
            Status = pContext->PlugMainMonitor();
        }
        else
        {
            Status = pContext->UnplugMonitor(IoControlCode == IOCTL_VIBE42_DISPLAY_UNPLUG ? MainMonitor : CustodyMonitor);
        }
        break;
    }
    default:
        break;
    }

    WdfRequestCompleteWithInformation(Request, Status, BytesReturned);
}

_Use_decl_annotations_
NTSTATUS Vibe42DisplayAdapterInitFinished(IDDCX_ADAPTER AdapterObject, const IDARG_IN_ADAPTER_INIT_FINISHED* pInArgs)
{
    // This is called when the OS has finished setting up the adapter. Monitors are only reported on PLUG.
    auto* pContext = GetDeviceContext(AdapterObject);
    if (pContext)
    {
        pContext->FinishInit(AdapterObject, pInArgs->AdapterInitStatus);
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS Vibe42DisplayAdapterCommitModes(IDDCX_ADAPTER AdapterObject, const IDARG_IN_COMMITMODES* pInArgs)
{
    UNREFERENCED_PARAMETER(AdapterObject);
    UNREFERENCED_PARAMETER(pInArgs);

    // The swap-chain is taken care of by IddCx; there is no hardware to reconfigure.
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS Vibe42DisplayParseMonitorDescription(const IDARG_IN_PARSEMONITORDESCRIPTION* pInArgs, IDARG_OUT_PARSEMONITORDESCRIPTION* pOutArgs)
{
    if (pInArgs->MonitorDescription.Type != IDDCX_MONITOR_DESCRIPTION_TYPE_EDID
        || pInArgs->MonitorDescription.DataSize != Vibe42Edid::BlockSize
        || pInArgs->MonitorDescription.pData == nullptr)
    {
        return STATUS_INVALID_PARAMETER;
    }

    // There is no monitor object yet, only its EDID.
    const BYTE* pEdid = static_cast<const BYTE*>(pInArgs->MonitorDescription.pData);
    const bool IsCustody = Vibe42Edid::ProductOf(pEdid) == Vibe42Edid::CustodyProduct;
    if (!IsCustody && memcmp(pEdid, Vibe42Edid::Value.Data, Vibe42Edid::BlockSize) != 0)
    {
        return STATUS_INVALID_PARAMETER;
    }

    const UINT ModeCount = IsCustody ? 1 : ARRAYSIZE(s_Modes);
    pOutArgs->MonitorModeBufferOutputCount = ModeCount;

    if (pInArgs->MonitorModeBufferInputCount < ModeCount)
    {
        // Return success if there was no buffer, since the caller was only asking for a count of modes
        return (pInArgs->MonitorModeBufferInputCount > 0) ? STATUS_BUFFER_TOO_SMALL : STATUS_SUCCESS;
    }

    if (IsCustody)
    {
        pInArgs->pMonitorModes[0] = CreateIddCxMonitorMode(
            Vibe42Edid::WidthOf(pEdid),
            Vibe42Edid::HeightOf(pEdid),
            Vibe42Edid::RefreshRate,
            IDDCX_MONITOR_MODE_ORIGIN_MONITORDESCRIPTOR);
        pOutArgs->PreferredMonitorModeIdx = 0;
        return STATUS_SUCCESS;
    }

    for (DWORD ModeIndex = 0; ModeIndex < ARRAYSIZE(s_Modes); ModeIndex++)
    {
        pInArgs->pMonitorModes[ModeIndex] = CreateIddCxMonitorMode(
            s_Modes[ModeIndex].Width,
            s_Modes[ModeIndex].Height,
            s_Modes[ModeIndex].VSync,
            IDDCX_MONITOR_MODE_ORIGIN_MONITORDESCRIPTOR);
    }

    pOutArgs->PreferredMonitorModeIdx = s_PreferredModeIndex;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS Vibe42DisplayMonitorGetDefaultModes(IDDCX_MONITOR MonitorObject, const IDARG_IN_GETDEFAULTDESCRIPTIONMODES* pInArgs, IDARG_OUT_GETDEFAULTDESCRIPTIONMODES* pOutArgs)
{
    UNREFERENCED_PARAMETER(MonitorObject);

    // Only called for monitors without a description; the fixed EDID makes this a fallback.
    pOutArgs->DefaultMonitorModeBufferOutputCount = ARRAYSIZE(s_Modes);

    if (pInArgs->DefaultMonitorModeBufferInputCount == 0)
    {
        return STATUS_SUCCESS;
    }

    if (pInArgs->DefaultMonitorModeBufferInputCount < ARRAYSIZE(s_Modes))
    {
        return STATUS_BUFFER_TOO_SMALL;
    }

    for (DWORD ModeIndex = 0; ModeIndex < ARRAYSIZE(s_Modes); ModeIndex++)
    {
        pInArgs->pDefaultMonitorModes[ModeIndex] = CreateIddCxMonitorMode(
            s_Modes[ModeIndex].Width,
            s_Modes[ModeIndex].Height,
            s_Modes[ModeIndex].VSync,
            IDDCX_MONITOR_MODE_ORIGIN_DRIVER);
    }

    pOutArgs->PreferredMonitorModeIdx = s_PreferredModeIndex;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS Vibe42DisplayMonitorQueryModes(IDDCX_MONITOR MonitorObject, const IDARG_IN_QUERYTARGETMODES* pInArgs, IDARG_OUT_QUERYTARGETMODES* pOutArgs)
{
    auto* pContext = GetMonitorContext(MonitorObject);
    if (pContext && pContext->CustodySize.cx != 0)
    {
        pOutArgs->TargetModeBufferOutputCount = 1;
        if (pInArgs->TargetModeBufferInputCount >= 1)
        {
            pInArgs->pTargetModes[0] = CreateIddCxTargetMode(
                pContext->CustodySize.cx,
                pContext->CustodySize.cy,
                Vibe42Edid::RefreshRate);
        }
        return STATUS_SUCCESS;
    }

    // The OS reports the intersection of monitor modes with these target modes.
    pOutArgs->TargetModeBufferOutputCount = ARRAYSIZE(s_Modes);

    if (pInArgs->TargetModeBufferInputCount >= ARRAYSIZE(s_Modes))
    {
        for (DWORD ModeIndex = 0; ModeIndex < ARRAYSIZE(s_Modes); ModeIndex++)
        {
            pInArgs->pTargetModes[ModeIndex] = CreateIddCxTargetMode(
                s_Modes[ModeIndex].Width,
                s_Modes[ModeIndex].Height,
                s_Modes[ModeIndex].VSync);
        }
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS Vibe42DisplayMonitorAssignSwapChain(IDDCX_MONITOR MonitorObject, const IDARG_IN_SETSWAPCHAIN* pInArgs)
{
    auto* pContext = GetMonitorContext(MonitorObject);
    if (!pContext)
    {
        WdfObjectDelete(pInArgs->hSwapChain);
        return STATUS_SUCCESS;
    }

    pContext->AssignSwapChain(pInArgs->hSwapChain, pInArgs->RenderAdapterLuid, pInArgs->hNextSurfaceAvailable);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS Vibe42DisplayMonitorUnassignSwapChain(IDDCX_MONITOR MonitorObject)
{
    auto* pContext = GetMonitorContext(MonitorObject);
    if (pContext)
    {
        pContext->UnassignSwapChain();
    }
    return STATUS_SUCCESS;
}

#pragma endregion
