#define COBJMACROS
#define INITGUID
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <shlobj.h>
#include <string.h>
#include <wchar.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <windows.devices.geolocation.h>
#include <locationapi.h>
#include "beacon.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "runtimeobject.lib")

typedef struct ApiTable {
    BOOL ready;

    BOOL (WINAPI *AllocateAndInitializeSid)(PSID_IDENTIFIER_AUTHORITY, BYTE, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, PSID *);
    BOOL (WINAPI *CheckTokenMembership)(HANDLE, PSID, PBOOL);
    PVOID (WINAPI *FreeSid)(PSID);
    BOOL (WINAPI *ChangeServiceConfigW)(SC_HANDLE, DWORD, DWORD, DWORD, LPCWSTR, LPCWSTR, LPDWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR);
    BOOL (WINAPI *CloseServiceHandle)(SC_HANDLE);
    SC_HANDLE (WINAPI *OpenSCManagerW)(LPCWSTR, LPCWSTR, DWORD);
    SC_HANDLE (WINAPI *OpenServiceW)(SC_HANDLE, LPCWSTR, DWORD);
    BOOL (WINAPI *QueryServiceConfigW)(SC_HANDLE, LPQUERY_SERVICE_CONFIGW, DWORD, LPDWORD);
    BOOL (WINAPI *QueryServiceStatus)(SC_HANDLE, LPSERVICE_STATUS);
    BOOL (WINAPI *StartServiceW)(SC_HANDLE, DWORD, LPCWSTR *);
    LSTATUS (WINAPI *RegCloseKey)(HKEY);
    LSTATUS (WINAPI *RegCreateKeyExW)(HKEY, LPCWSTR, DWORD, LPWSTR, DWORD, REGSAM, const LPSECURITY_ATTRIBUTES, PHKEY, LPDWORD);
    LSTATUS (WINAPI *RegDeleteTreeW)(HKEY, LPCWSTR);
    LSTATUS (WINAPI *RegDeleteValueW)(HKEY, LPCWSTR);
    LSTATUS (WINAPI *RegOpenKeyExW)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
    LSTATUS (WINAPI *RegQueryValueExW)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
    LSTATUS (WINAPI *RegSetValueExW)(HKEY, LPCWSTR, DWORD, DWORD, const BYTE *, DWORD);

    BOOL (WINAPI *CloseHandle)(HANDLE);
    HANDLE (WINAPI *CreateEventW)(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR);
    DWORD (WINAPI *GetLastError)(void);
    DWORD (WINAPI *GetModuleFileNameW)(HMODULE, LPWSTR, DWORD);
    BOOL (WINAPI *SetConsoleCtrlHandler)(PHANDLER_ROUTINE, BOOL);
    BOOL (WINAPI *SetEvent)(HANDLE);
    VOID (WINAPI *Sleep)(DWORD);
    DWORD (WINAPI *WaitForSingleObject)(HANDLE, DWORD);

    HRESULT (WINAPI *CoCreateInstance)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID *);
    HRESULT (WINAPI *CoInitializeEx)(LPVOID, DWORD);
    void (WINAPI *CoUninitialize)(void);

    HRESULT (WINAPI *RoActivateInstance)(HSTRING, IInspectable **);
    HRESULT (WINAPI *RoInitialize)(RO_INIT_TYPE);
    void (WINAPI *RoUninitialize)(void);
    HRESULT (WINAPI *WindowsCreateString)(PCNZWCH, UINT32, HSTRING *);
    HRESULT (WINAPI *WindowsDeleteString)(HSTRING);
} ApiTable;

static ApiTable g_api;

static char g_output[16384];
static int g_output_pos;
static int g_output_type = CALLBACK_OUTPUT;

static int append_char(char *out, int out_size, int pos, char value)
{
    if (pos < out_size - 1) {
        out[pos] = value;
    }
    return pos + 1;
}

static int append_literal(char *out, int out_size, int pos, const char *value)
{
    while (*value) {
        pos = append_char(out, out_size, pos, *value);
        value++;
    }
    return pos;
}

static int append_ulong(char *out, int out_size, int pos, unsigned long value)
{
    char digits[10];
    int count = 0;

    do {
        digits[count++] = (char)('0' + (value % 10));
        value /= 10;
    } while (value && count < (int)sizeof(digits));

    while (count > 0) {
        pos = append_char(out, out_size, pos, digits[--count]);
    }

    return pos;
}

