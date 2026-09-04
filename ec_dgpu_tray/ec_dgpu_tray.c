#define COBJMACROS

#include <windows.h>
#include <shellapi.h>
#include <commctrl.h>
#include <wbemcli.h>
#include <oleauto.h>
#include <stdint.h>
#include <wchar.h>

/* These addresses and values intentionally mirror ec_dgpu_ctrl.py. */
#define EC_DGPU_ON       UINT64_C(3298534883328) /* 0x30000000000 */
#define EC_DGPU_OFF      UINT64_C(3298534883329) /* 0x30000000001 */
#define EC_STATUS        UINT64_C(3298534883330)
#define EC_READY         UINT64_C(85)             /* 0x55 */
#define EC_NOT_READY     UINT64_C(170)            /* 0xAA */

#define POLL_INTERVAL_MS 3000U
#define MAX_POLLS        10U
#define WMI_NEXT_SLICE   5000L
#define WMI_NEXT_LIMIT   120000L

#define WMI_INSTANCE        L"ACPI\\PNP0C14\\1_1"
#define WMI_INSTANCE_PREFIX L"ACPI\\PNP0C14\\1_"
#define WMI_NAMESPACE       L"ROOT\\WMI"
#define WMI_CLASS_NAME      L"AcpiTest_MULong"
#define WMI_METHOD_NAME     L"GetSetULong"

#define WM_TRAYICON       (WM_APP + 1)
#define WM_OPERATION_DONE (WM_APP + 2)
#define WM_AUTO_DISABLE_CHECK_DONE (WM_APP + 3)
#define TIMER_STATUS      1U
#define TIMER_AUTO_DISABLE 2U

#define IDM_STATUS  1001U
#define IDM_ENABLE  1002U
#define IDM_DISABLE 1003U
#define IDM_EXIT    1004U
#define IDM_AUTO_STATUS 1005U

#define ID_FORCE_CONTINUE 2001
#define ID_FORCE_RETRY    2002
#define ID_FORCE_CANCEL   2003

typedef enum EC_STATUS_KIND {
    EC_STATUS_UNKNOWN = 0,
    EC_STATUS_READY,
    EC_STATUS_NOT_READY,
    EC_STATUS_OTHER
} EC_STATUS_KIND;

typedef enum NVHAD_STATE {
    NVHAD_ERROR = -1,
    NVHAD_ABSENT = 0,
    NVHAD_READY = 1,
    NVHAD_NOT_READY = 2
} NVHAD_STATE;

typedef enum FORCE_ACTION {
    FORCE_ACTION_CANCEL = 0,
    FORCE_ACTION_RETRY,
    FORCE_ACTION_CONTINUE
} FORCE_ACTION;

typedef struct WMI_CONTEXT {
    IWbemLocator *locator;
    IWbemServices *services;
} WMI_CONTEXT;

typedef struct OPERATION_REQUEST {
    HWND hwnd;
    BOOL enable;
    BOOL force;
} OPERATION_REQUEST;

typedef struct AUTO_DISABLE_REQUEST {
    HWND hwnd;
} AUTO_DISABLE_REQUEST;

static HWND g_window;
static HICON g_icon;
static HANDLE g_mutex;
static HANDLE g_operation_thread;
static HANDLE g_auto_disable_thread;
static volatile LONG g_operation_busy;
static volatile LONG g_auto_disable_check_busy;
static BOOL g_auto_disable_active;
static unsigned int g_auto_disable_attempt;
static EC_STATUS_KIND g_status_kind = EC_STATUS_UNKNOWN;
static uint64_t g_status_value;
static BOOL g_status_has_value;
static HRESULT g_last_ec_error = S_OK;
static UINT g_taskbar_created;

static void debug_hresult(const wchar_t *operation, HRESULT hr)
{
    wchar_t message[256];
    _snwprintf(message, ARRAYSIZE(message) - 1,
               L"AiStone dGPU tray: %ls failed (0x%08lX)\n",
               operation, (unsigned long)hr);
    message[ARRAYSIZE(message) - 1] = L'\0';
    OutputDebugStringW(message);
}

static void debug_text(const wchar_t *text)
{
    OutputDebugStringW(text);
    OutputDebugStringW(L"\n");
}

static BOOL variant_to_u64(const VARIANT *value, uint64_t *result)
{
    VARTYPE type;

    if (value == NULL || result == NULL) return FALSE;
    type = (VARTYPE)(V_VT(value) & VT_TYPEMASK);
    switch (type) {
    case VT_UI1: *result = (uint64_t)V_UI1(value); return TRUE;
    case VT_UI2: *result = (uint64_t)V_UI2(value); return TRUE;
    case VT_UI4: *result = (uint64_t)V_UI4(value); return TRUE;
    case VT_UI8: *result = (uint64_t)V_UI8(value); return TRUE;
    case VT_I1: if (V_I1(value) < 0) return FALSE; *result = (uint64_t)V_I1(value); return TRUE;
    case VT_I2: if (V_I2(value) < 0) return FALSE; *result = (uint64_t)V_I2(value); return TRUE;
    case VT_I4: if (V_I4(value) < 0) return FALSE; *result = (uint64_t)V_I4(value); return TRUE;
    case VT_I8: if (V_I8(value) < 0) return FALSE; *result = (uint64_t)V_I8(value); return TRUE;
    default: return FALSE;
    }
}

