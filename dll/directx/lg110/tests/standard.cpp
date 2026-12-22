/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Probe DWM startup and render readback through public D3D11 and DXGI interfaces
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <d3dkmthk.h>
#include "../../wine/d3d11/native_wddm20.h"
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "../layout.h"
#include "gpulayout.h"
#include "gpuquery.h"
#include "gpud3d_internal.h"
#include "gpud3dshader.h"

static const char *FirstStage, *FirstEntry;
static HRESULT FirstError;

static bool Check(const char *Stage, HRESULT Hr, const char *Entry = "")
{
    printf("%s%s%s hr=%08x\n", Stage, *Entry ? " " : "", Entry, (UINT)Hr);
    if (Hr != S_OK && !FirstStage)
    {
        FirstStage = Stage;
        FirstEntry = Entry;
        FirstError = Hr;
        printf("FIRST FAILURE: %s %s hr=%08x\n", Stage, Entry, (UINT)Hr);
    }
    return Hr == S_OK;
}

template<class T> struct Com
{
    T *Ptr = nullptr;
    Com() = default;
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;
    ~Com() { if (Ptr) Ptr->Release(); }
    T *operator->() const { return Ptr; }
    bool Created(const char *Stage, HRESULT Hr, const char *Entry = "") const
    {
        return Check(Stage, Hr == S_OK && !Ptr ? E_POINTER : Hr, Entry);
    }
};

template<class T> static T Load(const char *Module, const char *Entry)
{
    HMODULE Library = LoadLibraryA(Module);
    if (!Library)
    {
        DWORD Error = GetLastError();
        Check("LoadLibrary", HRESULT_FROM_WIN32(Error ? Error : ERROR_MOD_NOT_FOUND), Module);
        return nullptr;
    }
    T Proc = reinterpret_cast<T>(GetProcAddress(Library, Entry));
    DWORD Error = Proc ? 0 : GetLastError();
    Check("GetProcAddress", Proc ? S_OK : HRESULT_FROM_WIN32(Error ? Error : ERROR_PROC_NOT_FOUND), Entry);
    return Proc;
}

static const D3D_FEATURE_LEVEL Levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};

static HRESULT APIENTRY QueryPrivate(HANDLE Adapter, const D3DDDICB_QUERYADAPTERINFO *Args)
{
    if (!Args || !Adapter || (ULONG_PTR)Adapter > MAXDWORD) return E_INVALIDARG;
    D3DKMT_QUERYADAPTERINFO Query = {};
    Query.hAdapter = (D3DKMT_HANDLE)(ULONG_PTR)Adapter;
    Query.Type = KMTQAITYPE_UMDRIVERPRIVATE;
    Query.pPrivateDriverData = Args->pPrivateDriverData;
    Query.PrivateDriverDataSize = Args->PrivateDriverDataSize;
    NTSTATUS Status = D3DKMTQueryAdapterInfo(&Query);
    return Status < 0 ? HRESULT_FROM_NT(Status) : S_OK;
}

template<class T> static T OptionalCaps(D3D10DDI_HADAPTER Adapter, const D3D10_2DDI_ADAPTERFUNCS &F,
                                       D3D10_2DDICAPS_TYPE Type, const char *Name)
{
    T Data = {};
    D3D10_2DDIARG_GETCAPS Args = {Type, nullptr, &Data, sizeof(Data)};
    HRESULT Hr = F.pfnGetCaps(Adapter, &Args);
    printf("optional GetCaps(%s) hr=%08x\n", Name, (UINT)Hr);
    return FAILED(Hr) ? T{} : Data;
}

static void ProbeCaps(D3D10DDI_HADAPTER Adapter, const D3D10_2DDI_ADAPTERFUNCS &F)
{
    if (!Check("Adapter DDIs", F.pfnGetSupportedVersions && F.pfnGetCaps && F.pfnCalcPrivateDeviceSize &&
               F.pfnCreateDevice && F.pfnCloseAdapter ? S_OK : DXGI_ERROR_UNSUPPORTED)) return;
    UINT Count = 0;
    if (!Check("GetSupportedVersions(count)", F.pfnGetSupportedVersions(Adapter, &Count, nullptr))) return;
    printf("versions=%u\n", Count);
    if (!Check("Version count", Count && Count <= 4096 ? S_OK : E_FAIL)) return;
    UINT Capacity = Count;
    auto Versions = (UINT64 *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Count * sizeof(UINT64));
    if (!Versions) { Check("Version storage", E_OUTOFMEMORY); return; }
    HRESULT Hr = F.pfnGetSupportedVersions(Adapter, &Count, Versions);
    bool Found = false;
    if (Hr == S_OK && Count <= Capacity)
        for (UINT I = 0; I < Count; ++I)
        {
            printf("DDI[%u] interface=%08x version=%08x\n", I, (UINT)(Versions[I] >> 32), (UINT)Versions[I]);
            if (Versions[I] == (((UINT64)NATIVE_WDDM20_INTERFACE << 32) | ((UINT64)NATIVE_WDDM20_BUILD << 16)))
                Found = true;
        }
    HeapFree(GetProcessHeap(), 0, Versions);
    if (!Check("GetSupportedVersions(list)", Hr) ||
        !Check("Native WDDM 2.0 build 9", Found ? S_OK : DXGI_ERROR_UNSUPPORTED)) return;

    D3D11DDI_3DPIPELINESUPPORT_CAPS Pipeline = {};
    D3D10_2DDIARG_GETCAPS Caps = {D3D11DDICAPS_3DPIPELINESUPPORT, nullptr, &Pipeline, sizeof(Pipeline)};
    if (!Check("GetCaps(3DPIPELINESUPPORT)", F.pfnGetCaps(Adapter, &Caps))) return;
    auto Threading = OptionalCaps<D3D11DDI_THREADING_CAPS>(Adapter, F, D3D11DDICAPS_THREADING, "THREADING");
    auto Shader = OptionalCaps<D3D11DDI_SHADER_CAPS>(Adapter, F, D3D11DDICAPS_SHADER, "SHADER");
    OptionalCaps<D3D11_1DDI_D3D11_OPTIONS_DATA>(Adapter, F, D3D11_1DDICAPS_D3D11_OPTIONS, "OPTIONS");
    OptionalCaps<D3D11_1DDI_ARCHITECTURE_INFO_DATA>(Adapter, F, D3D11_1DDICAPS_ARCHITECTURE_INFO, "ARCHITECTURE");
    OptionalCaps<D3D11_DDI_SHADER_MIN_PRECISION_SUPPORT_DATA>(Adapter, F, D3D11_1DDICAPS_SHADER_MIN_PRECISION_SUPPORT, "MIN_PRECISION");
    OptionalCaps<D3DWDDM1_3DDI_D3D11_OPTIONS_DATA1>(Adapter, F, D3DWDDM1_3DDICAPS_D3D11_OPTIONS1, "OPTIONS1");
    OptionalCaps<D3DWDDM2_0DDI_D3D11_OPTIONS2_DATA>(Adapter, F, D3DWDDM2_0DDICAPS_D3D11_OPTIONS2, "OPTIONS2");
    OptionalCaps<D3DWDDM2_0DDI_D3D11_OPTIONS3_DATA>(Adapter, F, D3DWDDM2_0DDICAPS_D3D11_OPTIONS3, "OPTIONS3");
    auto Memory = OptionalCaps<D3DWDDM2_0DDI_MEMORY_ARCHITECTURE_CAPS>(Adapter, F, D3DWDDM2_0DDICAPS_MEMORY_ARCHITECTURE, "MEMORY");
    auto GpuVa = OptionalCaps<D3DWDDM2_0DDI_GPUVA_CAPS_DATA>(Adapter, F, D3DWDDM2_0DDICAPS_GPUVA_CAPS, "GPUVA");
    printf("pipeline=%08x threading=%08x shader=%08x UMA=%d coherent=%d GPUVA bits=%u\n", Pipeline.Caps,
           Threading.Caps, Shader.Caps, Memory.UMA, Memory.CacheCoherent, GpuVa.MaxGPUVirtualAddressBitsPerResource);
    const UINT Pipelines[] = {D3D11DDI_3DPIPELINELEVEL_11_0, D3D11DDI_3DPIPELINELEVEL_10_1, D3D11DDI_3DPIPELINELEVEL_10_0};
    static_assert(ARRAYSIZE(Pipelines) == ARRAYSIZE(Levels), "Requested pipeline count");
    bool Selected = false;
    for (UINT I = 0; I < ARRAYSIZE(Levels); ++I)
    {
        UINT Level = Pipelines[I];
        D3D10DDIARG_CALCPRIVATEDEVICESIZE Size = {NATIVE_WDDM20_INTERFACE, NATIVE_WDDM20_BUILD << 16, 0};
        Size.Flags = ((Level << D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_SHIFT) & D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_MASK) |
                     ((Level << D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_SHIFT2) & D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_MASK2);
        bool Offered = (Pipeline.Caps & D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(Level)) != 0;
        printf("FL=%04x flags=%08x advertised=%u\n", (UINT)Levels[I], Size.Flags, (UINT)Offered);
        if (!Offered || Selected) continue;
        Selected = true;
        SIZE_T Bytes = F.pfnCalcPrivateDeviceSize(Adapter, &Size);
        printf("selected FL=%04x private bytes=%llu\n", (UINT)Levels[I], (unsigned long long)Bytes);
        Check("CalcPrivateDeviceSize", Bytes ? S_OK : E_FAIL);
    }
    Check("Requested pipeline", Selected ? S_OK : DXGI_ERROR_UNSUPPORTED);
}

