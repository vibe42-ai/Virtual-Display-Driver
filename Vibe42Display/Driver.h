/*++

Copyright (c) Microsoft Corporation

Modified by Vibe42, LLC: derived from the IndirectDisplay sample (IddSampleDriver) in
microsoft/Windows-driver-samples. Two monitors, plugged and unplugged over a device interface,
no C++ exceptions, swap-chain handling patches ported from Virtual Display Driver (MttVDD).

Environment:

    User Mode, UMDF

--*/

#pragma once

#define NOMINMAX
#include <windows.h>
#include <bugcodes.h>
#include <wudfwdm.h>
#include <wdf.h>
#include <iddcx.h>

#include <dxgi1_5.h>
#include <d3d11_2.h>
#include <avrt.h>
#include <wrl.h>

#include "Ioctl.h"

namespace Microsoft
{
    namespace WRL
    {
        namespace Wrappers
        {
            typedef HandleT<HandleTraits::HANDLENullTraits> Thread;
        }
    }
}

namespace Vibe42
{
    struct Direct3DDevice
    {
        HRESULT Init(LUID RenderAdapterLuid);
        bool IsUsableFor(LUID RenderAdapterLuid) const;

        LUID AdapterLuid = {};
        Microsoft::WRL::ComPtr<IDXGIFactory5> DxgiFactory;
        Microsoft::WRL::ComPtr<IDXGIAdapter1> Adapter;
        Microsoft::WRL::ComPtr<ID3D11Device> Device;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> DeviceContext;
    };

    class SwapChainProcessor
    {
    public:
        SwapChainProcessor(IDDCX_SWAPCHAIN hSwapChain, Microsoft::WRL::ComPtr<ID3D11Device> Device, HANDLE NewFrameEvent);
        ~SwapChainProcessor();

        HRESULT Start();

    private:
        static DWORD CALLBACK RunThread(LPVOID Argument);

        void Run();
        void RunCore();
        bool WaitForTerminate(DWORD Milliseconds);

        IDDCX_SWAPCHAIN m_hSwapChain;
        Microsoft::WRL::ComPtr<ID3D11Device> m_Device;
        HANDLE m_hAvailableBufferEvent;
        Microsoft::WRL::Wrappers::Thread m_hThread;
        Microsoft::WRL::Wrappers::Event m_hTerminateEvent;
    };

    enum MonitorIndex : UINT
    {
        MainMonitor = 0,
        CustodyMonitor = 1,
        MonitorCount = 2,
    };

    class IndirectDeviceContext
    {
    public:
        IndirectDeviceContext(_In_ WDFDEVICE WdfDevice);
        ~IndirectDeviceContext();

        void InitAdapter();
        void FinishInit(IDDCX_ADAPTER AdapterObject, NTSTATUS AdapterInitStatus);

        NTSTATUS PlugMainMonitor();
        NTSTATUS PlugCustodyMonitor(const VIBE42_DISPLAY_CUSTODY& Custody);
        NTSTATUS UnplugMonitor(MonitorIndex Index);
        VIBE42_DISPLAY_STATE QueryState();

        HRESULT GetOrCreateDevice(LUID RenderAdapterLuid, Microsoft::WRL::ComPtr<ID3D11Device>& Device);

    private:
        NTSTATUS PlugMonitor(MonitorIndex Index, const BYTE* pEdid, const GUID& ContainerId, SIZE CustodySize);
        NTSTATUS CreateMonitorLocked(MonitorIndex Index, const BYTE* pEdid, const GUID& ContainerId, SIZE CustodySize);

        WDFDEVICE m_WdfDevice;
        IDDCX_ADAPTER m_Adapter;
        IDDCX_MONITOR m_Monitors[MonitorCount];
        bool m_AdapterReady;
        SRWLOCK m_MonitorLock;

        SRWLOCK m_DeviceLock;
        Direct3DDevice m_Direct3DDevice;
    };

    class IndirectMonitorContext
    {
    public:
        IndirectMonitorContext(_In_ IDDCX_MONITOR Monitor, _In_ IndirectDeviceContext* DeviceContext, SIZE CustodySize);
        ~IndirectMonitorContext();

        void AssignSwapChain(IDDCX_SWAPCHAIN SwapChain, LUID RenderAdapter, HANDLE NewFrameEvent);
        void UnassignSwapChain();

        // Empty for the main monitor.
        const SIZE CustodySize;

    private:
        IDDCX_MONITOR m_Monitor;
        IndirectDeviceContext* m_DeviceContext;
        SwapChainProcessor* m_ProcessingThread;
    };
}