static void wmi_release(WMI_CONTEXT *context)
{
    if (context == NULL) return;
    if (context->services != NULL) {
        IWbemServices_Release(context->services);
        context->services = NULL;
    }
    if (context->locator != NULL) {
        IWbemLocator_Release(context->locator);
        context->locator = NULL;
    }
}

static HRESULT wmi_open(WMI_CONTEXT *context, LPCWSTR namespace_name)
{
    HRESULT hr;
    BSTR namespace_bstr = NULL;

    if (context == NULL || namespace_name == NULL) return E_INVALIDARG;
    ZeroMemory(context, sizeof(*context));

    hr = CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IWbemLocator, (void **)&context->locator);
    if (FAILED(hr)) {
        debug_hresult(L"CoCreateInstance(CLSID_WbemLocator)", hr);
        return hr;
    }
    namespace_bstr = SysAllocString(namespace_name);
    if (namespace_bstr == NULL) {
        wmi_release(context);
        return E_OUTOFMEMORY;
    }
    hr = IWbemLocator_ConnectServer(context->locator, namespace_bstr,
                                    NULL, NULL, NULL, 0, NULL, NULL,
                                    &context->services);
    SysFreeString(namespace_bstr);
    if (FAILED(hr)) {
        debug_hresult(L"IWbemLocator::ConnectServer", hr);
        wmi_release(context);
        return hr;
    }
    hr = CoSetProxyBlanket((IUnknown *)context->services,
                           RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL,
                           RPC_C_AUTHN_LEVEL_CALL,
                           RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
    if (FAILED(hr)) {
        debug_hresult(L"CoSetProxyBlanket", hr);
        wmi_release(context);
        return hr;
    }
    return S_OK;
}

static HRESULT wmi_next(IEnumWbemClassObject *enumerator,
                        IWbemClassObject **object, ULONG *returned)
{
    LONG waited = 0;
    HRESULT hr;

    if (enumerator == NULL || object == NULL || returned == NULL) {
        return E_INVALIDARG;
    }
    *object = NULL;
    *returned = 0;
    for (;;) {
        hr = IEnumWbemClassObject_Next(enumerator, WMI_NEXT_SLICE, 1,
                                       object, returned);
        if (hr != WBEM_S_TIMEDOUT || *returned != 0) return hr;
        if (waited >= WMI_NEXT_LIMIT - WMI_NEXT_SLICE) return hr;
        waited += WMI_NEXT_SLICE;
    }
}

static HRESULT get_bstr_property(IWbemClassObject *object,
                                 LPCWSTR property_name, BSTR *value)
{
    HRESULT hr;
    VARIANT property;

    if (object == NULL || property_name == NULL || value == NULL) {
        return E_INVALIDARG;
    }
    *value = NULL;
    VariantInit(&property);
    hr = IWbemClassObject_Get(object, property_name, 0, &property, NULL, NULL);
    if (SUCCEEDED(hr) && V_VT(&property) == VT_BSTR && property.bstrVal != NULL) {
        *value = SysAllocString(property.bstrVal);
        if (*value == NULL) hr = E_OUTOFMEMORY;
    } else if (SUCCEEDED(hr)) {
        hr = (HRESULT)WBEM_E_TYPE_MISMATCH;
    }
    VariantClear(&property);
    return hr;
}