static void ProbeAdapter(D3DKMT_HANDLE Adapter, const WCHAR *Name)
{
    D3DKMT_QUERYADAPTERINFO Query = {};
    Query.hAdapter = Adapter;
    D3DKMT_QUERY_DEVICE_IDS Ids = {};
    Query.Type = KMTQAITYPE_PHYSICALADAPTERDEVICEIDS;
    Query.pPrivateDriverData = &Ids;
    Query.PrivateDriverDataSize = sizeof(Ids);
    NTSTATUS Status = D3DKMTQueryAdapterInfo(&Query);
    printf("PHYSICALADAPTERDEVICEIDS status=%08x id=%04x:%04x rev=%u\n", (UINT)Status,
           Ids.DeviceIds.VendorID, Ids.DeviceIds.DeviceID, Ids.DeviceIds.RevisionID);
    D3DKMT_WDDM_2_0_CAPS Mmu = {};
    Query.Type = KMTQAITYPE_WDDM_2_0_CAPS;
    Query.pPrivateDriverData = &Mmu;
    Query.PrivateDriverDataSize = sizeof(Mmu);
    Status = D3DKMTQueryAdapterInfo(&Query);
    printf("WDDM_2_0_CAPS status=%08x gpuMmu=%u\n", (UINT)Status, Mmu.GpuMmuSupported);
    D3DKMT_NODEMETADATA Node = {};
    Query.Type = KMTQAITYPE_NODEMETADATA;
    Query.pPrivateDriverData = &Node;
    Query.PrivateDriverDataSize = sizeof(Node);
    Status = D3DKMTQueryAdapterInfo(&Query);
    printf("NODEMETADATA[0] status=%08x engine=%u copy=%u gpuMmu=%u\n", (UINT)Status, (UINT)Node.NodeData.EngineType,
           (UINT)(Node.NodeData.EngineType == DXGK_ENGINE_TYPE_COPY), Node.NodeData.GpuMmuSupported);
    LG110_ADAPTER_INFO Info = {};
    D3DDDICB_QUERYADAPTERINFO Private = {&Info, sizeof(Info)};
    HANDLE Runtime = (HANDLE)(ULONG_PTR)Adapter;
    if (Check("UMDRIVERPRIVATE", QueryPrivate(Runtime, &Private)))
        printf("id=%04x:%04x rev=%u signature=%08x version=%u size=%u layout=%u page=%u ib=%u CopyReady=%u GraphicsReady=%u InverseBlendReady=%u\n",
               Info.VendorId, Info.DeviceId, Info.RevisionId, Info.Signature, Info.Version, Info.Size, Info.LayoutSize,
               Info.PageBytes, Info.CommandBytes, Info.CopyReady, Info.GraphicsReady, Info.InverseBlendReady);

    bool Absolute = (Name[0] == L'\\' && Name[1] == L'\\') || (Name[1] == L':' && Name[2] == L'\\');
    HMODULE Driver = LoadLibraryExW(Name, nullptr, Absolute ? LOAD_WITH_ALTERED_SEARCH_PATH : 0);
    if (!Driver)
    {
        DWORD Error = GetLastError();
        Check("Load LG110 UMD", HRESULT_FROM_WIN32(Error ? Error : ERROR_MOD_NOT_FOUND));
        return;
    }
    auto Entry = reinterpret_cast<PFND3D10DDI_OPENADAPTER>(GetProcAddress(Driver, "OpenAdapter10_2"));
    D3D10_2DDI_ADAPTERFUNCS F = {};
    D3DDDI_ADAPTERCALLBACKS Callbacks = {};
    Callbacks.pfnQueryAdapterInfoCb = QueryPrivate;
    D3D10DDIARG_OPENADAPTER Open = {};
    Open.hRTAdapter.handle = Runtime;
    Open.Interface = NATIVE_WDDM20_INTERFACE;
    Open.Version = NATIVE_WDDM20_BUILD << 16;
    Open.pAdapterCallbacks = &Callbacks;
    Open.pAdapterFuncs_2 = &F;
    if (Check("OpenAdapter10_2", Entry ? Entry(&Open) : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND)))
    {
        ProbeCaps(Open.hAdapter, F);
        if (F.pfnCloseAdapter) Check("CloseAdapter", F.pfnCloseAdapter(Open.hAdapter));
    }
    FreeLibrary(Driver);
}