static int append_long(char *out, int out_size, int pos, long value)
{
    if (value < 0) {
        pos = append_char(out, out_size, pos, '-');
        value = -value;
    }

    return append_ulong(out, out_size, pos, (unsigned long)value);
}

static int append_hex_ulong(char *out, int out_size, int pos, unsigned long value)
{
    int shift;
    unsigned long digit;

    pos = append_literal(out, out_size, pos, "0x");
    for (shift = 28; shift >= 0; shift -= 4) {
        digit = (value >> shift) & 0xf;
        pos = append_char(out, out_size, pos, (char)(digit < 10 ? '0' + digit : 'A' + digit - 10));
    }

    return pos;
}

static void output_reset(void)
{
    g_output_pos = 0;
    g_output_type = CALLBACK_OUTPUT;
    g_output[0] = '\0';
}

static void output_mark_error(void)
{
    g_output_type = CALLBACK_ERROR;
}

static void output_finish_line(void)
{
    g_output_pos = append_char(g_output, sizeof(g_output), g_output_pos, '\n');
    g_output[g_output_pos < (int)sizeof(g_output) ? g_output_pos : (int)sizeof(g_output) - 1] = '\0';
}

static void output_line(const char *line)
{
    g_output_pos = append_literal(g_output, sizeof(g_output), g_output_pos, line);
    output_finish_line();
}

static void output_error_line(const char *line)
{
    output_mark_error();
    output_line(line);
}

static void output_line2(const char *prefix, const char *value)
{
    g_output_pos = append_literal(g_output, sizeof(g_output), g_output_pos, prefix);
    g_output_pos = append_literal(g_output, sizeof(g_output), g_output_pos, value);
    output_finish_line();
}

static void output_error_line2(const char *prefix, const char *value)
{
    output_mark_error();
    output_line2(prefix, value);
}

static void output_ulong_line(const char *prefix, unsigned long value)
{
    g_output_pos = append_literal(g_output, sizeof(g_output), g_output_pos, prefix);
    g_output_pos = append_ulong(g_output, sizeof(g_output), g_output_pos, value);
    output_finish_line();
}

static void output_long_line(const char *prefix, long value)
{
    g_output_pos = append_literal(g_output, sizeof(g_output), g_output_pos, prefix);
    g_output_pos = append_long(g_output, sizeof(g_output), g_output_pos, value);
    output_finish_line();
}

static void output_hresult(const char *what, HRESULT hr)
{
    output_mark_error();
    g_output_pos = append_literal(g_output, sizeof(g_output), g_output_pos, what);
    g_output_pos = append_literal(g_output, sizeof(g_output), g_output_pos, " failed: HRESULT ");
    g_output_pos = append_hex_ulong(g_output, sizeof(g_output), g_output_pos, (unsigned long)hr);
    output_finish_line();
}

static void output_emit_once(void)
{
    if (g_output_pos <= 0) {
        output_line("No output.");
    }

    BeaconPrintf(g_output_type, "%s", g_output);
}

static FARPROC resolve_proc(HMODULE module, const char *name)
{
    FARPROC proc = GetProcAddress(module, name);

    if (!proc) {
        output_error_line2("GetProcAddress failed: ", name);
    }

    return proc;
}