static HRESULT wmi_find_instance(WMI_CONTEXT *context, BSTR *instance_path)
{
    HRESULT hr = E_FAIL;
    BSTR language = NULL;
    BSTR query = NULL;
    IEnumWbemClassObject *enumerator = NULL;
    BSTR exact_path = NULL;
    BSTR prefix_path = NULL;
    const size_t prefix_length = wcslen(WMI_INSTANCE_PREFIX);

    if (context == NULL || context->services == NULL || instance_path == NULL) {
        return E_INVALIDARG;
    }
    *instance_path = NULL;
    language = SysAllocString(L"WQL");
    query = SysAllocString(L"SELECT * FROM AcpiTest_MULong");
    if (language == NULL || query == NULL) {
        hr = E_OUTOFMEMORY;
        goto cleanup;
    }
    hr = IWbemServices_ExecQuery(context->services, language, query,
                                 WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY |
                                     WBEM_FLAG_ENSURE_LOCATABLE,
                                 NULL, &enumerator);
    if (FAILED(hr)) {
        debug_hresult(L"IWbemServices::ExecQuery(AcpiTest_MULong)", hr);
        goto cleanup;
    }

    for (;;) {
        IWbemClassObject *object = NULL;
        ULONG returned = 0;
        BSTR instance_name = NULL;
        HRESULT next_hr = wmi_next(enumerator, &object, &returned);
        if (next_hr == WBEM_S_FALSE || returned == 0) {
            if (object != NULL) IWbemClassObject_Release(object);
            break;
        }
        if (FAILED(next_hr)) {
            debug_hresult(L"IEnumWbemClassObject::Next", next_hr);
            if (object != NULL) IWbemClassObject_Release(object);
            hr = next_hr;
            goto cleanup;
        }

        hr = get_bstr_property(object, L"InstanceName", &instance_name);
        if (SUCCEEDED(hr) && instance_name != NULL) {
            BOOL exact = (_wcsicmp(instance_name, WMI_INSTANCE) == 0);
            BOOL prefix = (wcslen(instance_name) >= prefix_length &&
                           _wcsnicmp(instance_name, WMI_INSTANCE_PREFIX,
                                     prefix_length) == 0);
            if (exact || (prefix && prefix_path == NULL)) {
                BSTR object_path = NULL;
                HRESULT path_hr = get_bstr_property(object, L"__PATH", &object_path);
                if (FAILED(path_hr)) {
                    /* Some providers expose only the relative system path. */
                    path_hr = get_bstr_property(object, L"__RELPATH", &object_path);
                }
                if (SUCCEEDED(path_hr) && object_path != NULL) {
                    if (exact) {
                        if (exact_path != NULL) SysFreeString(exact_path);
                        exact_path = object_path;
                    } else if (prefix_path == NULL) {
                        prefix_path = object_path;
                    } else {
                        SysFreeString(object_path);
                    }
                } else {
                    debug_hresult(L"IWbemClassObject::Get(__PATH)", path_hr);
                }
                if (exact_path != NULL) {
                    SysFreeString(instance_name);
                    IWbemClassObject_Release(object);
                    break;
                }
            }
        }
        if (instance_name != NULL) SysFreeString(instance_name);
        IWbemClassObject_Release(object);
    }

    if (exact_path != NULL) {
        *instance_path = exact_path;
        exact_path = NULL;
        hr = S_OK;
    } else if (prefix_path != NULL) {
        *instance_path = prefix_path;
        prefix_path = NULL;
        hr = S_OK;
    } else {
        hr = (HRESULT)WBEM_E_NOT_FOUND;
    }

cleanup:
    if (enumerator != NULL) IEnumWbemClassObject_Release(enumerator);
    if (language != NULL) SysFreeString(language);
    if (query != NULL) SysFreeString(query);
    if (exact_path != NULL) SysFreeString(exact_path);
    if (prefix_path != NULL) SysFreeString(prefix_path);
    return hr;
}

static HRESULT put_u64_data(IWbemClassObject *input_object,
                            IWbemClassObject *input_signature,
                            uint64_t data)
{
    HRESULT hr;
    VARIANT value;
    BSTR decimal = NULL;
    wchar_t decimal_text[32];

    if (input_object == NULL) return E_INVALIDARG;

    (void)input_signature;
    /* WMI Automation exposes uint64 method arguments as decimal strings. */
    _snwprintf(decimal_text, ARRAYSIZE(decimal_text) - 1,
               L"%llu", (unsigned long long)data);
    decimal_text[ARRAYSIZE(decimal_text) - 1] = L'\0';
    decimal = SysAllocString(decimal_text);
    if (decimal == NULL) return E_OUTOFMEMORY;

    VariantInit(&value);
    V_VT(&value) = VT_BSTR;
    V_BSTR(&value) = decimal;
    hr = IWbemClassObject_Put(input_object, L"Data", 0, &value, 0);
    VariantClear(&value);
    return hr;
}

