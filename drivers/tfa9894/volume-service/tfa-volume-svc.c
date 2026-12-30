#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <propkeydef.h>

/* TFA9894 driver ABI, version 2.0.0.1. */
#define SET_VOLUME 0x0022E000
#define GET_STATUS 0x0022E008
#define SERVICE_NAME L"TfaVolumeService"
#define HEALTH_INTERVAL 2000
#define DISCOVERY_INTERVAL 10000

typedef struct {
    ULONG Ready, InitFailed, Powered, VolCode, Muted, Reg00, Reg10, Reg51;
} TFA_STATUS;

static const PROPERTYKEY wave_path = {
    {0x233164c8, 0x1b2c, 0x4c7d, {0xbc,0x68,0xb6,0x71,0x68,0x7a,0x25,0x67}}, 1
};
/* The SDK headers declare these IDs but the ARM64 uuid.lib omits them. */
const CLSID CLSID_MMDeviceEnumerator = {0xbcde0395,0xe52f,0x467c,{0x8e,0x3d,0xc4,0x57,0x92,0x91,0x69,0x2e}};
const IID IID_IMMDeviceEnumerator = {0xa95664d2,0x9614,0x4f35,{0xa7,0x46,0xde,0x8d,0xb6,0x36,0x17,0xe6}};
const IID IID_IMMNotificationClient = {0x7991eec9,0x7e89,0x4d85,{0x83,0x90,0x6c,0x70,0x3c,0xec,0x60,0xc0}};
const IID IID_IAudioEndpointVolume = {0x5cdf2c82,0x841e,0x4546,{0x97,0x22,0x0c,0xf7,0x40,0x78,0x22,0x9a}};
const IID IID_IAudioEndpointVolumeCallback = {0x657804fa,0xd6ad,0x4496,{0x8a,0x60,0x35,0x27,0x52,0xaf,0x4f,0x89}};

/* IsEqualGUID in the C SDK uses memcmp. Keep the executable CRT-independent. */
int memcmp(const void *left, const void *right, size_t count)
{
    const unsigned char *a = left, *b = right;
    for (size_t i = 0; i < count; ++i)
        if (a[i] != b[i]) return (int)a[i] - (int)b[i];
    return 0;
}
static HANDLE stop_event, change_event;
static volatile LONG topology_changed = 1;
static volatile LONG resume_pending;
static SERVICE_STATUS_HANDLE service_handle;
static SERVICE_STATUS service_status;

/* Driver Store package files are read-only. Runtime logs belong in DriverData. */
static void log_line(const WCHAR *message, DWORD value)
{
    WCHAR path[MAX_PATH], line[512];
    SYSTEMTIME now;
    DWORD n = GetEnvironmentVariableW(L"DriverData", path, ARRAYSIZE(path));
    if (!n || n >= ARRAYSIZE(path) - 48) return;
    lstrcatW(path, L"\\FajitaAudio");
    if (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return;
    DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return;
    lstrcatW(path, L"\\volume-service.log");
    HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    if (GetFileSize(file, NULL) >= 1024*1024) SetEndOfFile(file);
    SetFilePointer(file, 0, NULL, FILE_END);
    GetLocalTime(&now);
    wsprintfW(line, L"%04u-%02u-%02u %02u:%02u:%02u.%03u %s (0x%08X)\r\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
        now.wSecond, now.wMilliseconds, message, value);
    char buffer[1536];
    int bytes = WideCharToMultiByte(CP_UTF8, 0, line, lstrlenW(line),
        buffer, sizeof(buffer), NULL, NULL);
    DWORD written;
    if (bytes > 0) WriteFile(file, buffer, (DWORD)bytes, &written, NULL);
    CloseHandle(file);
}

/* Callbacks only signal the worker. Objects live for the entire process. */
typedef struct { IAudioEndpointVolumeCallback iface; LONG refs; } VOLUME_CALLBACK;
typedef struct { IMMNotificationClient iface; LONG refs; } DEVICE_CALLBACK;

static HRESULT STDMETHODCALLTYPE volume_query(IAudioEndpointVolumeCallback *self, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IAudioEndpointVolumeCallback))
        return E_NOINTERFACE;
    *out = self;
    IAudioEndpointVolumeCallback_AddRef(self);
    return S_OK;
}
static ULONG STDMETHODCALLTYPE volume_add(IAudioEndpointVolumeCallback *self)
{ return InterlockedIncrement(&((VOLUME_CALLBACK *)self)->refs); }
static ULONG STDMETHODCALLTYPE volume_release(IAudioEndpointVolumeCallback *self)
{ return InterlockedDecrement(&((VOLUME_CALLBACK *)self)->refs); }
static HRESULT STDMETHODCALLTYPE volume_notify(IAudioEndpointVolumeCallback *self, PAUDIO_VOLUME_NOTIFICATION_DATA data)
{
    (void)self; (void)data;
    SetEvent(change_event);
    return S_OK;
}
static IAudioEndpointVolumeCallbackVtbl volume_vtable = {
    volume_query, volume_add, volume_release, volume_notify
};
static VOLUME_CALLBACK volume_callback = {{&volume_vtable}, 1};

