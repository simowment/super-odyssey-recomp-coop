#include "upnp.h"
#include "coop_log.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <oleauto.h>
#include <stdio.h>
#include <string.h>

static CRITICAL_SECTION g_upnp_cs;
static volatile LONG g_upnp_cs_init = 0;
static UpnpState g_upnp = {0};

typedef struct {
    uint16_t port;
    uint32_t local_ipv4;
} UpnpJob;

static void ensure_cs(void) {
    if (InterlockedCompareExchange(&g_upnp_cs_init, 1, 0) == 0) {
        InitializeCriticalSection(&g_upnp_cs);
        InterlockedExchange(&g_upnp_cs_init, 2);
    } else {
        while (InterlockedCompareExchange(&g_upnp_cs_init, 2, 2) != 2) Sleep(0);
    }
}

static void set_status(bool active, uint16_t port, uint32_t ext_ip, const char *msg) {
    ensure_cs();
    EnterCriticalSection(&g_upnp_cs);
    g_upnp.attempted = true;
    g_upnp.active = active;
    g_upnp.mapped_port = active ? port : 0;
    if (ext_ip) g_upnp.external_ipv4 = ext_ip;
    snprintf(g_upnp.status, sizeof(g_upnp.status), "%s", msg ? msg : "");
    LeaveCriticalSection(&g_upnp_cs);
}

static HRESULT disp_get_prop(IDispatch *disp, const wchar_t *name, VARIANT *out) {
    DISPID id = DISPID_UNKNOWN;
    LPOLESTR nm = (LPOLESTR)name;
    HRESULT hr = disp->lpVtbl->GetIDsOfNames(disp, &IID_NULL, &nm, 1, LOCALE_USER_DEFAULT, &id);
    if (FAILED(hr)) return hr;
    DISPPARAMS dp = { NULL, NULL, 0, 0 };
    VariantInit(out);
    return disp->lpVtbl->Invoke(disp, id, &IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET, &dp, out, NULL, NULL);
}

static IDispatch *open_mapping_collection(void) {
    CLSID clsid;
    if (FAILED(CLSIDFromProgID(L"HNetCfg.NATUPnP", &clsid))) return NULL;

    IDispatch *nat = NULL;
    if (FAILED(CoCreateInstance(&clsid, NULL, CLSCTX_ALL, &IID_IDispatch, (void **)&nat)) || !nat) {
        return NULL;
    }

    VARIANT vcoll;
    HRESULT hr = disp_get_prop(nat, L"StaticPortMappingCollection", &vcoll);
    nat->lpVtbl->Release(nat);
    if (FAILED(hr) || vcoll.vt != VT_DISPATCH || !vcoll.pdispVal) {
        VariantClear(&vcoll);
        return NULL;
    }
    return vcoll.pdispVal; // caller releases
}

static DWORD WINAPI upnp_map_thread(LPVOID param) {
    UpnpJob *job = (UpnpJob *)param;
    uint16_t port = job->port;
    uint32_t local_ip = job->local_ipv4;
    HeapFree(GetProcessHeap(), 0, job);

    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool com_inited = SUCCEEDED(hr);

    IDispatch *coll = open_mapping_collection();
    if (!coll) {
        set_status(false, 0, 0, "No UPnP router found (LAN / manual forward)");
        goto done;
    }

    wchar_t ip_w[32];
    swprintf(ip_w, 32, L"%u.%u.%u.%u",
             (local_ip >> 24) & 0xFF, (local_ip >> 16) & 0xFF,
             (local_ip >> 8) & 0xFF, local_ip & 0xFF);

    // IDispatch::Invoke arguments are passed in REVERSE order:
    // Add(lExternalPort, bstrProtocol, lInternalPort, bstrInternalClient, bEnabled, bstrDescription)
    VARIANT args[6];
    for (int i = 0; i < 6; i++) VariantInit(&args[i]);
    args[5].vt = VT_I4;   args[5].lVal = (LONG)port;
    args[4].vt = VT_BSTR; args[4].bstrVal = SysAllocString(L"UDP");
    args[3].vt = VT_I4;   args[3].lVal = (LONG)port;
    args[2].vt = VT_BSTR; args[2].bstrVal = SysAllocString(ip_w);
    args[1].vt = VT_BOOL; args[1].boolVal = VARIANT_TRUE;
    args[0].vt = VT_BSTR; args[0].bstrVal = SysAllocString(L"SuperOdysseyCoop");

    DISPID id_add = DISPID_UNKNOWN;
    LPOLESTR nm_add = (LPOLESTR)L"Add";
    hr = coll->lpVtbl->GetIDsOfNames(coll, &IID_NULL, &nm_add, 1, LOCALE_USER_DEFAULT, &id_add);

    VARIANT vres;
    VariantInit(&vres);
    if (SUCCEEDED(hr)) {
        DISPPARAMS dp = { args, NULL, 6, 0 };
        hr = coll->lpVtbl->Invoke(coll, id_add, &IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &dp, &vres, NULL, NULL);
    }

    for (int i = 0; i < 6; i++) VariantClear(&args[i]);

    if (FAILED(hr) || vres.vt != VT_DISPATCH || !vres.pdispVal) {
        VariantClear(&vres);
        set_status(false, 0, 0, "UPnP map rejected (LAN / manual forward)");
        goto done;
    }

    uint32_t ext_ip = 0;
    VARIANT vext;
    if (SUCCEEDED(disp_get_prop(vres.pdispVal, L"ExternalIPAddress", &vext)) && vext.vt == VT_BSTR && vext.bstrVal) {
        char ext_a[64] = {0};
        WideCharToMultiByte(CP_ACP, 0, vext.bstrVal, -1, ext_a, sizeof(ext_a), NULL, NULL);
        struct in_addr ina;
        if (inet_pton(AF_INET, ext_a, &ina) == 1) {
            ext_ip = ntohl(ina.s_addr);
        }
    }
    VariantClear(&vext);
    VariantClear(&vres);

    char msg[64];
    if (ext_ip) {
        snprintf(msg, sizeof(msg), "UPnP OK (%u.%u.%u.%u:%u)",
                 (ext_ip >> 24) & 0xFF, (ext_ip >> 16) & 0xFF,
                 (ext_ip >> 8) & 0xFF, ext_ip & 0xFF, (unsigned)port);
    } else {
        snprintf(msg, sizeof(msg), "UPnP OK (UDP %u)", (unsigned)port);
    }
    set_status(true, port, ext_ip, msg);
    coop_log("[upnp] %s", msg);

done:
    if (coll) coll->lpVtbl->Release(coll);
    if (com_inited) CoUninitialize();
    return 0;
}