static HRESULT ec_call(uint64_t data, BOOL read_result, uint64_t *result)
{
    HRESULT hr = E_FAIL;
    HRESULT com_hr;
    BOOL need_uninitialize = FALSE;
    WMI_CONTEXT context;
    BSTR instance_path = NULL;
    BSTR class_name = NULL;
    BSTR method_name = NULL;
    IWbemClassObject *class_object = NULL;
    IWbemClassObject *input_signature = NULL;
    IWbemClassObject *output_signature = NULL;
    IWbemClassObject *input_object = NULL;
    IWbemClassObject *output_object = NULL;

    /* Keep EC access in native COM/WMI; the tray process must not shell out. */
    ZeroMemory(&context, sizeof(context));
    if (result != NULL) *result = 0;
    com_hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(com_hr)) {
        debug_hresult(L"CoInitializeEx", com_hr);
        return com_hr;
    }
    need_uninitialize = TRUE;

    hr = CoInitializeSecurity(NULL, -1, NULL, NULL,
                              RPC_C_AUTHN_LEVEL_DEFAULT,
                              RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE, NULL);
    if (FAILED(hr) && hr != RPC_E_TOO_LATE) {
        debug_hresult(L"CoInitializeSecurity", hr);
        goto cleanup;
    }
    hr = wmi_open(&context, WMI_NAMESPACE);
    if (FAILED(hr)) goto cleanup;
    hr = wmi_find_instance(&context, &instance_path);
    if (FAILED(hr)) goto cleanup;

    class_name = SysAllocString(WMI_CLASS_NAME);
    method_name = SysAllocString(WMI_METHOD_NAME);
    if (class_name == NULL || method_name == NULL) {
        hr = E_OUTOFMEMORY;
        goto cleanup;
    }
    hr = IWbemServices_GetObject(context.services, class_name, 0, NULL,
                                 &class_object, NULL);
    if (FAILED(hr)) {
        debug_hresult(L"IWbemServices::GetObject(AcpiTest_MULong)", hr);
        goto cleanup;
    }
    hr = IWbemClassObject_GetMethod(class_object, method_name, 0,
                                    &input_signature, &output_signature);
    if (FAILED(hr)) {
        debug_hresult(L"IWbemClassObject::GetMethod(GetSetULong)", hr);
        goto cleanup;
    }
    if (input_signature == NULL) {
        hr = (HRESULT)WBEM_E_INVALID_METHOD_PARAMETERS;
        goto cleanup;
    }
    hr = IWbemClassObject_SpawnInstance(input_signature, 0, &input_object);
    if (FAILED(hr)) {
        debug_hresult(L"IWbemClassObject::SpawnInstance", hr);
        goto cleanup;
    }
    hr = put_u64_data(input_object, input_signature, data);
    if (FAILED(hr)) {
        debug_hresult(L"IWbemClassObject::Put(Data)", hr);
        goto cleanup;
    }
    hr = IWbemServices_ExecMethod(context.services, instance_path, method_name,
                                  0, NULL, input_object, &output_object, NULL);
    if (FAILED(hr)) {
        debug_hresult(L"IWbemServices::ExecMethod(GetSetULong)", hr);
        goto cleanup;
    }
    if (read_result) {
        VARIANT return_value;
        VariantInit(&return_value);
        if (output_object == NULL) {
            hr = (HRESULT)WBEM_E_FAILED;
        } else {
            hr = IWbemClassObject_Get(output_object, L"Return", 0,
                                      &return_value, NULL, NULL);
            if (SUCCEEDED(hr) && !variant_to_u64(&return_value, result)) {
                hr = (HRESULT)WBEM_E_TYPE_MISMATCH;
            }
        }
        VariantClear(&return_value);
        if (FAILED(hr)) debug_hresult(L"IWbemClassObject::Get(Return)", hr);
    }

cleanup:
    if (output_object != NULL) IWbemClassObject_Release(output_object);
    if (input_object != NULL) IWbemClassObject_Release(input_object);
    if (output_signature != NULL) IWbemClassObject_Release(output_signature);
    if (input_signature != NULL) IWbemClassObject_Release(input_signature);
    if (class_object != NULL) IWbemClassObject_Release(class_object);
    if (class_name != NULL) SysFreeString(class_name);
    if (method_name != NULL) SysFreeString(method_name);
    if (instance_path != NULL) SysFreeString(instance_path);
    wmi_release(&context);
    if (need_uninitialize) CoUninitialize();
    return hr;
}

static BOOL ec_read_value(uint64_t address, uint64_t *value)
{
    HRESULT hr = ec_call(address, TRUE, value);
    if (FAILED(hr)) g_last_ec_error = hr;
    return SUCCEEDED(hr);
}

static BOOL ec_write_value(uint64_t value)
{
    HRESULT hr = ec_call(value, FALSE, NULL);
    if (FAILED(hr)) g_last_ec_error = hr;
    return SUCCEEDED(hr);
}

static NVHAD_STATE check_nvhad(void)
{
    HRESULT hr = E_FAIL;
    HRESULT com_hr;
    BOOL need_uninitialize = FALSE;
    WMI_CONTEXT context;
    BSTR language = NULL;
    BSTR query = NULL;
    IEnumWbemClassObject *enumerator = NULL;
    BOOL found = FALSE;
    BOOL ready = FALSE;

    ZeroMemory(&context, sizeof(context));
    com_hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(com_hr)) return NVHAD_ERROR;
    need_uninitialize = TRUE;
    hr = CoInitializeSecurity(NULL, -1, NULL, NULL,
                              RPC_C_AUTHN_LEVEL_DEFAULT,
                              RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE, NULL);
    if (FAILED(hr) && hr != RPC_E_TOO_LATE) goto cleanup;
    hr = wmi_open(&context, L"ROOT\\CIMV2");
    if (FAILED(hr)) goto cleanup;
    language = SysAllocString(L"WQL");
    query = SysAllocString(L"SELECT StatusInfo FROM Win32_SoundDevice WHERE Name = 'NVIDIA High Definition Audio'");
    if (language == NULL || query == NULL) {
        hr = E_OUTOFMEMORY;
        goto cleanup;
    }
    hr = IWbemServices_ExecQuery(context.services, language, query,
                                 WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                 NULL, &enumerator);
    if (FAILED(hr)) goto cleanup;
    for (;;) {
        IWbemClassObject *object = NULL;
        ULONG returned = 0;
        HRESULT next_hr = wmi_next(enumerator, &object, &returned);
        if (next_hr == WBEM_S_FALSE || returned == 0) {
            if (object != NULL) IWbemClassObject_Release(object);
            break;
        }
        if (FAILED(next_hr)) {
            if (object != NULL) IWbemClassObject_Release(object);
            hr = next_hr;
            goto cleanup;
        }
        found = TRUE;
        {
            VARIANT status;
            uint64_t status_value = 0;
            VariantInit(&status);
            if (SUCCEEDED(IWbemClassObject_Get(object, L"StatusInfo", 0,
                                               &status, NULL, NULL)) &&
                variant_to_u64(&status, &status_value) && status_value == 3) {
                ready = TRUE;
            }
            VariantClear(&status);
        }
        IWbemClassObject_Release(object);
    }
    hr = S_OK;