static HRESULT STDMETHODCALLTYPE device_query(IMMNotificationClient *self, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IMMNotificationClient))
        return E_NOINTERFACE;
    *out = self;
    IMMNotificationClient_AddRef(self);
    return S_OK;
}
static ULONG STDMETHODCALLTYPE device_addref(IMMNotificationClient *self)
{ return InterlockedIncrement(&((DEVICE_CALLBACK *)self)->refs); }
static ULONG STDMETHODCALLTYPE device_release(IMMNotificationClient *self)
{ return InterlockedDecrement(&((DEVICE_CALLBACK *)self)->refs); }
static void signal_topology(void)
{
    InterlockedExchange(&topology_changed, 1);
    SetEvent(change_event);
}
static HRESULT STDMETHODCALLTYPE device_changed(IMMNotificationClient *self, LPCWSTR id, DWORD state)
{ (void)self; (void)id; (void)state; signal_topology(); return S_OK; }
static HRESULT STDMETHODCALLTYPE device_added(IMMNotificationClient *self, LPCWSTR id)
{ (void)self; (void)id; signal_topology(); return S_OK; }
static HRESULT STDMETHODCALLTYPE device_removed(IMMNotificationClient *self, LPCWSTR id)
{ (void)self; (void)id; signal_topology(); return S_OK; }
static HRESULT STDMETHODCALLTYPE device_default(IMMNotificationClient *self, EDataFlow flow, ERole role, LPCWSTR id)
{ (void)self; (void)flow; (void)role; (void)id; return S_OK; }
static HRESULT STDMETHODCALLTYPE device_property(IMMNotificationClient *self, LPCWSTR id, const PROPERTYKEY key)
{
    (void)self; (void)id;
    if (key.pid == wave_path.pid && IsEqualGUID(&key.fmtid, &wave_path.fmtid)) signal_topology();
    return S_OK;
}
static IMMNotificationClientVtbl device_vtable = {
    device_query, device_addref, device_release, device_changed, device_added,
    device_removed, device_default, device_property
};
static DEVICE_CALLBACK device_callback = {{&device_vtable}, 1};

static BOOL is_speaker_path(const WCHAR *path)
{
    const WCHAR prefix[] = L"{2}.\\\\?\\audd#ven_samm&dev_0801&subsys_renega0e#";
    const WCHAR suffix[] = L"\\wavespeaker";
    int n = lstrlenW(path), p = ARRAYSIZE(prefix)-1, s = ARRAYSIZE(suffix)-1;
    return n >= p+s &&
        CompareStringOrdinal(path, p, prefix, p, TRUE) == CSTR_EQUAL &&
        CompareStringOrdinal(path+n-s, s, suffix, s, TRUE) == CSTR_EQUAL;
}