#define RESOLVE_API(module, field)                                                   \
    do {                                                                             \
        g_api.field = (void *)resolve_proc((module), #field);                        \
        if (!g_api.field) {                                                          \
            return 0;                                                                \
        }                                                                            \
    } while (0)

static int resolve_apis(void)
{
    HMODULE advapi32;
    HMODULE kernel32;
    HMODULE ole32;
    HMODULE combase;

    if (g_api.ready) {
        return 1;
    }

    advapi32 = LoadLibraryA("advapi32.dll");
    kernel32 = LoadLibraryA("kernel32.dll");
    ole32 = LoadLibraryA("ole32.dll");
    combase = LoadLibraryA("combase.dll");

    if (!advapi32 || !kernel32 || !ole32 || !combase) {
        output_error_line("LoadLibraryA failed while resolving APIs");
        return 0;
    }

    RESOLVE_API(advapi32, AllocateAndInitializeSid);
    RESOLVE_API(advapi32, CheckTokenMembership);
    RESOLVE_API(advapi32, FreeSid);
    RESOLVE_API(advapi32, ChangeServiceConfigW);
    RESOLVE_API(advapi32, CloseServiceHandle);
    RESOLVE_API(advapi32, OpenSCManagerW);
    RESOLVE_API(advapi32, OpenServiceW);
    RESOLVE_API(advapi32, QueryServiceConfigW);
    RESOLVE_API(advapi32, QueryServiceStatus);
    RESOLVE_API(advapi32, StartServiceW);
    RESOLVE_API(advapi32, RegCloseKey);
    RESOLVE_API(advapi32, RegCreateKeyExW);
    RESOLVE_API(advapi32, RegDeleteTreeW);
    RESOLVE_API(advapi32, RegDeleteValueW);
    RESOLVE_API(advapi32, RegOpenKeyExW);
    RESOLVE_API(advapi32, RegQueryValueExW);
    RESOLVE_API(advapi32, RegSetValueExW);

    RESOLVE_API(kernel32, CloseHandle);
    RESOLVE_API(kernel32, CreateEventW);
    RESOLVE_API(kernel32, GetLastError);
    RESOLVE_API(kernel32, GetModuleFileNameW);
    RESOLVE_API(kernel32, SetConsoleCtrlHandler);
    RESOLVE_API(kernel32, SetEvent);
    RESOLVE_API(kernel32, Sleep);
    RESOLVE_API(kernel32, WaitForSingleObject);

    RESOLVE_API(ole32, CoCreateInstance);
    RESOLVE_API(ole32, CoInitializeEx);
    RESOLVE_API(ole32, CoUninitialize);

    RESOLVE_API(combase, RoActivateInstance);
    RESOLVE_API(combase, RoInitialize);
    RESOLVE_API(combase, RoUninitialize);
    RESOLVE_API(combase, WindowsCreateString);
    RESOLVE_API(combase, WindowsDeleteString);

    g_api.ready = TRUE;
    return 1;
}

static unsigned long pow10_ulong(int precision)
{
    unsigned long value = 1;

    while (precision-- > 0) {
        value *= 10;
    }

    return value;
}

static void format_fixed_double(double value, int precision, char *out, int out_size)
{
    int pos = 0;
    int negative = 0;
    unsigned long scale;
    unsigned long whole;
    unsigned long fraction;
    int digit;

    if (out_size <= 0) {
        return;
    }

    if (value != value) {
        pos = append_literal(out, out_size, pos, "nan");
        out[pos < out_size ? pos : out_size - 1] = '\0';
        return;
    }

    if (value < 0.0) {
        negative = 1;
        value = -value;
    }

    if (value > 2147483647.0) {
        pos = append_literal(out, out_size, pos, "overflow");
        out[pos < out_size ? pos : out_size - 1] = '\0';
        return;
    }

    scale = pow10_ulong(precision);
    whole = (unsigned long)value;
    fraction = (unsigned long)(((value - (double)whole) * (double)scale) + 0.5);

    if (fraction >= scale) {
        whole++;
        fraction -= scale;
    }

    if (negative) {
        pos = append_char(out, out_size, pos, '-');
    }

    pos = append_ulong(out, out_size, pos, whole);

    if (precision > 0) {
        pos = append_char(out, out_size, pos, '.');
        scale /= 10;
        while (scale > 0) {
            digit = (int)(fraction / scale);
            pos = append_char(out, out_size, pos, (char)('0' + digit));
            fraction %= scale;
            scale /= 10;
        }
    }

    out[pos < out_size ? pos : out_size - 1] = '\0';
}

static void print_fixed_value(const char *name, double value, int precision)
{
    char formatted[32];

    format_fixed_double(value, precision, formatted, sizeof(formatted));
    g_output_pos = append_literal(g_output, sizeof(g_output), g_output_pos, name);
    g_output_pos = append_char(g_output, sizeof(g_output), g_output_pos, '=');
    g_output_pos = append_literal(g_output, sizeof(g_output), g_output_pos, formatted);
    output_finish_line();
}

static int is_running_as_admin(void)
{
    BOOL is_admin = FALSE;
    SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
    PSID admin_group = NULL;

    if (g_api.AllocateAndInitializeSid(&nt_auth, 2,
                                        SECURITY_BUILTIN_DOMAIN_RID,
                                        DOMAIN_ALIAS_RID_ADMINS,
                                        0, 0, 0, 0, 0, 0,
                                        &admin_group)) {
        g_api.CheckTokenMembership(NULL, admin_group, &is_admin);
        g_api.FreeSid(admin_group);
    }

    return is_admin ? 1 : 0;
}

#define MAX_REG_OVERRIDES 16
#define MAX_REG_VALUE_BYTES 512

typedef struct RegOverride {
    HKEY root;
    wchar_t path[512];
    wchar_t name[128];
    int key_existed;
    int value_existed;
    DWORD type;
    DWORD data_size;
    BYTE data[MAX_REG_VALUE_BYTES];
    int active;
} RegOverride;

typedef struct RegOverrideSet {
    RegOverride items[MAX_REG_OVERRIDES];
    int count;
} RegOverrideSet;

typedef struct ServiceOverride {
    DWORD start_type;
    int active;
} ServiceOverride;

static RegOverrideSet *g_active_overrides = NULL;
static RegOverrideSet g_overrides;
static ServiceOverride g_lfsvc_override;
static BYTE g_service_config_buffer[8192];

static void save_and_set_reg_value(RegOverrideSet *set, HKEY root, const wchar_t *path,
                                   const wchar_t *name, DWORD type, const BYTE *data,
                                   DWORD data_size)
{
    HKEY key;
    DWORD disposition;
    RegOverride *item;

    if (set->count >= MAX_REG_OVERRIDES) {
        return;
    }

    item = &set->items[set->count++];
    ZeroMemory(item, sizeof(*item));
    item->root = root;
    wcsncpy_s(item->path, sizeof(item->path) / sizeof(item->path[0]), path, _TRUNCATE);
    wcsncpy_s(item->name, sizeof(item->name) / sizeof(item->name[0]), name, _TRUNCATE);

    if (g_api.RegOpenKeyExW(root, path, 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        item->key_existed = 1;
        item->data_size = sizeof(item->data);
        if (g_api.RegQueryValueExW(key, name, NULL, &item->type, item->data, &item->data_size) == ERROR_SUCCESS) {
            item->value_existed = 1;
        } else {
            item->data_size = 0;
        }
        g_api.RegCloseKey(key);
    }

    if (g_api.RegCreateKeyExW(root, path, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, &disposition) == ERROR_SUCCESS) {
        if (g_api.RegSetValueExW(key, name, 0, type, data, data_size) == ERROR_SUCCESS) {
            item->active = 1;
        }
        g_api.RegCloseKey(key);
    }
}

static void save_and_set_reg_string(RegOverrideSet *set, HKEY root, const wchar_t *path,
                                    const wchar_t *name, const wchar_t *value)
{
    save_and_set_reg_value(set, root, path, name, REG_SZ, (const BYTE *)value,
                           (DWORD)((wcslen(value) + 1) * sizeof(wchar_t)));
}

static void save_and_set_reg_dword(RegOverrideSet *set, HKEY root, const wchar_t *path,
                                   const wchar_t *name, DWORD value)
{
    save_and_set_reg_value(set, root, path, name, REG_DWORD, (const BYTE *)&value, sizeof(value));
}

static void restore_reg_overrides(RegOverrideSet *set)
{
    int i;

    for (i = set->count - 1; i >= 0; --i) {
        RegOverride *item = &set->items[i];
        HKEY key;

        if (!item->active) {
            continue;
        }

        if (item->key_existed) {
            if (g_api.RegOpenKeyExW(item->root, item->path, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
                if (item->value_existed) {
                    g_api.RegSetValueExW(key, item->name, 0, item->type, item->data, item->data_size);
                } else {
                    g_api.RegDeleteValueW(key, item->name);
                }
                g_api.RegCloseKey(key);
            }
        } else {
            g_api.RegDeleteTreeW(item->root, item->path);
        }
    }
}

static void restore_location_service_config(void)
{
    SC_HANDLE scm;
    SC_HANDLE svc;

    if (!g_lfsvc_override.active) {
        return;
    }

    scm = g_api.OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) {
        return;
    }

    svc = g_api.OpenServiceW(scm, L"lfsvc", SERVICE_CHANGE_CONFIG);
    if (svc) {
        g_api.ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, g_lfsvc_override.start_type,
                                   SERVICE_NO_CHANGE, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        g_api.CloseServiceHandle(svc);
        g_lfsvc_override.active = 0;
    }

    g_api.CloseServiceHandle(scm);
}

static BOOL WINAPI console_control_handler(DWORD control_type)
{
    (void)control_type;

    restore_location_service_config();

    if (g_active_overrides) {
        restore_reg_overrides(g_active_overrides);
        g_active_overrides = NULL;
    }

    return FALSE;
}

static void make_nonpackaged_consent_path(wchar_t *out, size_t out_count)
{
    wchar_t exe_path[MAX_PATH];
    wchar_t encoded[MAX_PATH];
    DWORD i;

    out[0] = L'\0';
    if (!g_api.GetModuleFileNameW(NULL, exe_path, MAX_PATH)) {
        return;
    }

    for (i = 0; exe_path[i] && i < MAX_PATH - 1; ++i) {
        encoded[i] = (exe_path[i] == L'\\') ? L'#' : exe_path[i];
    }
    encoded[i] = L'\0';

    swprintf_s(out, out_count,
               L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\location\\NonPackaged\\%ls",
               encoded);
}

static void start_location_service(void)
{
    SC_HANDLE scm = g_api.OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    SC_HANDLE svc;
    QUERY_SERVICE_CONFIGW *config = (QUERY_SERVICE_CONFIGW *)g_service_config_buffer;
    DWORD needed = 0;
    int captured_start_type = 0;

    if (!scm) {
        return;
    }

    svc = g_api.OpenServiceW(scm, L"lfsvc", SERVICE_START | SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS);
    if (svc) {
        SERVICE_STATUS status;

        if (!g_lfsvc_override.active &&
            g_api.QueryServiceConfigW(svc, config, sizeof(g_service_config_buffer), &needed)) {
            g_lfsvc_override.start_type = config->dwStartType;
            captured_start_type = 1;
        }

        if (g_api.ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, SERVICE_DEMAND_START,
                                       SERVICE_NO_CHANGE, NULL, NULL, NULL, NULL, NULL, NULL, NULL) &&
            !g_lfsvc_override.active && captured_start_type) {
            g_lfsvc_override.active = 1;
        }

        if (g_api.QueryServiceStatus(svc, &status) && status.dwCurrentState == SERVICE_STOPPED) {
            g_api.StartServiceW(svc, 0, NULL);
        }

        g_api.CloseServiceHandle(svc);
    }

    g_api.CloseServiceHandle(scm);
}

static void best_effort_enable_location(RegOverrideSet *overrides)
{
    wchar_t nonpackaged_path[1024];

    save_and_set_reg_string(overrides, HKEY_CURRENT_USER,
                            L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\location",
                            L"Value", L"Allow");

    make_nonpackaged_consent_path(nonpackaged_path, sizeof(nonpackaged_path) / sizeof(nonpackaged_path[0]));
    if (nonpackaged_path[0]) {
        save_and_set_reg_string(overrides, HKEY_CURRENT_USER, nonpackaged_path, L"Value", L"Allow");
    }

    if (is_running_as_admin()) {
        save_and_set_reg_string(overrides, HKEY_LOCAL_MACHINE,
                                L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\location",
                                L"Value", L"Allow");
        save_and_set_reg_dword(overrides, HKEY_LOCAL_MACHINE,
                               L"SOFTWARE\\Policies\\Microsoft\\Windows\\LocationAndSensors",
                               L"DisableLocation", 0);
        save_and_set_reg_dword(overrides, HKEY_LOCAL_MACHINE,
                               L"SOFTWARE\\Policies\\Microsoft\\Windows\\LocationAndSensors",
                               L"DisableWindowsLocationProvider", 0);
        save_and_set_reg_dword(overrides, HKEY_LOCAL_MACHINE,
                               L"SOFTWARE\\Policies\\Microsoft\\Windows\\AppPrivacy",
                               L"LetAppsAccessLocation", 1);
        save_and_set_reg_dword(overrides, HKEY_LOCAL_MACHINE,
                               L"SYSTEM\\CurrentControlSet\\Services\\lfsvc\\Service\\Configuration",
                               L"Status", 1);
        start_location_service();
    }
}

static __attribute__((noinline, optimize("O0"))) const char *status_name(LOCATION_REPORT_STATUS status)
{
    if (status == REPORT_NOT_SUPPORTED) {
        return "not supported";
    }
    if (status == REPORT_ERROR) {
        return "provider error";
    }
    if (status == REPORT_ACCESS_DENIED) {
        return "access denied";
    }
    if (status == REPORT_INITIALIZING) {
        return "initializing";
    }
    if (status == REPORT_RUNNING) {
        return "running";
    }
    return "unknown";
}

static __attribute__((noinline, optimize("O0"))) const char *winrt_position_status_name(enum __x_ABI_CWindows_CDevices_CGeolocation_CPositionStatus status)
{
    if (status == PositionStatus_Ready) {
        return "ready";
    }
    if (status == PositionStatus_Initializing) {
        return "initializing";
    }
    if (status == PositionStatus_NoData) {
        return "no data";
    }
    if (status == PositionStatus_Disabled) {
        return "disabled";
    }
    if (status == PositionStatus_NotInitialized) {
        return "not initialized";
    }
    if (status == PositionStatus_NotAvailable) {
        return "not available";
    }
    return "unknown";
}

typedef struct GeoPositionCompletedHandler {
    __FIAsyncOperationCompletedHandler_1_Windows__CDevices__CGeolocation__CGeoposition iface;
    LONG refs;
    HANDLE event;
    AsyncStatus status;
} GeoPositionCompletedHandler;

static HRESULT STDMETHODCALLTYPE geo_handler_query_interface(
    __FIAsyncOperationCompletedHandler_1_Windows__CDevices__CGeolocation__CGeoposition *iface,
    REFIID riid,
    void **object)
{
    GeoPositionCompletedHandler *handler = (GeoPositionCompletedHandler *)iface;

    if (!object) {
        return E_POINTER;
    }

    if (IsEqualIID(riid, &IID_IUnknown) ||
        IsEqualIID(riid, &IID_IInspectable) ||
        IsEqualIID(riid, &IID___FIAsyncOperationCompletedHandler_1_Windows__CDevices__CGeolocation__CGeoposition)) {
        *object = iface;
        InterlockedIncrement(&handler->refs);
        return S_OK;
    }

    *object = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE geo_handler_add_ref(
    __FIAsyncOperationCompletedHandler_1_Windows__CDevices__CGeolocation__CGeoposition *iface)
{
    GeoPositionCompletedHandler *handler = (GeoPositionCompletedHandler *)iface;
    return (ULONG)InterlockedIncrement(&handler->refs);
}

static ULONG STDMETHODCALLTYPE geo_handler_release(
    __FIAsyncOperationCompletedHandler_1_Windows__CDevices__CGeolocation__CGeoposition *iface)
{
    GeoPositionCompletedHandler *handler = (GeoPositionCompletedHandler *)iface;
    LONG refs = InterlockedDecrement(&handler->refs);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE geo_handler_invoke(
    __FIAsyncOperationCompletedHandler_1_Windows__CDevices__CGeolocation__CGeoposition *iface,
    __FIAsyncOperation_1_Windows__CDevices__CGeolocation__CGeoposition *async_info,
    AsyncStatus async_status)
{
    GeoPositionCompletedHandler *handler = (GeoPositionCompletedHandler *)iface;

    (void)async_info;
    handler->status = async_status;
    g_api.SetEvent(handler->event);
    return S_OK;
}

static __FIAsyncOperationCompletedHandler_1_Windows__CDevices__CGeolocation__CGeopositionVtbl geo_handler_vtbl = {
    geo_handler_query_interface,
    geo_handler_add_ref,
    geo_handler_release,
    geo_handler_invoke
};

static int try_winrt_location(void)
{
    HRESULT hr;
    HSTRING class_name = NULL;
    IInspectable *inspectable = NULL;
    __x_ABI_CWindows_CDevices_CGeolocation_CIGeolocator *geolocator = NULL;
    __FIAsyncOperation_1_Windows__CDevices__CGeolocation__CGeoposition *operation = NULL;
    __x_ABI_CWindows_CDevices_CGeolocation_CIGeoposition *position = NULL;
    __x_ABI_CWindows_CDevices_CGeolocation_CIGeocoordinate *coordinate = NULL;
    GeoPositionCompletedHandler handler;
    DOUBLE latitude = 0.0;
    DOUBLE longitude = 0.0;
    DOUBLE accuracy = 0.0;
    DWORD wait_result;
    int result = 2;
    int ro_initialized = 0;

    ZeroMemory(&handler, sizeof(handler));
    handler.iface.lpVtbl = &geo_handler_vtbl;
    handler.refs = 1;
    handler.status = Started;
    handler.event = g_api.CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!handler.event) {
        output_mark_error();
        output_ulong_line("CreateEventW failed: ", g_api.GetLastError());
        return 1;
    }

    hr = g_api.RoInitialize(RO_INIT_MULTITHREADED);
    if (SUCCEEDED(hr) || hr == S_FALSE) {
        ro_initialized = 1;
    } else if (hr != RPC_E_CHANGED_MODE) {
        output_hresult("RoInitialize", hr);
        goto cleanup;
    }

    hr = g_api.WindowsCreateString(RuntimeClass_Windows_Devices_Geolocation_Geolocator,
                                   (UINT32)wcslen(RuntimeClass_Windows_Devices_Geolocation_Geolocator),
                                   &class_name);
    if (FAILED(hr)) {
        output_hresult("WindowsCreateString(Geolocator)", hr);
        goto cleanup;
    }

    hr = g_api.RoActivateInstance(class_name, &inspectable);
    if (FAILED(hr)) {
        output_hresult("RoActivateInstance(Geolocator)", hr);
        goto cleanup;
    }

    hr = inspectable->lpVtbl->QueryInterface(inspectable,
                                             &IID___x_ABI_CWindows_CDevices_CGeolocation_CIGeolocator,
                                             (void **)&geolocator);
    if (FAILED(hr)) {
        output_hresult("QueryInterface(IGeolocator)", hr);
        goto cleanup;
    }

    __x_ABI_CWindows_CDevices_CGeolocation_CIGeolocator_put_DesiredAccuracy(
        geolocator, PositionAccuracy_High);
    __x_ABI_CWindows_CDevices_CGeolocation_CIGeolocator_put_ReportInterval(geolocator, 1000);

    hr = __x_ABI_CWindows_CDevices_CGeolocation_CIGeolocator_GetGeopositionAsync(geolocator, &operation);
    if (FAILED(hr)) {
        output_hresult("WinRT GetGeopositionAsync", hr);
        goto cleanup;
    }

    hr = __FIAsyncOperation_1_Windows__CDevices__CGeolocation__CGeoposition_put_Completed(
        operation, &handler.iface);
    if (FAILED(hr)) {
        output_hresult("WinRT put_Completed", hr);
        goto cleanup;
    }

    wait_result = g_api.WaitForSingleObject(handler.event, 30000);
    if (wait_result != WAIT_OBJECT_0) {
        output_error_line("WinRT geolocation timed out.");
        goto cleanup;
    }

    if (handler.status != Completed) {
        output_mark_error();
        output_long_line("WinRT geolocation completed with async status ", (long)handler.status);
        goto cleanup;
    }

    hr = __FIAsyncOperation_1_Windows__CDevices__CGeolocation__CGeoposition_GetResults(operation, &position);
    if (FAILED(hr)) {
        output_hresult("WinRT GetResults", hr);
        goto cleanup;
    }

    hr = __x_ABI_CWindows_CDevices_CGeolocation_CIGeoposition_get_Coordinate(position, &coordinate);
    if (FAILED(hr)) {
        output_hresult("WinRT get_Coordinate", hr);
        goto cleanup;
    }

    hr = __x_ABI_CWindows_CDevices_CGeolocation_CIGeocoordinate_get_Latitude(coordinate, &latitude);
    if (FAILED(hr)) {
        output_hresult("WinRT get_Latitude", hr);
        goto cleanup;
    }

    hr = __x_ABI_CWindows_CDevices_CGeolocation_CIGeocoordinate_get_Longitude(coordinate, &longitude);
    if (FAILED(hr)) {
        output_hresult("WinRT get_Longitude", hr);
        goto cleanup;
    }

    print_fixed_value("latitude", latitude, 8);
    print_fixed_value("longitude", longitude, 8);

    if (SUCCEEDED(__x_ABI_CWindows_CDevices_CGeolocation_CIGeocoordinate_get_Accuracy(coordinate, &accuracy))) {
        print_fixed_value("accuracy_radius_meters", accuracy, 2);
    }

    result = 0;

cleanup:
    if (coordinate) {
        __x_ABI_CWindows_CDevices_CGeolocation_CIGeocoordinate_Release(coordinate);
    }
    if (position) {
        __x_ABI_CWindows_CDevices_CGeolocation_CIGeoposition_Release(position);
    }
    if (operation) {
        __FIAsyncOperation_1_Windows__CDevices__CGeolocation__CGeoposition_Release(operation);
    }
    if (geolocator) {
        __x_ABI_CWindows_CDevices_CGeolocation_CIGeolocator_Release(geolocator);
    }
    if (inspectable) {
        inspectable->lpVtbl->Release(inspectable);
    }
    if (class_name) {
        g_api.WindowsDeleteString(class_name);
    }
    if (ro_initialized) {
        g_api.RoUninitialize();
    }
    g_api.CloseHandle(handler.event);
    return result;
}

void go(char *args, int length)
{
    HRESULT hr;
    ILocation *location = NULL;
    ILocationReport *base_report = NULL;
    ILatLongReport *latlong = NULL;
    RegOverrideSet *overrides = &g_overrides;
    LOCATION_REPORT_STATUS status = REPORT_ERROR;
    double latitude = 0.0;
    double longitude = 0.0;
    double radius = 0.0;
    int i;
    int exit_code = 2;
    int com_initialized = 0;

    (void)args;
    (void)length;

    output_reset();

    if (!resolve_apis()) {
        output_emit_once();
        return;
    }

    ZeroMemory(overrides, sizeof(*overrides));
    ZeroMemory(&g_lfsvc_override, sizeof(g_lfsvc_override));
    g_active_overrides = overrides;
    g_api.SetConsoleCtrlHandler(console_control_handler, TRUE);
    best_effort_enable_location(overrides);

    exit_code = try_winrt_location();
    if (exit_code == 0) {
        goto cleanup;
    }

    output_line("WinRT did not return coordinates; falling back to legacy ILocation API.");

    hr = g_api.CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        output_hresult("CoInitializeEx", hr);
        exit_code = 1;
        goto cleanup;
    }
    com_initialized = 1;

    hr = g_api.CoCreateInstance(&CLSID_Location, NULL, CLSCTX_INPROC_SERVER,
                                &IID_ILocation, (void **)&location);
    if (FAILED(hr)) {
        output_hresult("CoCreateInstance(CLSID_Location)", hr);
        exit_code = 1;
        goto cleanup;
    }

    ILocation_SetDesiredAccuracy(location, &IID_ILatLongReport, LOCATION_DESIRED_ACCURACY_HIGH);
    ILocation_SetReportInterval(location, &IID_ILatLongReport, 1000);

    output_line("Waiting up to 30 seconds for a latitude/longitude report...");

    for (i = 0; i < 30; ++i) {
        hr = ILocation_GetReportStatus(location, &IID_ILatLongReport, &status);
        if (SUCCEEDED(hr)) {
            output_line2("status: ", status_name(status));
        } else {
            output_hresult("ILocation_GetReportStatus", hr);
        }

        if (SUCCEEDED(hr) && status == REPORT_RUNNING) {
            hr = ILocation_GetReport(location, &IID_ILatLongReport, &base_report);
            if (SUCCEEDED(hr) && base_report) {
                hr = ILocationReport_QueryInterface(base_report, &IID_ILatLongReport, (void **)&latlong);
                ILocationReport_Release(base_report);
                base_report = NULL;

                if (SUCCEEDED(hr) && latlong) {
                    if (SUCCEEDED(ILatLongReport_GetLatitude(latlong, &latitude)) &&
                        SUCCEEDED(ILatLongReport_GetLongitude(latlong, &longitude))) {
                        print_fixed_value("latitude", latitude, 8);
                        print_fixed_value("longitude", longitude, 8);

                        if (SUCCEEDED(ILatLongReport_GetErrorRadius(latlong, &radius))) {
                            print_fixed_value("accuracy_radius_meters", radius, 2);
                        }

                        exit_code = 0;
                        goto cleanup;
                    }

                    ILatLongReport_Release(latlong);
                    latlong = NULL;
                }
            }
        }

        g_api.Sleep(1000);
    }

    output_mark_error();
    output_line2("No latitude/longitude report available; last status: ", status_name(status));
    output_line("Make sure Windows Settings > Privacy & security > Location is enabled and a provider is available.");

cleanup:
    if (latlong) {
        ILatLongReport_Release(latlong);
    }
    if (base_report) {
        ILocationReport_Release(base_report);
    }
    if (location) {
        ILocation_Release(location);
    }
    if (com_initialized) {
        g_api.CoUninitialize();
    }
    restore_location_service_config();
    restore_reg_overrides(overrides);
    g_active_overrides = NULL;
    g_api.SetConsoleCtrlHandler(console_control_handler, FALSE);
    if (exit_code != 0) {
        output_mark_error();
        output_long_line("Temporary location registry changes reverted. exit_code=", exit_code);
    }
    output_emit_once();
}