cleanup:
    if (enumerator != NULL) IEnumWbemClassObject_Release(enumerator);
    if (language != NULL) SysFreeString(language);
    if (query != NULL) SysFreeString(query);
    wmi_release(&context);
    if (need_uninitialize) CoUninitialize();
    if (FAILED(hr)) return NVHAD_ERROR;
    if (!found) return NVHAD_ABSENT;
    return ready ? NVHAD_READY : NVHAD_NOT_READY;
}

static EC_STATUS_KIND classify_status(uint64_t value)
{
    if (value == EC_READY) return EC_STATUS_READY;
    if (value == EC_NOT_READY) return EC_STATUS_NOT_READY;
    return EC_STATUS_OTHER;
}

static void refresh_status(void)
{
    uint64_t value = 0;
    if (ec_read_value(EC_STATUS, &value)) {
        g_status_value = value;
        g_status_has_value = TRUE;
        g_status_kind = classify_status(value);
        g_last_ec_error = S_OK;
    } else {
        g_status_value = 0;
        g_status_has_value = FALSE;
        g_status_kind = EC_STATUS_UNKNOWN;
    }
}

static BOOL is_admin(void)
{
    HANDLE token = NULL;
    TOKEN_ELEVATION elevation;
    DWORD size = 0;
    BOOL elevated = FALSE;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return FALSE;
    if (GetTokenInformation(token, TokenElevation, &elevation,
                            sizeof(elevation), &size)) {
        elevated = elevation.TokenIsElevated != 0;
    }
    CloseHandle(token);
    return elevated;
}

static void status_text(wchar_t *buffer, size_t capacity)
{
    if (buffer == NULL || capacity == 0) return;
    if (InterlockedCompareExchange(&g_operation_busy, 0, 0) != 0) {
        lstrcpynW(buffer, L"EC状态：操作中...", (int)capacity);
        return;
    }
    switch (g_status_kind) {
    case EC_STATUS_READY:
        lstrcpynW(buffer, L"EC状态：可切换 (0x55)", (int)capacity);
        break;
    case EC_STATUS_NOT_READY:
        lstrcpynW(buffer, L"EC状态：不可切换 (0xAA)", (int)capacity);
        break;
    case EC_STATUS_OTHER:
        _snwprintf(buffer, capacity - 1, L"EC状态：未知 (0x%llX)",
                   (unsigned long long)g_status_value);
        buffer[capacity - 1] = L'\0';
        break;
    default:
        if (g_last_ec_error != S_OK) {
            _snwprintf(buffer, capacity - 1, L"EC状态：读取失败 (0x%08lX)",
                       (unsigned long)g_last_ec_error);
            buffer[capacity - 1] = L'\0';
        } else {
            lstrcpynW(buffer, L"EC状态：读取失败", (int)capacity);
        }
        break;
    }
}

static BOOL add_tray_icon(HWND hwnd)
{
    NOTIFYICONDATAW data;
    ZeroMemory(&data, sizeof(data));
    data.cbSize = sizeof(data);
    data.hWnd = hwnd;
    data.uID = 1;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    data.uCallbackMessage = WM_TRAYICON;
    data.hIcon = g_icon;
    lstrcpynW(data.szTip, L"AiStone dGPU 控制", ARRAYSIZE(data.szTip));
    if (!Shell_NotifyIconW(NIM_ADD, &data)) {
        debug_text(L"Shell_NotifyIcon(NIM_ADD) failed");
        return FALSE;
    }
    data.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &data);
    return TRUE;
}

static void remove_tray_icon(HWND hwnd)
{
    NOTIFYICONDATAW data;
    ZeroMemory(&data, sizeof(data));
    data.cbSize = sizeof(data);
    data.hWnd = hwnd;
    data.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &data);
}

static void auto_disable_progress_text(wchar_t *buffer, size_t capacity)
{
    if (buffer == NULL || capacity == 0) return;
    if (InterlockedCompareExchange(&g_auto_disable_check_busy, 0, 0) != 0) {
        _snwprintf(buffer, capacity - 1,
                   L"自动禁用流程：正在检测（%u/%u）",
                   g_auto_disable_attempt, MAX_POLLS);
    } else if (g_auto_disable_attempt == 0) {
        lstrcpynW(buffer, L"自动禁用流程：等待首次检测（0/10）", (int)capacity);
    } else {
        _snwprintf(buffer, capacity - 1,
                   L"自动禁用流程：等待下一次检测（%u/%u）",
                   g_auto_disable_attempt, MAX_POLLS);
    }
    buffer[capacity - 1] = L'\0';
}