static BOOL is_speaker(IMMDevice *device, LPCWSTR id)
{
    IPropertyStore *store = NULL;
    BOOL match = FALSE, available = FALSE;
    if (SUCCEEDED(IMMDevice_OpenPropertyStore(device, STGM_READ, &store))) {
        PROPVARIANT value = {0};
        if (SUCCEEDED(IPropertyStore_GetValue(store, &wave_path, &value)) &&
            value.vt == VT_LPWSTR && value.pwszVal) {
            available = TRUE;
            match = is_speaker_path(value.pwszVal);
        }
        PropVariantClear(&value);
        IPropertyStore_Release(store);
    }
    if (!available) {
        /* Some Windows builds do not expose this property through IPropertyStore. */
        const WCHAR root[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render\\";
        const WCHAR id_prefix[] = L"{0.0.0.00000000}.";
        WCHAR key[256], path[512];
        int prefix_len = ARRAYSIZE(id_prefix)-1;
        if (lstrlenW(id) != prefix_len+38 ||
            CompareStringOrdinal(id, prefix_len, id_prefix, prefix_len, TRUE) != CSTR_EQUAL)
            return FALSE;
        lstrcpyW(key, root);
        lstrcatW(key, id+prefix_len);
        lstrcatW(key, L"\\Properties");
        DWORD bytes = sizeof(path);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, key,
            L"{233164c8-1b2c-4c7d-bc68-b671687a2567},1",
            RRF_RT_REG_SZ, NULL, path, &bytes) == ERROR_SUCCESS)
            match = is_speaker_path(path);
    }
    return match;
}

/* Ambiguous matches are rejected rather than controlling the wrong hardware. */
static LPWSTR find_speaker(IMMDeviceEnumerator *enumerator)
{
    IMMDeviceCollection *devices = NULL;
    LPWSTR result = NULL;
    UINT count = 0;
    if (FAILED(IMMDeviceEnumerator_EnumAudioEndpoints(enumerator, eRender,
        DEVICE_STATE_ACTIVE, &devices))) return NULL;
    if (SUCCEEDED(IMMDeviceCollection_GetCount(devices, &count))) {
        for (UINT i = 0; i < count; ++i) {
            IMMDevice *device = NULL;
            LPWSTR id = NULL;
            if (FAILED(IMMDeviceCollection_Item(devices, i, &device))) continue;
            if (SUCCEEDED(IMMDevice_GetId(device, &id)) && is_speaker(device, id)) {
                if (result) {
                    CoTaskMemFree(result);
                    result = NULL;
                    CoTaskMemFree(id);
                    IMMDevice_Release(device);
                    break;
                }
                result = id;
                id = NULL;
            }
            CoTaskMemFree(id);
            IMMDevice_Release(device);
        }
    }
    IMMDeviceCollection_Release(devices);
    return result;
}

static void close_volume(IAudioEndpointVolume **volume, LPWSTR *id, BOOL *registered)
{
    if (*volume) {
        if (*registered)
            IAudioEndpointVolume_UnregisterControlChangeNotify(*volume, &volume_callback.iface);
        IAudioEndpointVolume_Release(*volume);
    }
    CoTaskMemFree(*id);
    *volume = NULL;
    *id = NULL;
    *registered = FALSE;
}