static bool IsLg110(const DXGI_ADAPTER_DESC1 &Desc, bool Handshake)
{
    if ((Desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
        ((Desc.VendorId || Desc.DeviceId) && (Desc.VendorId != LG110_VENDOR_ID || Desc.DeviceId != LG110_DEVICE_ID)))
        return false;
    D3DKMT_OPENADAPTERFROMLUID Open = {};
    Open.AdapterLuid = Desc.AdapterLuid;
    NTSTATUS Status = D3DKMTOpenAdapterFromLuid(&Open);
    if (Status < 0)
    {
        printf("OpenAdapterFromLuid status=%08x\n", (UINT)Status);
        return false;
    }
    D3DKMT_ADAPTERTYPE Type = {};
    D3DKMT_QUERYADAPTERINFO Query = {};
    Query.hAdapter = Open.hAdapter;
    Query.Type = KMTQAITYPE_ADAPTERTYPE;
    Query.pPrivateDriverData = &Type;
    Query.PrivateDriverDataSize = sizeof(Type);
    Status = D3DKMTQueryAdapterInfo(&Query);
    if (Handshake) printf("ADAPTERTYPE status=%08x render=%u software=%u\n", (UINT)Status, Type.RenderSupported, Type.SoftwareDevice);
    D3DKMT_UMDFILENAMEINFO Name = {};
    Name.Version = KMTUMDVERSION_DX11;
    if (Status >= 0 && Type.RenderSupported && !Type.SoftwareDevice)
    {
        Query.Type = KMTQAITYPE_UMDRIVERNAME;
        Query.pPrivateDriverData = &Name;
        Query.PrivateDriverDataSize = sizeof(Name);
        Status = D3DKMTQueryAdapterInfo(&Query);
        Name.UmdFileName[ARRAYSIZE(Name.UmdFileName) - 1] = 0;
        if (Handshake) printf("UMDRIVERNAME status=%08x DX11=%ls\n", (UINT)Status, Name.UmdFileName);
    }
    const WCHAR *Base = wcsrchr(Name.UmdFileName, L'\\');
    bool Match = Status >= 0 && !_wcsicmp(Base ? Base + 1 : Name.UmdFileName, L"lg110um.dll");
    if (Match && Handshake) ProbeAdapter(Open.hAdapter, Name.UmdFileName);
    D3DKMT_CLOSEADAPTER Close = {Open.hAdapter};
    NTSTATUS Closed = D3DKMTCloseAdapter(&Close);
    printf("KMT status=%08x close=%08x DX11=%ls\n", (UINT)Status, (UINT)Closed, Name.UmdFileName);
    return Match && Closed >= 0;
}

static bool DisplayOwner(const WCHAR *Name, LUID &Owner, BOOL &Software)
{
    D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME Open = {};
    lstrcpynW(Open.DeviceName, Name, ARRAYSIZE(Open.DeviceName));
    NTSTATUS Status = D3DKMTOpenAdapterFromGdiDisplayName(&Open);
    printf("display %ls KMT status=%08x owner=%08x:%08x\n", Name, (UINT)Status,
           (UINT)Open.AdapterLuid.HighPart, (UINT)Open.AdapterLuid.LowPart);
    if (Status < 0) return false;
    Owner = Open.AdapterLuid;
    D3DKMT_ADAPTERTYPE Type = {};
    D3DKMT_QUERYADAPTERINFO Query = {};
    Query.hAdapter = Open.hAdapter;
    Query.Type = KMTQAITYPE_ADAPTERTYPE;
    Query.pPrivateDriverData = &Type;
    Query.PrivateDriverDataSize = sizeof(Type);
    NTSTATUS TypeStatus = D3DKMTQueryAdapterInfo(&Query);
    D3DKMT_UMDFILENAMEINFO Driver = {};
    Driver.Version = KMTUMDVERSION_DX11;
    Query.Type = KMTQAITYPE_UMDRIVERNAME;
    Query.pPrivateDriverData = &Driver;
    Query.PrivateDriverDataSize = sizeof(Driver);
    NTSTATUS DriverStatus = D3DKMTQueryAdapterInfo(&Query);
    Software = DwmGpuOutputNeedsSoftwareRenderer(TypeStatus >= 0, Type.RenderSupported,
                                                  DriverStatus >= 0 && Driver.UmdFileName[0]);
    printf("primary type=%08x render=%u DX11=%08x needsSoftwareRenderer=%d\n",
           (UINT)TypeStatus, Type.RenderSupported, (UINT)DriverStatus, Software);
    D3DKMT_CLOSEADAPTER Close = {Open.hAdapter};
    Status = D3DKMTCloseAdapter(&Close);
    if (Status < 0) Check("Close display adapter", HRESULT_FROM_NT(Status));
    return true;
}

static void ProbeDwmCandidate(IDXGIAdapter1 *Adapter, const DXGI_ADAPTER_DESC1 &Desc)
{
    auto Enumerate = Load<decltype(&EnumDisplayDevicesW)>("user32.dll", "EnumDisplayDevicesW");
    auto MonitorFor = Load<decltype(&MonitorFromWindow)>("user32.dll", "MonitorFromWindow");
    if (!Enumerate || !MonitorFor) return;
    HMONITOR Monitor = MonitorFor(nullptr, MONITOR_DEFAULTTOPRIMARY);
    DISPLAY_DEVICEW Display = {};
    Display.cb = sizeof(Display);
    WCHAR Main[CCHDEVICENAME] = {};
    for (DWORD I = 0; Enumerate(nullptr, I, &Display, 0); ++I)
    {
        if ((Display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) && (Display.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE))
        {
            lstrcpynW(Main, Display.DeviceName, ARRAYSIZE(Main));
            break;
        }
    }
    LUID Primary = {};
    BOOL Software = FALSE;
    bool Known = Main[0] && DisplayOwner(Main, Primary, Software);
    bool PrimaryOwner = Known && Primary.LowPart == Desc.AdapterLuid.LowPart && Primary.HighPart == Desc.AdapterLuid.HighPart;
    printf("DWM primary=%ls monitor=%p ownerKnown=%u ownerMatches=%u\n", Main, (void *)Monitor, (UINT)Known, (UINT)PrimaryOwner);
    bool Listed = false, Direct = false;
    for (UINT I = 0; ; ++I)
    {
        Com<IDXGIOutput> Output;
        HRESULT Hr = Adapter->EnumOutputs(I, &Output.Ptr);
        if (Hr == DXGI_ERROR_NOT_FOUND) break;
        if (!Output.Created("EnumOutputs", Hr)) break;
        DXGI_OUTPUT_DESC D = {};
        if (!Check("Output GetDesc", Output->GetDesc(&D))) continue;
        bool Match = Monitor && D.AttachedToDesktop && D.Monitor == Monitor;
        bool ScansOut = Match && DwmGpuScansOutMainDisplay(PrimaryOwner, D.DeviceName, Main);
        printf("output %u name=%ls attached=%d monitor=%p match=%u scansOutMain=%u\n", I, D.DeviceName,
               D.AttachedToDesktop, (void *)D.Monitor, (UINT)Match, (UINT)ScansOut);
        Listed |= Match;
        Direct |= ScansOut;
    }
    bool Eligible = Known && Desc.VendorId && Listed;
    bool Separate = Eligible && DwmGpuComposesForScanoutDevice(Direct, Desc.DedicatedVideoMemory);
    printf("DWM LG110 candidate pass=%d dedicated=%llu separateScanout=%u route=%s\n",
           Eligible ? (Direct ? 0 : 1) : -1, (unsigned long long)Desc.DedicatedVideoMemory, (UINT)Separate,
           !Eligible ? "ineligible" : Direct ? "direct" : !Separate ? "listed" :
           Software ? "CPU staging to software renderer" : "CPU staging to display owner");
    Check("DWM hardware candidate", Eligible ? S_OK : DXGI_ERROR_UNSUPPORTED);
    if (Eligible && !Separate)
    {
        Com<IDXGIFactory2> Parent;
        Parent.Created("GetParent(IDXGIFactory2)", Adapter->GetParent(IID_IDXGIFactory2, (void **)&Parent.Ptr));
    }
}

static bool OpenDevice(Com<ID3D11Device> &Device, Com<ID3D11DeviceContext> &Context, bool Handshake, bool DrawOnly)
{
    auto FactoryProc = Load<decltype(&CreateDXGIFactory1)>("dxgi.dll", "CreateDXGIFactory1");
    auto Create = Load<decltype(&D3D11CreateDevice)>("d3d11.dll", "D3D11CreateDevice");
    Com<IDXGIFactory1> Factory;
    if (!FactoryProc || !Create || !Factory.Created("CreateDXGIFactory1", FactoryProc(IID_IDXGIFactory1, (void **)&Factory.Ptr)))
        return false;
    for (UINT Index = 0; ; ++Index)
    {
        Com<IDXGIAdapter1> Adapter;
        DXGI_ADAPTER_DESC1 Desc = {};
        HRESULT Hr = Factory->EnumAdapters1(Index, &Adapter.Ptr);
        if (Hr == DXGI_ERROR_NOT_FOUND)
            return Check("Select LG110", Hr);
        if (!Adapter.Created("EnumAdapters1", Hr) || !Check("GetDesc1", Adapter->GetDesc1(&Desc)))
            return false;
        printf("adapter %u %04x:%04x luid=%08x:%08x flags=%x\n", Index, Desc.VendorId, Desc.DeviceId,
               (UINT)Desc.AdapterLuid.HighPart, (UINT)Desc.AdapterLuid.LowPart, Desc.Flags);
        if (!IsLg110(Desc, Handshake))
            continue;
        if (!DrawOnly) ProbeDwmCandidate(Adapter.Ptr, Desc);
        D3D_FEATURE_LEVEL Level = {};
        Hr = Create(Adapter.Ptr, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                    Levels, ARRAYSIZE(Levels), D3D11_SDK_VERSION, &Device.Ptr, &Level, &Context.Ptr);
        if (!Device.Created("D3D11CreateDevice", Hr))
            return false;
        printf("feature level=%04x\n", (UINT)Level);
        Com<IDXGIDevice> Dxgi;
        Com<IDXGIAdapter> Actual;
        DXGI_ADAPTER_DESC Id = {};
        return Check("FeatureLevel", Level == Device->GetFeatureLevel() &&
                     (Level == Levels[0] || Level == Levels[1] || Level == Levels[2]) ? S_OK : E_FAIL) &&
               Check("ImmediateContext", Context.Ptr && Context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE ? S_OK : E_FAIL) &&
               Dxgi.Created("IDXGIDevice", Device->QueryInterface(IID_IDXGIDevice, (void **)&Dxgi.Ptr)) &&
               Actual.Created("GetAdapter", Dxgi->GetAdapter(&Actual.Ptr)) && Check("GetDesc", Actual->GetDesc(&Id)) &&
               Check("LG110 identity", Id.VendorId == Desc.VendorId && Id.DeviceId == Desc.DeviceId &&
                     Id.AdapterLuid.HighPart == Desc.AdapterLuid.HighPart && Id.AdapterLuid.LowPart == Desc.AdapterLuid.LowPart &&
                     GetModuleHandleW(L"lg110um.dll") ? S_OK : DXGI_ERROR_UNSUPPORTED);
    }
}

static void Shared(ID3D11Device *Device)
{
    D3D11_TEXTURE2D_DESC Desc = {}, Actual = {};
    Desc.Width = Desc.Height = Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
    Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Desc.Usage = D3D11_USAGE_DEFAULT;
    Desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    Desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    Com<ID3D11Texture2D> Texture, Opened;
    Com<IDXGIResource> Resource;
    HANDLE Share = nullptr;
    if (!Texture.Created("CreateTexture2D", Device->CreateTexture2D(&Desc, nullptr, &Texture.Ptr)) ||
        !Resource.Created("IDXGIResource", Texture->QueryInterface(IID_IDXGIResource, (void **)&Resource.Ptr)) ||
        !Check("GetSharedHandle", Resource->GetSharedHandle(&Share)) ||
        !Opened.Created("OpenSharedResource", Share ? Device->OpenSharedResource(Share, IID_ID3D11Texture2D,
                                                                              (void **)&Opened.Ptr) : E_FAIL))
        return;
    Opened->GetDesc(&Actual);
    Check("Reopened texture", Actual.Width == 1 && Actual.Height == 1 && Actual.MipLevels == 1 && Actual.ArraySize == 1 &&
          Actual.SampleDesc.Count == 1 && Actual.Format == Desc.Format && (Actual.BindFlags & D3D11_BIND_SHADER_RESOURCE) ? S_OK : E_FAIL);
}

struct Programs
{
    Com<ID3D11VertexShader> Vertex[3];
    Com<ID3D11PixelShader> Pixel[DwmShaderCount];
};

static void Shaders(ID3D11Device *Device, Programs &Objects, bool DrawOnly, const char *Only)
{
    auto Compile = Load<decltype(&D3DCompile)>("d3dcompiler_47.dll", "D3DCompile");
    if (!Compile) return;
    const char *Entries[] = {
        "QuadVS", "VisualVS", "SolidPS", "CopyPS", "WindowPS", "FilterPS", "ShadowPS", "BlurCopyPS", "PointerPS", "VisualPS",
        "BackdropPS", "ChromePS", "BorderPS", "CopyPlainPS", "WindowPlainPS", "WindowOpaquePS",
        "KawasePS", "ProgressivePS", "FilterInnerPS", "PictureLayerPS", "BackdropPlainPS", "LayerVS"
    };
    static_assert(ARRAYSIZE(Entries) == DwmShaderCount + 3, "DWM shader count");
    UINT Attempted = 0, Compiled = 0, Created = 0;
    for (UINT Index = 0; Index < ARRAYSIZE(Entries); ++Index)
    {
        const char *Entry = Entries[Index];
        if (Only && strcmp(Only, Entry)) continue;
        if (DrawOnly && Index != 0 && Index != 2 + DwmShaderSolid) continue;
        ++Attempted;
        bool Vs = Index < 2 || Index == ARRAYSIZE(Entries) - 1;
        const char *Profile = Vs ? "vs_4_0" : "ps_4_0";
        Com<ID3DBlob> Code, Errors;
        HRESULT Hr = Compile(DwmD3dShaderSource, sizeof(DwmD3dShaderSource) - 1, "DwmCompositor", nullptr, nullptr,
                             Entry, Profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &Code.Ptr, &Errors.Ptr);
        bool Success = Code.Created("D3DCompile", Hr, Entry);
        if (Errors.Ptr) printf("%.*s\n", (int)Errors->GetBufferSize(), (const char *)Errors->GetBufferPointer());
        if (!Success) continue;
        const void *Data = Code->GetBufferPointer();
        SIZE_T Bytes = Code->GetBufferSize();
        printf("%s %s bytes=%u\n", Entry, Profile, (UINT)Bytes);
        if (!Data || !Bytes) { Check("Empty bytecode", E_FAIL, Entry); continue; }
        ++Compiled;
        if (!Device) continue;
        if (Vs)
        {
            auto &Shader = Objects.Vertex[Index < 2 ? Index : 2];
            Created += Shader.Created("CreateVertexShader", Device->CreateVertexShader(Data, Bytes, nullptr, &Shader.Ptr), Entry);
        }
        else
        {
            auto &Shader = Objects.Pixel[Index - 2];
            Created += Shader.Created("CreatePixelShader", Device->CreatePixelShader(Data, Bytes, nullptr, &Shader.Ptr), Entry);
        }
    }
    if (!Attempted) Check("Unknown shader", E_INVALIDARG, Only);
    printf("shaders attempted=%u compiled=%u created=%u%s\n", Attempted, Compiled, Created, Device ? "" : " (compile only)");
}

struct DrawStates
{
    Com<ID3D11SamplerState> Linear, Point;
    Com<ID3D11BlendState> Straight, Premultiplied, Invert;
    void Create(ID3D11Device *Device);
};

void DrawStates::Create(ID3D11Device *Device)
{
    D3D11_SAMPLER_DESC Sampler = {};
    Sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    Sampler.AddressU = Sampler.AddressV = Sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    Sampler.MaxLOD = D3D11_FLOAT32_MAX;
    Sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    Linear.Created("Sampler(linear)", Device->CreateSamplerState(&Sampler, &Linear.Ptr));
    Sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    Point.Created("Sampler(point)", Device->CreateSamplerState(&Sampler, &Point.Ptr));

    D3D11_BLEND_DESC Blend = {};
    auto &Target = Blend.RenderTarget[0];
    Target.BlendEnable = TRUE;
    Target.SrcBlend = D3D11_BLEND_SRC_ALPHA;
    Target.DestBlend = Target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    Target.BlendOp = Target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    Target.SrcBlendAlpha = D3D11_BLEND_ONE;
    Target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    Straight.Created("Blend(straight)", Device->CreateBlendState(&Blend, &Straight.Ptr));
    Target.SrcBlend = D3D11_BLEND_ONE;
    Premultiplied.Created("Blend(premultiplied)", Device->CreateBlendState(&Blend, &Premultiplied.Ptr));
    Target.SrcBlend = D3D11_BLEND_INV_DEST_COLOR;
    Target.DestBlend = D3D11_BLEND_INV_SRC_COLOR;
    Target.SrcBlendAlpha = D3D11_BLEND_ZERO;
    Target.DestBlendAlpha = D3D11_BLEND_ONE;
    Invert.Created("Blend(invert)", Device->CreateBlendState(&Blend, &Invert.Ptr));
}

static bool WaitEvent(ID3D11DeviceContext *Context, ID3D11Query *Query, const char *Stage, const char *Pass)
{
    Com<ID3D11Device> Device;
    Context->GetDevice(&Device.Ptr);
    if (!Device.Ptr) return Check(Stage, E_POINTER, Pass);
    Context->End(Query);
    Context->Flush();
    DWORD Start = GetTickCount();
    for (;;)
    {
        BOOL Complete = FALSE;
        HRESULT Hr = Context->GetData(Query, &Complete, sizeof(Complete), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        HRESULT Removed = Device->GetDeviceRemovedReason();
        if (FAILED(Removed)) return Check(Stage, Removed, Pass);
        if (Hr != S_FALSE && Hr != S_OK) return Check(Stage, Hr, Pass);
        DWM_GPU_EVENT_POLL Poll = DwmGpuEventPoll(Hr, Complete);
        if (Poll == DWM_GPU_EVENT_COMPLETE) return Check(Stage, S_OK, Pass);
        if (GetTickCount() - Start >= 5000) return Check(Stage, HRESULT_FROM_WIN32(ERROR_TIMEOUT), Pass);
        if (Poll == DWM_GPU_EVENT_REISSUE)
        {
            Context->End(Query);
            Context->Flush();
        }
        Sleep(1);
    }
}

struct Events
{
    Com<ID3D11Query> Completion, ClientCopies;
    void Create(ID3D11Device *Device)
    {
        D3D11_QUERY_DESC Desc = {D3D11_QUERY_EVENT, 0};
        Completion.Created("CreateQuery(COMPLETION)", Device->CreateQuery(&Desc, &Completion.Ptr));
        ClientCopies.Created("CreateQuery(CLIENT_COPIES)", Device->CreateQuery(&Desc, &ClientCopies.Ptr));
    }
};

static const UINT Width = 64, Height = 32;

template<class Pixel>
static bool ReadPixels(ID3D11DeviceContext *Context, ID3D11Texture2D *Target, ID3D11Texture2D *Stage,
                       const char *Pass, Pixel ExpectedAt, ID3D11Query *Copies = nullptr)
{
    D3D11_MAPPED_SUBRESOURCE Map = {};
    Context->CopyResource(Stage, Target);
    if (Copies && !WaitEvent(Context, Copies, "EVENT(CLIENT_COPIES)", Pass)) return false;
    if (!Check("CopyResource/Map(READ)", Context->Map(Stage, 0, D3D11_MAP_READ, 0, &Map), Pass))
        return false;
    printf("%s RowPitch=%u DepthPitch=%u\n", Pass, Map.RowPitch, Map.DepthPitch);
    UINT Bad = 0;
    bool Valid = Map.pData && Map.RowPitch >= Width * sizeof(UINT) && Map.RowPitch <= MAXDWORD / Height &&
                 (!Map.DepthPitch || Map.RowPitch * Height <= Map.DepthPitch);
    if (Valid)
    {
        for (UINT Y = 0; Y < Height; ++Y)
        {
            const BYTE *Row = (const BYTE *)Map.pData + (SIZE_T)Y * Map.RowPitch;
            for (UINT X = 0; X < Width; ++X)
            {
                UINT Actual, Expected = ExpectedAt(X, Y);
                memcpy(&Actual, Row + X * sizeof(UINT), sizeof(Actual));
                if (Actual != Expected && ++Bad == 1)
                    printf("%s first mismatch (%u,%u): BGRA=%08x expected=%08x\n", Pass, X, Y, Actual, Expected);
            }
        }
        printf("%s mismatches=%u/%u\n", Pass, Bad, Width * Height);
    }
    Context->Unmap(Stage, 0);
    return Check(Valid ? "Pixels" : "Invalid mapping", Valid && !Bad ? S_OK : E_FAIL, Pass);
}

struct Quad
{
    Com<ID3D11Texture2D> Target, Stage;
    Com<ID3D11RenderTargetView> View;
    Com<ID3D11ShaderResourceView> SourceView;
    Com<ID3D11Buffer> Constants;
    Com<ID3D11RasterizerState> Raster;

    bool Create(ID3D11Device *Device, bool Sampleable)
    {
        D3D11_TEXTURE2D_DESC Desc = {};
        Desc.Width = Width;
        Desc.Height = Height;
        Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
        Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        Desc.BindFlags = D3D11_BIND_RENDER_TARGET | (Sampleable ? D3D11_BIND_SHADER_RESOURCE : 0);
        if (!Target.Created(Sampleable ? "CreateTexture2D(RT|SRV)" : "CreateTexture2D(RT)",
                            Device->CreateTexture2D(&Desc, nullptr, &Target.Ptr)) ||
            (Sampleable && !SourceView.Created("Target SRV", Device->CreateShaderResourceView(Target.Ptr, nullptr, &SourceView.Ptr))) ||
            !View.Created("CreateRenderTargetView", Device->CreateRenderTargetView(Target.Ptr, nullptr, &View.Ptr)))
            return false;
        Desc.Usage = D3D11_USAGE_STAGING;
        Desc.BindFlags = 0;
        Desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        D3D11_RASTERIZER_DESC State = {};
        State.FillMode = D3D11_FILL_SOLID;
        State.CullMode = D3D11_CULL_NONE;
        State.DepthClipEnable = State.ScissorEnable = TRUE;
        return Stage.Created("CreateTexture2D(staging)", Device->CreateTexture2D(&Desc, nullptr, &Stage.Ptr)) &&
               Raster.Created("CreateRasterizerState", Device->CreateRasterizerState(&State, &Raster.Ptr));
    }

    bool Bind(ID3D11Device *Device, ID3D11DeviceContext *Context, const DwmGpuConstants &Data,
              ID3D11VertexShader *Vs, ID3D11PixelShader *Ps, ID3D11BlendState *Blend)
    {
        if (Constants.Ptr)
            Context->UpdateSubresource(Constants.Ptr, 0, nullptr, &Data, 0, 0);
        else
        {
            D3D11_BUFFER_DESC Buffer = {};
            Buffer.ByteWidth = sizeof(Data);
            Buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            D3D11_SUBRESOURCE_DATA Initial = {&Data, 0, 0};
            if (!Constants.Created("CreateBuffer(b0)", Device->CreateBuffer(&Buffer, &Initial, &Constants.Ptr)))
                return false;
        }
        const D3D11_VIEWPORT Viewport = {0, 0, Width, Height, 0, 1};
        Context->RSSetViewports(1, &Viewport);
        Context->RSSetState(Raster.Ptr);
        Context->OMSetRenderTargets(1, &View.Ptr, nullptr);
        Context->OMSetBlendState(Blend, nullptr, ~0u);
        Context->IASetInputLayout(nullptr);
        Context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        Context->VSSetShader(Vs, nullptr, 0);
        Context->PSSetShader(Ps, nullptr, 0);
        Context->VSSetConstantBuffers(0, 1, &Constants.Ptr);
        Context->PSSetConstantBuffers(0, 1, &Constants.Ptr);
        return true;
    }
};

static void Draw(ID3D11Device *Device, ID3D11DeviceContext *Context, const Programs &Objects)
{
    ID3D11VertexShader *Vs = Objects.Vertex[0].Ptr;
    ID3D11PixelShader *Ps = Objects.Pixel[DwmShaderSolid].Ptr;
    if (!Vs || !Ps)
    {
        Check("Draw prerequisite", E_FAIL, !Vs ? "QuadVS" : "SolidPS");
        return;
    }
    Quad Q;
    if (!Q.Create(Device, false)) return;
    const FLOAT Blue[] = {0, 0, 1, 1};
    Context->ClearRenderTargetView(Q.View.Ptr, Blue);
    if (!ReadPixels(Context, Q.Target.Ptr, Q.Stage.Ptr, "Clear", [](UINT, UINT) { return 0xff0000ffu; })) return;

    DwmGpuConstants Data = {};
    Data.Rectangle[0] = 5;
    Data.Rectangle[1] = 3;
    Data.Rectangle[2] = 53;
    Data.Rectangle[3] = 27;
    Data.TargetSize[0] = Width;
    Data.TargetSize[1] = Height;
    Data.Brush[0] = Data.Brush[3] = 1;
    if (!Q.Bind(Device, Context, Data, Vs, Ps, nullptr)) return;
    const D3D11_RECT Clip = {9, 1, 62, 23};
    Context->RSSetScissorRects(1, &Clip);
    puts("Draw(4,0) QuadVS/SolidPS");
    Context->Draw(4, 0);
    Context->OMSetRenderTargets(0, nullptr, nullptr);
    ReadPixels(Context, Q.Target.Ptr, Q.Stage.Ptr, "Draw", [](UINT X, UINT Y) {
        return X >= 9 && X < 53 && Y >= 3 && Y < 23 ? 0xffff0000u : 0xff0000ffu;
    });
    Context->ClearState();
}

struct InputDraw
{
    Com<ID3D11VertexShader> Vs;
    Com<ID3D11InputLayout> Layout;
    Com<ID3D11Buffer> Vb, Ib;
    Events Queries;
    Quad Q;

    template<size_t V, size_t I>
    bool Create(ID3D11Device *Device, const FLOAT (&Vertices)[V][6], const USHORT (&Indices)[I])
    {
        static const char Source[] =
            "struct Out {float4 p:SV_Position; float2 uv:TEXCOORD0;};"
            "Out main(float4 p:POSITION,float2 uv:TEXCOORD0){Out o;o.p=p;o.uv=uv;return o;}";
        const D3D11_INPUT_ELEMENT_DESC Elements[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0}
        };
        const D3D11_BUFFER_DESC VbDesc = {sizeof(Vertices), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
        const D3D11_BUFFER_DESC IbDesc = {sizeof(Indices), D3D11_USAGE_IMMUTABLE, D3D11_BIND_INDEX_BUFFER, 0, 0, 0};
        const D3D11_SUBRESOURCE_DATA VbData = {Vertices, 0, 0}, IbData = {Indices, 0, 0};
        auto Compile = Load<decltype(&D3DCompile)>("d3dcompiler_47.dll", "D3DCompile");
        if (!Compile) return false;
        Com<ID3DBlob> Code, Errors;
        HRESULT Hr = Compile(Source, sizeof(Source) - 1, "IndexedVS", nullptr, nullptr, "main", "vs_4_0",
                             D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &Code.Ptr, &Errors.Ptr);
        if (Errors.Ptr) printf("%.*s\n", (int)Errors->GetBufferSize(), (const char *)Errors->GetBufferPointer());
        if (!Code.Created("D3DCompile", Hr, "IndexedVS")) return false;
        const void *Bytes = Code->GetBufferPointer();
        SIZE_T Size = Code->GetBufferSize();
        if (!Vs.Created("CreateVertexShader", Device->CreateVertexShader(Bytes, Size, nullptr, &Vs.Ptr), "IndexedVS") ||
            !Layout.Created("CreateInputLayout", Device->CreateInputLayout(Elements, ARRAYSIZE(Elements), Bytes, Size, &Layout.Ptr)) ||
            !Vb.Created("CreateBuffer(VB)", Device->CreateBuffer(&VbDesc, &VbData, &Vb.Ptr)) ||
            !Ib.Created("CreateBuffer(IB)", Device->CreateBuffer(&IbDesc, &IbData, &Ib.Ptr))) return false;

        Queries.Create(Device);
        return Queries.Completion.Ptr && Queries.ClientCopies.Ptr && Q.Create(Device, false);
    }

    bool Bind(ID3D11Device *Device, ID3D11DeviceContext *Context, ID3D11PixelShader *Solid,
              const D3D11_RECT &Clip, bool Indexed)
    {
        const FLOAT Blue[] = {0, 0, 1, 1};
        const UINT Stride = 6 * sizeof(FLOAT), Offset = 0;
        DwmGpuConstants Data = {};
        Data.Brush[0] = Data.Brush[3] = 1;
        Context->ClearRenderTargetView(Q.View.Ptr, Blue);
        if (!Q.Bind(Device, Context, Data, Vs.Ptr, Solid, nullptr)) return false;
        Context->RSSetScissorRects(1, &Clip);
        Context->IASetInputLayout(Layout.Ptr);
        Context->IASetVertexBuffers(0, 1, &Vb.Ptr, &Stride, &Offset);
        if (Indexed) Context->IASetIndexBuffer(Ib.Ptr, DXGI_FORMAT_R16_UINT, sizeof(USHORT));
        Context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        return true;
    }

    template<class Pixel>
    bool Read(ID3D11DeviceContext *Context, const char *Name, Pixel ExpectedAt)
    {
        Context->OMSetRenderTargets(0, nullptr, nullptr);
        return WaitEvent(Context, Queries.Completion.Ptr, "EVENT(COMPLETION)", Name) &&
               ReadPixels(Context, Q.Target.Ptr, Q.Stage.Ptr, Name, ExpectedAt, Queries.ClientCopies.Ptr);
    }
};

static void DrawIndexed(ID3D11Device *Device, ID3D11DeviceContext *Context, ID3D11PixelShader *Solid)
{
    const FLOAT Vertices[][6] = {
        {-0.875f, 0.75f, 0, 1, 0, 0}, {-0.25f, 0.75f, 0, 1, 1, 0},
        {-0.875f, -0.25f, 0, 1, 0, 1}, {-0.25f, -0.25f, 0, 1, 1, 1},
        {0, 0.5f, 0, 1, 0, 0}, {0.875f, 0.5f, 0, 1, 1, 0},
        {0, -0.75f, 0, 1, 0, 1}, {0.875f, -0.75f, 0, 1, 1, 1}
    };
    const USHORT Indices[] = {3, 3, 0, 1, 2, 2, 1, 3};
    const D3D11_RECT Clip = {0, 0, Width, Height};
    const struct { const char *Name; INT Base; UINT Left, Top, Right, Bottom; } Cases[] = {
        {"DrawIndexed base=0", 0, 4, 4, 24, 20},
        {"DrawIndexed base=4", 4, 32, 8, 60, 28}
    };
    if (!Solid) { Check("DrawIndexed prerequisite", E_FAIL, "SolidPS"); return; }
    InputDraw Input;
    if (!Input.Create(Device, Vertices, Indices)) return;
    for (const auto &Test : Cases)
    {
        if (!Input.Bind(Device, Context, Solid, Clip, true)) break;
        printf("DrawIndexed(6,1,%d) IndexedVS/SolidPS\n", Test.Base);
        Context->DrawIndexed(6, 1, Test.Base);
        if (!Input.Read(Context, Test.Name, [&](UINT X, UINT Y) {
            return X >= Test.Left && X < Test.Right && Y >= Test.Top && Y < Test.Bottom ? 0xffff0000u : 0xff0000ffu;
        })) break;
    }
    Context->ClearState();
}

static LONG EdgeAtCenter(POINT A, POINT B, LONG X, LONG Y)
{
    return (B.x - A.x) * (2 * Y + 1 - 2 * A.y) - (B.y - A.y) * (2 * X + 1 - 2 * A.x);
}

static void DrawTriangles(ID3D11Device *Device, ID3D11DeviceContext *Context, ID3D11PixelShader *Solid)
{
    const FLOAT Vertices[][6] = {
        {-0.875f, 0.75f, 0, 1, 0, 0}, {0.625f, 0.375f, 0, 1, 1, 0}, {-0.375f, -0.75f, 0, 1, 0, 1},
        {0.875f, 0.75f, 0, 1, 0, 0}, {0, 0, 0, 1, 1, 1},
        {0.375f, -0.75f, 0, 1, 0, 1}, {-0.625f, 0.375f, 0, 1, 1, 0}
    };
    const USHORT Indices[] = {1, 1, 0, 2, 3};
    const struct { const char *Name; bool Indexed; D3D11_RECT Clip; POINT A, B, C; } Cases[] = {
        {"Draw(3,0)", false, {10, 7, 46, 24}, {4, 4}, {52, 10}, {20, 28}},
        {"DrawIndexed(3,1,3)", true, {18, 7, 54, 24}, {60, 4}, {44, 28}, {12, 10}}
    };
    if (!Solid) { Check("Triangle prerequisite", E_FAIL, "SolidPS"); return; }
    InputDraw Input;
    if (!Input.Create(Device, Vertices, Indices)) return;
    for (const auto &Test : Cases)
    {
        const D3D11_RECT &Clip = Test.Clip;
        if (!Input.Bind(Device, Context, Solid, Clip, Test.Indexed)) break;
        printf("%s IndexedVS/SolidPS scissor=[%ld,%ld,%ld,%ld)\n", Test.Name, Clip.left, Clip.top, Clip.right, Clip.bottom);
        if (Test.Indexed) Context->DrawIndexed(3, 1, 3);
        else Context->Draw(3, 0);
        UINT Covered = 0, Visible = 0;
        bool CenterHit = false;
        if (!Input.Read(Context, Test.Name, [&](LONG X, LONG Y) {
            LONG AB = EdgeAtCenter(Test.A, Test.B, X, Y);
            LONG BC = EdgeAtCenter(Test.B, Test.C, X, Y);
            LONG CA = EdgeAtCenter(Test.C, Test.A, X, Y);
            if (!AB || !BC || !CA) CenterHit = true;
            if (AB <= 0 || BC <= 0 || CA <= 0) return 0xff0000ffu;
            ++Covered;
            if (X < Clip.left || X >= Clip.right || Y < Clip.top || Y >= Clip.bottom) return 0xff0000ffu;
            ++Visible;
            return 0xffff0000u;
        })) break;
        if (!Check("Triangle coverage", !CenterHit && Covered == 528 && Visible == 452 ? S_OK : E_FAIL, Test.Name)) break;
    }
    Context->ClearState();
}

struct Image
{
    Com<ID3D11Texture2D> Texture;
    Com<ID3D11ShaderResourceView> View;

    bool Create(ID3D11Device *Device, const char *Name, UINT Size, const UINT *Pixels, UINT Pitch)
    {
        D3D11_TEXTURE2D_DESC Desc = {};
        Desc.Width = Desc.Height = Size;
        Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
        Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        Desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA Initial = {Pixels, Pitch, 0};
        return Texture.Created("CreateTexture2D(SRV)", Device->CreateTexture2D(&Desc, &Initial, &Texture.Ptr), Name) &&
               View.Created("CreateShaderResourceView", Device->CreateShaderResourceView(Texture.Ptr, nullptr, &View.Ptr), Name);
    }
};

static UINT Ramp(UINT Pixel, bool Linear)
{
    if (!Linear) return Pixel < 4 ? 0 : 192;
    return Pixel < 2 ? 0 : Pixel >= 6 ? 192 : (2 * Pixel - 3) * 24;
}

static void DrawTextures(ID3D11Device *Device, ID3D11DeviceContext *Context, const Programs &Objects,
                         const DrawStates &States, const Events &Queries)
{
    const UINT Pixels[2][3] = {{0x20c00000, 0x400000c0, 0xdeadbeef}, {0x80c0c000, 0xe000c0c0, 0xdeadbeef}};
    const UINT Mask[2][2] = {{0xffffffff, 0xff000000}, {0xffff0000, 0xff00ffff}};
    const UINT Empty = 0;
    const FLOAT Background[] = {0.2f, 0.4f, 0.8f, 0.6f};
    const UINT Clear = 0x993366cc;
    Quad Q;
    Image Source, Fallback;
    if (!Q.Create(Device, true) || !Source.Create(Device, "source", 2, Pixels[0], sizeof(Pixels[0])) ||
        !Fallback.Create(Device, "fallback", 1, &Empty, sizeof(Empty))) return;
    DwmGpuConstants Data = {};
    Data.TargetSize[0] = Width;
    Data.TargetSize[1] = Height;
    Data.SourceSize[0] = Data.SourceSize[1] = 2;
    const char *Passes[] = {"CopyPlainPS point", "CopyPlainPS linear", "PointerPS invert"};
    for (UINT I = 0; I < ARRAYSIZE(Passes); ++I)
    {
        const char *Pass = Passes[I];
        bool Invert = I == 2, Linear = I != 0;
        ID3D11VertexShader *Vs = Objects.Vertex[0].Ptr;
        ID3D11PixelShader *Ps = Objects.Pixel[Invert ? DwmShaderPointerSprite : DwmShaderCopyPlain].Ptr;
        ID3D11SamplerState *Samplers[] = {Linear ? States.Linear.Ptr : States.Point.Ptr, States.Point.Ptr};
        if (!Vs || !Ps || !Samplers[0] || !Samplers[1] || (Invert && !States.Invert.Ptr))
        {
            Check("Draw prerequisite", E_FAIL, Pass);
            continue;
        }
        if (Invert) Context->UpdateSubresource(Source.Texture.Ptr, 0, nullptr, Mask, sizeof(Mask[0]), 0);
        UINT Left = 7 + 16 * I, Top = 5 + 3 * I, Size = Invert ? 2 : 8;
        UINT Alpha = Linear ? 204 : 51;
        Data.Rectangle[0] = (FLOAT)Left;
        Data.Rectangle[1] = (FLOAT)Top;
        Data.Rectangle[2] = (FLOAT)(Left + Size);
        Data.Rectangle[3] = (FLOAT)(Top + Size);
        Data.SourceSize[2] = Alpha / 255.0f;
        Context->ClearRenderTargetView(Q.View.Ptr, Background);
        if (!Q.Bind(Device, Context, Data, Vs, Ps, Invert ? States.Invert.Ptr : nullptr)) break;
        Context->PSSetSamplers(0, ARRAYSIZE(Samplers), Samplers);
        ID3D11ShaderResourceView *Views[] = {Source.View.Ptr, Fallback.View.Ptr, Fallback.View.Ptr};
        Context->PSSetShaderResources(0, ARRAYSIZE(Views), Views);
        UINT Trim = Invert ? 0 : 1;
        const D3D11_RECT Clip = {(LONG)(Left + Trim), (LONG)Top, (LONG)(Left + Size), (LONG)(Top + Size - Trim)};
        Context->RSSetScissorRects(1, &Clip);
        printf("Draw(4,0) QuadVS/%s\n", Pass);
        Context->Draw(4, 0);
        ID3D11ShaderResourceView *Unbound[3] = {};
        Context->PSSetShaderResources(0, ARRAYSIZE(Unbound), Unbound);
        Context->OMSetRenderTargets(0, nullptr, nullptr);
        if (Queries.Completion.Ptr && !WaitEvent(Context, Queries.Completion.Ptr, "EVENT(COMPLETION)", Pass)) break;
        ReadPixels(Context, Q.Target.Ptr, Q.Stage.Ptr, Pass, [&](UINT X, UINT Y) {
            if (X < (UINT)Clip.left || X >= (UINT)Clip.right || Y < (UINT)Clip.top || Y >= (UINT)Clip.bottom)
                return Clear;
            X -= Left;
            Y -= Top;
            if (Invert) return Clear ^ (Mask[Y][X] & 0x00ffffffu);
            UINT Blue = Ramp(X, Linear), Green = Ramp(Y, Linear);
            return (Alpha << 24) | ((192 - Blue) << 16) | (Green << 8) | Blue;
        }, Queries.ClientCopies.Ptr);
    }
    Context->ClearState();
}

int main(int argc, char **argv)
{
    bool Handshake = argc == 2 && !strcmp(argv[1], "--handshake");
    bool DrawOnly = argc == 2 && !strcmp(argv[1], "--draw-only");
    bool Indexed = argc == 2 && !strcmp(argv[1], "--draw-indexed");
    bool Triangle = argc == 2 && !strcmp(argv[1], "--triangle");
    bool Direct = DrawOnly || Indexed || Triangle;
    if (argc > 3 || (argc > 1 && !Handshake && !Direct && strcmp(argv[1], "--compile-only")))
    {
        puts("usage: lg110_standard [--handshake | --draw-only | --draw-indexed | --triangle | --compile-only [Entry]]");
        return 2;
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    Com<ID3D11Device> Device;
    Com<ID3D11DeviceContext> Context;
    Programs Objects;
    bool Ready = (argc == 1 || Direct || Handshake) && OpenDevice(Device, Context, Handshake, Direct);
    if (Handshake && Ready)
    {
        UINT Support = 0, Quality = 0, Quality2 = 0;
        Check("CheckFormatSupport(BGRA8)", Device->CheckFormatSupport(DXGI_FORMAT_B8G8R8A8_UNORM, &Support));
        Check("CheckMultisampleQualityLevels(BGRA8,1)", Device->CheckMultisampleQualityLevels(DXGI_FORMAT_B8G8R8A8_UNORM, 1, &Quality));
        Check("CheckMultisampleQualityLevels(BGRA8,2)", Device->CheckMultisampleQualityLevels(DXGI_FORMAT_B8G8R8A8_UNORM, 2, &Quality2));
        printf("API BGRA8 support=%08x quality levels 1x=%u 2x=%u\n", Support, Quality, Quality2);
        const UINT Required = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_RENDER_TARGET |
                              D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_BLENDABLE;
        Check("DWM BGRA8", (Support & Required) == Required && Quality ? S_OK : DXGI_ERROR_UNSUPPORTED);
    }
    if (Ready && !Direct) Shared(Device.Ptr);
    if (!Handshake) Shaders(Ready ? Device.Ptr : nullptr, Objects, DrawOnly, (Indexed || Triangle) ? "SolidPS" : argc == 3 ? argv[2] : nullptr);
    if (Ready && DrawOnly) Draw(Device.Ptr, Context.Ptr, Objects);
    if (Ready && Indexed) DrawIndexed(Device.Ptr, Context.Ptr, Objects.Pixel[DwmShaderSolid].Ptr);
    if (Ready && Triangle) DrawTriangles(Device.Ptr, Context.Ptr, Objects.Pixel[DwmShaderSolid].Ptr);
    if (Ready && !Direct)
    {
        DrawStates States;
        Events Queries;
        States.Create(Device.Ptr);
        Queries.Create(Device.Ptr);
        if (Handshake)
        {
            if (Queries.Completion.Ptr) WaitEvent(Context.Ptr, Queries.Completion.Ptr, "EVENT(COMPLETION)", "handshake");
            if (Queries.ClientCopies.Ptr) WaitEvent(Context.Ptr, Queries.ClientCopies.Ptr, "EVENT(CLIENT_COPIES)", "handshake");
        }
        else
        {
            Draw(Device.Ptr, Context.Ptr, Objects);
            DrawTextures(Device.Ptr, Context.Ptr, Objects, States, Queries);
        }
    }
    if (Ready) Check("GetDeviceRemovedReason", Device->GetDeviceRemovedReason());
    if (FirstStage)
    {
        printf("FAIL first=%s %s hr=%08x\n", FirstStage, FirstEntry, (UINT)FirstError);
        return 1;
    }
    puts(Handshake ? "LG110 handshake PASS" : DrawOnly ? "LG110 draw-only PASS" : Indexed ? "LG110 draw-indexed PASS" :
         Triangle ? "LG110 triangle PASS" : Ready ? "LG110 standard D3D11 PASS" : "DWM compile-only PASS");
    return 0;
}