static void finish_auto_disable(HWND hwnd)
{
    KillTimer(hwnd, TIMER_AUTO_DISABLE);
    g_auto_disable_active = FALSE;
}

static DWORD WINAPI auto_disable_check_thread_proc(LPVOID parameter)
{
    AUTO_DISABLE_REQUEST *request = (AUTO_DISABLE_REQUEST *)parameter;
    BOOL stop = FALSE;
    NVHAD_STATE nvhad = check_nvhad();

    /* ABSENT means the dGPU was already powered off (or is not present). */
    if (nvhad == NVHAD_ABSENT) {
        stop = TRUE;
    } else if (nvhad == NVHAD_READY) {
        uint64_t status = 0;
        if (ec_read_value(EC_STATUS, &status) && status == EC_READY) {
            (void)ec_write_value(EC_DGPU_OFF);
            stop = TRUE;
        }
    }

    if (request->hwnd != NULL) {
        PostMessageW(request->hwnd, WM_AUTO_DISABLE_CHECK_DONE,
                     stop ? 1 : 0, 0);
    }
    HeapFree(GetProcessHeap(), 0, request);
    return 0;
}

static void start_auto_disable_check(HWND hwnd)
{
    AUTO_DISABLE_REQUEST *request;

    if (!g_auto_disable_active ||
        InterlockedCompareExchange(&g_auto_disable_check_busy, 1, 0) != 0) {
        return;
    }
    if (g_auto_disable_attempt >= MAX_POLLS) {
        InterlockedExchange(&g_auto_disable_check_busy, 0);
        finish_auto_disable(hwnd);
        return;
    }

    request = (AUTO_DISABLE_REQUEST *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                                sizeof(*request));
    if (request == NULL) {
        InterlockedExchange(&g_auto_disable_check_busy, 0);
        return;
    }
    request->hwnd = hwnd;
    ++g_auto_disable_attempt;
    g_auto_disable_thread = CreateThread(NULL, 0,
                                         auto_disable_check_thread_proc,
                                         request, 0, NULL);
    if (g_auto_disable_thread == NULL) {
        HeapFree(GetProcessHeap(), 0, request);
        InterlockedExchange(&g_auto_disable_check_busy, 0);
        if (g_auto_disable_attempt >= MAX_POLLS) finish_auto_disable(hwnd);
    }
}

static void maybe_start_auto_disable_on_launch(HWND hwnd)
{
    NVHAD_STATE nvhad = check_nvhad();

    if (nvhad == NVHAD_ABSENT) {
        /* Explicit no-op when dGPU was already disabled before the timer. */
        return;
    }
    g_auto_disable_attempt = 0;
    g_auto_disable_active = TRUE;
    if (SetTimer(hwnd, TIMER_AUTO_DISABLE, POLL_INTERVAL_MS, NULL) == 0) {
        g_auto_disable_active = FALSE;
    }
}

static void show_context_menu(HWND hwnd)
{
    HMENU menu;
    POINT point;
    WCHAR text[128];
    UINT command_flags;
    BOOL busy = InterlockedCompareExchange(&g_operation_busy, 0, 0) != 0;

    refresh_status();
    menu = CreatePopupMenu();
    if (menu == NULL) return;
    status_text(text, ARRAYSIZE(text));
    AppendMenuW(menu, MF_STRING | MF_GRAYED, IDM_STATUS, text);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    command_flags = MF_STRING | (busy ? MF_GRAYED : 0);
    if (g_auto_disable_active) {
        WCHAR auto_text[128];
        auto_disable_progress_text(auto_text, ARRAYSIZE(auto_text));
        AppendMenuW(menu, MF_STRING | MF_GRAYED, IDM_AUTO_STATUS, auto_text);
    } else {
        AppendMenuW(menu, command_flags, IDM_ENABLE, L"启用独显");
        AppendMenuW(menu, command_flags, IDM_DISABLE, L"禁用独显");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, command_flags, IDM_EXIT, L"退出");
    GetCursorPos(&point);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN,
                   point.x, point.y, 0, hwnd, NULL);
    {
        NOTIFYICONDATAW data;
        ZeroMemory(&data, sizeof(data));
        data.cbSize = sizeof(data);
        data.hWnd = hwnd;
        data.uID = 1;
        Shell_NotifyIconW(NIM_SETFOCUS, &data);
    }
    DestroyMenu(menu);
}

static UINT tray_event_from_lparam(LPARAM lparam)
{
    UINT packed = (UINT)LOWORD(lparam);
    if (packed == WM_RBUTTONUP || packed == WM_CONTEXTMENU) return packed;
    if ((UINT)lparam == WM_RBUTTONUP || (UINT)lparam == WM_CONTEXTMENU) {
        return (UINT)lparam;
    }
    return packed;
}

static BOOL has_command_line_switch(LPCWSTR switch_name)
{
    int argc = 0;
    int index;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    BOOL found = FALSE;

    if (argv == NULL) return FALSE;
    for (index = 1; index < argc; ++index) {
        if (_wcsicmp(argv[index], switch_name) == 0) {
            found = TRUE;
            break;
        }
    }
    LocalFree(argv);
    return found;
}