void upnp_map_async(uint16_t udp_port, uint32_t local_ipv4) {
    ensure_cs();
    EnterCriticalSection(&g_upnp_cs);
    g_upnp.attempted = true;
    g_upnp.active = false;
    g_upnp.mapped_port = 0;
    g_upnp.external_ipv4 = 0;
    snprintf(g_upnp.status, sizeof(g_upnp.status), "Mapping UDP %u via UPnP...", (unsigned)udp_port);
    LeaveCriticalSection(&g_upnp_cs);

    UpnpJob *job = (UpnpJob *)HeapAlloc(GetProcessHeap(), 0, sizeof(UpnpJob));
    if (!job) return;
    job->port = udp_port;
    job->local_ipv4 = local_ipv4;
    HANDLE th = CreateThread(NULL, 0, upnp_map_thread, job, 0, NULL);
    if (th) CloseHandle(th);
    else HeapFree(GetProcessHeap(), 0, job);
}

void upnp_unmap(void) {
    ensure_cs();
    uint16_t port = 0;
    EnterCriticalSection(&g_upnp_cs);
    if (g_upnp.active) {
        port = g_upnp.mapped_port;
        g_upnp.active = false;
        g_upnp.mapped_port = 0;
        snprintf(g_upnp.status, sizeof(g_upnp.status), "UPnP idle");
    }
    LeaveCriticalSection(&g_upnp_cs);
    if (!port) return;

    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool com_inited = SUCCEEDED(hr);
    IDispatch *coll = open_mapping_collection();
    if (coll) {
        DISPID id_rem = DISPID_UNKNOWN;
        LPOLESTR nm_rem = (LPOLESTR)L"Remove";
        if (SUCCEEDED(coll->lpVtbl->GetIDsOfNames(coll, &IID_NULL, &nm_rem, 1, LOCALE_USER_DEFAULT, &id_rem))) {
            VARIANT args[2];
            VariantInit(&args[0]); VariantInit(&args[1]);
            args[1].vt = VT_I4;   args[1].lVal = (LONG)port;
            args[0].vt = VT_BSTR; args[0].bstrVal = SysAllocString(L"UDP");
            DISPPARAMS dp = { args, NULL, 2, 0 };
            coll->lpVtbl->Invoke(coll, id_rem, &IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &dp, NULL, NULL, NULL);
            VariantClear(&args[0]); VariantClear(&args[1]);
        }
        coll->lpVtbl->Release(coll);
    }
    if (com_inited) CoUninitialize();
    coop_log("[upnp] removed UDP %u mapping", (unsigned)port);
}

void upnp_get_state(UpnpState *out) {
    if (!out) return;
    ensure_cs();
    EnterCriticalSection(&g_upnp_cs);
    *out = g_upnp;
    LeaveCriticalSection(&g_upnp_cs);
}