static void discover(IMMDeviceEnumerator *enumerator, IAudioEndpointVolume **volume,
    LPWSTR *id, BOOL *registered)
{
    LPWSTR candidate = find_speaker(enumerator);
    if (candidate && *id && lstrcmpiW(candidate, *id) == 0) {
        CoTaskMemFree(candidate);
        return;
    }
    if (*volume) log_line(L"speaker detached", 0);
    close_volume(volume, id, registered);
    if (!candidate) return;
    IMMDevice *device = NULL;
    HRESULT hr = IMMDeviceEnumerator_GetDevice(enumerator, candidate, &device);
    if (SUCCEEDED(hr)) {
        hr = IMMDevice_Activate(device, &IID_IAudioEndpointVolume,
            CLSCTX_ALL, NULL, (void **)volume);
        IMMDevice_Release(device);
    }
    if (SUCCEEDED(hr)) {
        *id = candidate;
        hr = IAudioEndpointVolume_RegisterControlChangeNotify(*volume, &volume_callback.iface);
        *registered = SUCCEEDED(hr);
        log_line(candidate, hr);
    } else {
        CoTaskMemFree(candidate);
        log_line(L"speaker activation failed", hr);
    }
}

static BOOL get_code(IAudioEndpointVolume *volume, ULONG *code)
{
    BOOL muted;
    float db;
    if (FAILED(IAudioEndpointVolume_GetMute(volume, &muted)) ||
        FAILED(IAudioEndpointVolume_GetMasterVolumeLevel(volume, &db)) ||
        !(db >= -10000.0f && db <= 10000.0f)) return FALSE;
    if (muted) *code = 255;
    else if (db <= -127.4f) *code = 254;
    else if (db >= 0) *code = 0;
    else {
        /* Match Math.Round's nearest-even quantization in the previous bridge. */
        float steps = -db * 2;
        ULONG whole = (ULONG)steps;
        float fraction = steps - whole;
        *code = whole + (fraction > 0.5f || (fraction == 0.5f && (whole & 1)));
        if (*code > 254) *code = 254;
    }
    return TRUE;
}

static BOOL status_ioctl(HANDLE amp, DWORD request, ULONG *code, TFA_STATUS *status)
{
    DWORD bytes = 0;
    return DeviceIoControl(amp, request, code, code ? sizeof(*code) : 0,
        status, sizeof(*status), &bytes, NULL) && bytes == sizeof(*status);
}

static void worker(void)
{
    IMMDeviceEnumerator *enumerator = NULL;
    IAudioEndpointVolume *volume = NULL;
    LPWSTR id = NULL;
    BOOL registered = FALSE, notifications = FALSE, ready = FALSE;
    HANDLE amp = INVALID_HANDLE_VALUE;
    ULONGLONG next_health = 0, next_discovery = 0;
    ULONG last_code = 256;
    DWORD reason;
    HANDLE events[] = {stop_event, change_event};
    do {
        ULONGLONG now = GetTickCount64();
        if (InterlockedExchange(&resume_pending, 0)) {
            last_code = 256;
            next_health = 0;
        }
        if (!enumerator) {
            HRESULT hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL,
                CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&enumerator);
            if (SUCCEEDED(hr)) {
                notifications = SUCCEEDED(IMMDeviceEnumerator_RegisterEndpointNotificationCallback(
                    enumerator, &device_callback.iface));
                log_line(L"endpoint notifications", notifications);
            }
        }
        if (enumerator && (InterlockedExchange(&topology_changed, 0) ||
            now >= next_discovery)) {
            discover(enumerator, &volume, &id, &registered);
            next_discovery = now + DISCOVERY_INTERVAL;
        }
        if (now >= next_health) {
            next_health = now + HEALTH_INTERVAL;
            if (amp == INVALID_HANDLE_VALUE)
                amp = CreateFileW(L"\\\\.\\Tfa9894", GENERIC_READ|GENERIC_WRITE,
                    FILE_SHARE_READ|FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            TFA_STATUS status;
            BOOL ok = amp != INVALID_HANDLE_VALUE && status_ioctl(amp, GET_STATUS, NULL, &status);
            if (!ok && amp != INVALID_HANDLE_VALUE) {
                CloseHandle(amp);
                amp = INVALID_HANDLE_VALUE;
            }
            BOOL new_ready = ok && status.Ready && !status.InitFailed;
            if (new_ready != ready) log_line(L"amplifier ready", new_ready);
            if (!new_ready || !ready ||
                (last_code == 255 ? !status.Muted : status.Muted || status.VolCode != last_code) ||
                (status.Reg51 >> 8) != last_code)
                last_code = 256;
            ready = new_ready;
        }
        if (volume) {
            ULONG code;
            if (!get_code(volume, &code)) {
                close_volume(&volume, &id, &registered);
                last_code = 256;
                next_discovery = 0;
                /* Refresh the enumerator after AudioSrv failures. */
                if (notifications) IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(
                    enumerator, &device_callback.iface);
                IMMDeviceEnumerator_Release(enumerator);
                enumerator = NULL;
                notifications = FALSE;
            } else if (ready && code != last_code) {
                TFA_STATUS status;
                if (status_ioctl(amp, SET_VOLUME, &code, &status)) {
                    last_code = code;
                    log_line(L"volume synchronized", code);
                } else {
                    log_line(L"volume write failed", GetLastError());
                    ready = FALSE;
                    last_code = 256;
                }
            }
        }
        reason = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, HEALTH_INTERVAL);
    } while (reason == WAIT_OBJECT_0+1 || reason == WAIT_TIMEOUT);
    close_volume(&volume, &id, &registered);
    if (enumerator) {
        if (notifications)
            IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(enumerator, &device_callback.iface);
        IMMDeviceEnumerator_Release(enumerator);
    }
    if (amp != INVALID_HANDLE_VALUE) CloseHandle(amp);
}