static FORCE_ACTION ask_force(HWND hwnd, BOOL enable)
{
    const wchar_t *operation = enable ? L"强制启用独显" : L"强制禁用独显";
    const wchar_t *content;
    TASKDIALOG_BUTTON buttons[3];
    TASKDIALOGCONFIG config;
    int selected = ID_FORCE_CANCEL;
    HRESULT hr;

    if (g_status_kind == EC_STATUS_UNKNOWN) {
        content = L"无法读取 EC 状态，无法确认当前是否可切换。";
    } else {
        content = L"EC 当前不可切换（状态不是 0x55）。";
    }

    ZeroMemory(buttons, sizeof(buttons));
    buttons[0].nButtonID = ID_FORCE_CONTINUE;
    buttons[0].pszButtonText = operation;
    buttons[1].nButtonID = ID_FORCE_RETRY;
    buttons[1].pszButtonText = L"重试";
    buttons[2].nButtonID = ID_FORCE_CANCEL;
    buttons[2].pszButtonText = L"取消";

    ZeroMemory(&config, sizeof(config));
    config.cbSize = sizeof(config);
    config.hwndParent = hwnd;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    config.pszWindowTitle = L"AiStone dGPU 控制";
    config.pszMainIcon = TD_WARNING_ICON;
    config.pszMainInstruction = L"EC 条件不满足";
    config.pszContent = content;
    config.cButtons = ARRAYSIZE(buttons);
    config.pButtons = buttons;
    config.nDefaultButton = ID_FORCE_RETRY;
    hr = TaskDialogIndirect(&config, &selected, NULL, NULL);
    if (SUCCEEDED(hr)) {
        if (selected == ID_FORCE_CONTINUE) return FORCE_ACTION_CONTINUE;
        if (selected == ID_FORCE_RETRY) return FORCE_ACTION_RETRY;
        return FORCE_ACTION_CANCEL;
    }

    /* Older/common-control configurations still get the same retry path. */
    selected = MessageBoxW(hwnd,
                            L"EC 条件不满足。请选择“重试”重新检查，或“继续”强制执行。",
                            L"AiStone dGPU 控制",
                            MB_CANCELTRYCONTINUE | MB_ICONWARNING | MB_DEFBUTTON2);
    if (selected == IDTRYAGAIN) return FORCE_ACTION_RETRY;
    if (selected == IDCONTINUE) return FORCE_ACTION_CONTINUE;
    return FORCE_ACTION_CANCEL;
}

static DWORD WINAPI operation_thread_proc(LPVOID parameter)
{
    OPERATION_REQUEST *request = (OPERATION_REQUEST *)parameter;
    BOOL success = FALSE;
    uint64_t target = request->enable ? EC_DGPU_ON : EC_DGPU_OFF;

    if (request->force) {
        success = ec_write_value(target);
    } else {
        NVHAD_STATE nvhad;
        unsigned int poll;
        if (!request->enable) {
            nvhad = check_nvhad();
            /* Preserve ec_dgpu_ctrl.py's dGPU-off safety check. */
            if (nvhad == NVHAD_ERROR || nvhad == NVHAD_NOT_READY) goto done;
        }
        for (poll = 0; poll < MAX_POLLS; ++poll) {
            uint64_t status = 0;
            if (!ec_read_value(EC_STATUS, &status)) goto done;
            if (status == EC_READY) {
                success = ec_write_value(target);
                goto done;
            }
            if (poll + 1 < MAX_POLLS) Sleep(POLL_INTERVAL_MS);
        }
    }

done:
    (void)success; /* Completion is intentionally silent. */
    if (request->hwnd != NULL) PostMessageW(request->hwnd, WM_OPERATION_DONE, 0, 0);
    HeapFree(GetProcessHeap(), 0, request);
    return 0;
}