static DWORD WINAPI control_handler(DWORD control, DWORD event, LPVOID data, LPVOID context)
{
    (void)data; (void)context;
    switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        service_status.dwControlsAccepted = 0;
        service_status.dwCurrentState = SERVICE_STOP_PENDING;
        service_status.dwWaitHint = 5000;
        SetServiceStatus(service_handle, &service_status);
        SetEvent(stop_event);
        return NO_ERROR;
    case SERVICE_CONTROL_POWEREVENT:
        if (event == PBT_APMRESUMEAUTOMATIC || event == PBT_APMRESUMESUSPEND) {
            InterlockedExchange(&resume_pending, 1);
            signal_topology();
        }
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

static void WINAPI service_main(DWORD argc, LPWSTR *argv)
{
    (void)argc; (void)argv;
    stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    change_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    service_handle = RegisterServiceCtrlHandlerExW(SERVICE_NAME, control_handler, NULL);
    if (!service_handle) return;
    service_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    service_status.dwCurrentState = SERVICE_START_PENDING;
    service_status.dwWaitHint = 5000;
    SetServiceStatus(service_handle, &service_status);
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (stop_event && change_event && SUCCEEDED(hr)) {
        log_line(L"service started", 1);
        service_status.dwCurrentState = SERVICE_RUNNING;
        service_status.dwControlsAccepted = SERVICE_ACCEPT_STOP|SERVICE_ACCEPT_SHUTDOWN|SERVICE_ACCEPT_POWEREVENT;
        service_status.dwWaitHint = 0;
        SetServiceStatus(service_handle, &service_status);
        worker();
        CoUninitialize();
        log_line(L"service stopped", 0);
    } else {
        service_status.dwWin32ExitCode = ERROR_SERVICE_SPECIFIC_ERROR;
        service_status.dwServiceSpecificExitCode = FAILED(hr) ? hr : ERROR_NOT_ENOUGH_MEMORY;
    }
    service_status.dwCurrentState = SERVICE_STOPPED;
    service_status.dwControlsAccepted = 0;
    service_status.dwWaitHint = 0;
    SetServiceStatus(service_handle, &service_status);
}

void mainCRTStartup(void)
{
    SERVICE_TABLE_ENTRYW table[] = {{SERVICE_NAME, service_main}, {NULL, NULL}};
    ExitProcess(StartServiceCtrlDispatcherW(table) ? 0 : GetLastError());
}