static void begin_operation(HWND hwnd, BOOL enable)
{
    OPERATION_REQUEST *request;
    EC_STATUS_KIND status;
    FORCE_ACTION action;

    if (InterlockedCompareExchange(&g_operation_busy, 1, 0) != 0) return;

    for (;;) {
        refresh_status();
        status = g_status_kind;
        if (status == EC_STATUS_READY) break;
        action = ask_force(hwnd, enable);
        if (action == FORCE_ACTION_RETRY) continue;
        if (action != FORCE_ACTION_CONTINUE) {
            InterlockedExchange(&g_operation_busy, 0);
            return;
        }
        break;
    }

    request = (OPERATION_REQUEST *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                             sizeof(*request));
    if (request == NULL) {
        InterlockedExchange(&g_operation_busy, 0);
        return;
    }
    request->hwnd = hwnd;
    request->enable = enable;
    request->force = (status != EC_STATUS_READY);
    g_operation_thread = CreateThread(NULL, 0, operation_thread_proc,
                                      request, 0, NULL);
    if (g_operation_thread == NULL) {
        HeapFree(GetProcessHeap(), 0, request);
        InterlockedExchange(&g_operation_busy, 0);
    }
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message,
                                    WPARAM wparam, LPARAM lparam)
{
    if (g_taskbar_created != 0 && message == g_taskbar_created) {
        add_tray_icon(hwnd);
        return 0;
    }
    switch (message) {
    case WM_TIMER:
        if (wparam == TIMER_STATUS &&
            InterlockedCompareExchange(&g_operation_busy, 0, 0) == 0 &&
            !g_auto_disable_active) {
            refresh_status();
        } else if (wparam == TIMER_AUTO_DISABLE) {
            start_auto_disable_check(hwnd);
        }
        return 0;
    case WM_TRAYICON: {
        UINT tray_event = tray_event_from_lparam(lparam);
        /* Handle one mouse notification only; handling WM_CONTEXTMENU too
           causes the same right-click menu to be opened a second time. */
        if (tray_event == WM_RBUTTONUP) {
            show_context_menu(hwnd);
        }
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wparam)) {
        case IDM_ENABLE:
            begin_operation(hwnd, TRUE);
            return 0;
        case IDM_DISABLE:
            begin_operation(hwnd, FALSE);
            return 0;
        case IDM_EXIT:
            DestroyWindow(hwnd);
            return 0;
        default:
            break;
        }
        break;
    case WM_OPERATION_DONE:
        InterlockedExchange(&g_operation_busy, 0);
        if (g_operation_thread != NULL) {
            CloseHandle(g_operation_thread);
            g_operation_thread = NULL;
        }
        refresh_status();
        return 0;
    case WM_AUTO_DISABLE_CHECK_DONE:
        if (g_auto_disable_thread != NULL) {
            CloseHandle(g_auto_disable_thread);
            g_auto_disable_thread = NULL;
        }
        InterlockedExchange(&g_auto_disable_check_busy, 0);
        if (g_auto_disable_active &&
            (wparam != 0 || g_auto_disable_attempt >= MAX_POLLS)) {
            finish_auto_disable(hwnd);
            refresh_status();
        }
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, TIMER_STATUS);
        KillTimer(hwnd, TIMER_AUTO_DISABLE);
        remove_tray_icon(hwnd);
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous,
                    PWSTR command_line, int show_command)
{
    WNDCLASSEXW window_class;
    MSG message;
    HRESULT com_hr;
    BOOL auto_disable_on_launch;
    (void)previous;
    (void)command_line;
    (void)show_command;
    ZeroMemory(&message, sizeof(message));
    auto_disable_on_launch = has_command_line_switch(
        L"--auto-disable-dgpu-on-launch");

    if (!is_admin()) {
        MessageBoxW(NULL,
                    L"此程序必须以管理员权限运行。请右键选择“以管理员身份运行”。",
                    L"AiStone dGPU 控制", MB_OK | MB_ICONERROR);
        return 1;
    }
    g_mutex = CreateMutexW(NULL, FALSE, L"Local\\AiStoneDgpuTray");
    if (g_mutex == NULL) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(g_mutex);
        g_mutex = NULL;
        return 0;
    }
    com_hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(com_hr)) {
        CloseHandle(g_mutex);
        return 1;
    }
    CoInitializeSecurity(NULL, -1, NULL, NULL,
                         RPC_C_AUTHN_LEVEL_DEFAULT,
                         RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE, NULL);

    ZeroMemory(&window_class, sizeof(window_class));
    window_class.cbSize = sizeof(window_class);
    window_class.hInstance = instance;
    window_class.lpfnWndProc = window_proc;
    window_class.lpszClassName = L"AiStoneDgpuTrayWindow";
    window_class.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    window_class.hIconSm = window_class.hIcon;
    window_class.hCursor = LoadCursorW(NULL, IDC_ARROW);
    if (!RegisterClassExW(&window_class)) {
        CoUninitialize();
        CloseHandle(g_mutex);
        return 1;
    }

    g_icon = LoadIconW(NULL, IDI_APPLICATION);
    g_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    g_window = CreateWindowExW(0, window_class.lpszClassName,
                               L"AiStone dGPU 控制", WS_OVERLAPPED,
                               0, 0, 0, 0, NULL, NULL, instance, NULL);
    if (g_window == NULL || !add_tray_icon(g_window)) {
        if (g_window != NULL) DestroyWindow(g_window);
        CoUninitialize();
        CloseHandle(g_mutex);
        return 1;
    }

    refresh_status();
    SetTimer(g_window, TIMER_STATUS, 5000, NULL);
    if (auto_disable_on_launch) {
        maybe_start_auto_disable_on_launch(g_window);
    }
    while (GetMessageW(&message, NULL, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (g_auto_disable_thread != NULL) {
        WaitForSingleObject(g_auto_disable_thread, INFINITE);
        CloseHandle(g_auto_disable_thread);
        g_auto_disable_thread = NULL;
    }
    if (g_operation_thread != NULL) {
        WaitForSingleObject(g_operation_thread, INFINITE);
        CloseHandle(g_operation_thread);
        g_operation_thread = NULL;
    }
    CoUninitialize();
    CloseHandle(g_mutex);
    return (int)message.wParam;
}
