#define _WIN32_WINNT 0x0A00
#include "relay.h"
#include "coop_log.h"
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RX_RING_CAP 64
#define RX_MSG_MAX  512

typedef struct {
    int len;
    uint8_t data[RX_MSG_MAX];
} RelayMsg;

static CRITICAL_SECTION g_relay_cs;
static volatile LONG g_relay_cs_init = 0;

static RelayState g_state = RELAY_DISCONNECTED;
static char g_status[96] = "Relay idle";
static volatile LONG g_stop_flag = 0;
static volatile LONG g_gen = 0;

static HINTERNET g_hSession = NULL;
static HINTERNET g_hConnect = NULL;
static HINTERNET g_hWebSocket = NULL;
static HANDLE g_thread = NULL;

static RelayMsg g_rx_ring[RX_RING_CAP];
static int g_rx_head = 0;
static int g_rx_tail = 0;

typedef struct {
    LONG gen;
    bool secure;
    char host[128];
    uint16_t port;
    char path[160];
} RelayConnectJob;

static void ensure_cs(void) {
    if (InterlockedCompareExchange(&g_relay_cs_init, 1, 0) == 0) {
        InitializeCriticalSection(&g_relay_cs);
        InterlockedExchange(&g_relay_cs_init, 2);
    } else {
        while (InterlockedCompareExchange(&g_relay_cs_init, 2, 2) != 2) Sleep(0);
    }
}

static void set_state(RelayState st, const char *msg) {
    ensure_cs();
    EnterCriticalSection(&g_relay_cs);
    g_state = st;
    snprintf(g_status, sizeof(g_status), "%s", msg ? msg : "");
    LeaveCriticalSection(&g_relay_cs);
}

static bool parse_relay_url(const char *base_url, const char *room_code, bool is_host, RelayConnectJob *job) {
    if (!base_url || !base_url[0] || !room_code || !room_code[0]) return false;

    const char *p = base_url;
    while (*p == ' ' || *p == '\t') p++;

    job->secure = true;
    job->port = 443;
    if (_strnicmp(p, "wss://", 6) == 0) {
        job->secure = true; job->port = 443; p += 6;
    } else if (_strnicmp(p, "https://", 8) == 0) {
        job->secure = true; job->port = 443; p += 8;
    } else if (_strnicmp(p, "ws://", 5) == 0) {
        job->secure = false; job->port = 80; p += 5;
    } else if (_strnicmp(p, "http://", 7) == 0) {
        job->secure = false; job->port = 80; p += 7;
    }

    const char *slash = strchr(p, '/');
    size_t hostport_len = slash ? (size_t)(slash - p) : strlen(p);
    if (hostport_len == 0 || hostport_len >= sizeof(job->host)) return false;

    char hostport[128];
    memcpy(hostport, p, hostport_len);
    hostport[hostport_len] = '\0';

    char *colon = strchr(hostport, ':');
    if (colon) {
        *colon = '\0';
        int pt = atoi(colon + 1);
        if (pt <= 0 || pt > 65535) return false;
        job->port = (uint16_t)pt;
    }
    if (!hostport[0]) return false;
    snprintf(job->host, sizeof(job->host), "%s", hostport);

    // Strip any trailing slash from base path
    char prefix[64] = "";
    if (slash && slash[1] != '\0') {
        snprintf(prefix, sizeof(prefix), "%s", slash);
        size_t plen = strlen(prefix);
        while (plen > 0 && prefix[plen - 1] == '/') prefix[--plen] = '\0';
    }

    snprintf(job->path, sizeof(job->path), "%s/room/%s?role=%s",
             prefix, room_code, is_host ? "host" : "client");
    return true;
}

static void push_rx_locked(const uint8_t *data, int len) {
    if (len <= 0 || len > RX_MSG_MAX) return;
    int next = (g_rx_head + 1) % RX_RING_CAP;
    if (next == g_rx_tail) {
        g_rx_tail = (g_rx_tail + 1) % RX_RING_CAP; // drop oldest if ring full
    }
    g_rx_ring[g_rx_head].len = len;
    memcpy(g_rx_ring[g_rx_head].data, data, (size_t)len);
    g_rx_head = next;
}

static DWORD WINAPI relay_io_thread(LPVOID param) {
    RelayConnectJob *job = (RelayConnectJob *)param;
    LONG my_gen = job->gen;

    wchar_t whost[128] = {0};
    wchar_t wpath[160] = {0};
    MultiByteToWideChar(CP_UTF8, 0, job->host, -1, whost, 128);
    MultiByteToWideChar(CP_UTF8, 0, job->path, -1, wpath, 160);
    bool secure = job->secure;
    INTERNET_PORT port = job->port;
    HeapFree(GetProcessHeap(), 0, job);

    HINTERNET hSess = WinHttpOpen(L"SuperOdysseyCoop/0.2",
                                  WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSess) {
        set_state(RELAY_ERROR, "WinHttpOpen failed");
        return 0;
    }
    WinHttpSetTimeouts(hSess, 5000, 5000, 5000, 0);

    HINTERNET hConn = WinHttpConnect(hSess, whost, port, 0);
    if (!hConn) {
        WinHttpCloseHandle(hSess);
        set_state(RELAY_ERROR, "Relay server unreachable");
        return 0;
    }

    DWORD req_flags = secure ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", wpath, NULL,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, req_flags);
    if (!hReq) {
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSess);
        set_state(RELAY_ERROR, "Relay request failed");
        return 0;
    }

    if (!WinHttpSetOption(hReq, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0) ||
        !WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hReq, NULL)) {
        DWORD err = GetLastError();
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSess);
        char msg[96];
        snprintf(msg, sizeof(msg), "Cannot reach relay (err %lu)", (unsigned long)err);
        set_state(RELAY_ERROR, msg);
        coop_log("[relay] connect failed: %s", msg);
        return 0;
    }

    DWORD status_code = 0;
    DWORD sc_size = sizeof(status_code);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &sc_size, WINHTTP_NO_HEADER_INDEX);
    if (status_code != 101) {
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSess);
        char msg[96];
        if (status_code == 404) snprintf(msg, sizeof(msg), "Room not found — check the 6-char code");
        else if (status_code == 409) snprintf(msg, sizeof(msg), "Room is full (max 5 players)");
        else snprintf(msg, sizeof(msg), "Relay rejected connection (HTTP %lu)", (unsigned long)status_code);
        set_state(RELAY_ERROR, msg);
        coop_log("[relay] HTTP %lu: %s", (unsigned long)status_code, msg);
        return 0;
    }

    HINTERNET hWs = WinHttpWebSocketCompleteUpgrade(hReq, 0);
    WinHttpCloseHandle(hReq);
    if (!hWs) {
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSess);
        set_state(RELAY_ERROR, "WebSocket upgrade failed");
        return 0;
    }

    ensure_cs();
    EnterCriticalSection(&g_relay_cs);
    if (g_stop_flag || g_gen != my_gen) {
        LeaveCriticalSection(&g_relay_cs);
        WinHttpWebSocketClose(hWs, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
        WinHttpCloseHandle(hWs);
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSess);
        return 0;
    }
    g_hSession = hSess;
    g_hConnect = hConn;
    g_hWebSocket = hWs;
    g_state = RELAY_CONNECTED;
    snprintf(g_status, sizeof(g_status), "Connected to Relay");
    LeaveCriticalSection(&g_relay_cs);

    coop_log("[relay] WebSocket connected!");

    // Receive loop
    uint8_t accum[RX_MSG_MAX];
    int accum_len = 0;
    while (!g_stop_flag && g_gen == my_gen) {
        uint8_t chunk[RX_MSG_MAX];
        DWORD nread = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE btype = WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE;
        DWORD err = WinHttpWebSocketReceive(hWs, chunk, sizeof(chunk), &nread, &btype);
        if (err != NO_ERROR) {
            break;
        }
        if (btype == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            break;
        }
        if (btype == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE ||
            btype == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
            if (accum_len + (int)nread <= RX_MSG_MAX) {
                memcpy(accum + accum_len, chunk, nread);
                accum_len += (int)nread;
            } else {
                accum_len = 0;
                continue;
            }
            if (btype == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
                EnterCriticalSection(&g_relay_cs);
                push_rx_locked(accum, accum_len);
                LeaveCriticalSection(&g_relay_cs);
                accum_len = 0;
            }
        }
    }

    EnterCriticalSection(&g_relay_cs);
    if (g_gen == my_gen) {
        g_hWebSocket = NULL;
        g_hConnect = NULL;
        g_hSession = NULL;
        if (!g_stop_flag && g_state == RELAY_CONNECTED) {
            g_state = RELAY_DISCONNECTED;
            snprintf(g_status, sizeof(g_status), "Relay disconnected");
        }
    }
    LeaveCriticalSection(&g_relay_cs);

    WinHttpCloseHandle(hWs);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSess);
    coop_log("[relay] WebSocket loop ended");
    return 0;
}

bool relay_connect_async(const char *relay_url, const char *room_code, bool is_host) {
    relay_disconnect();
    ensure_cs();

    RelayConnectJob *job = (RelayConnectJob *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(RelayConnectJob));
    if (!job) return false;
    if (!parse_relay_url(relay_url, room_code, is_host, job)) {
        HeapFree(GetProcessHeap(), 0, job);
        set_state(RELAY_ERROR, "Invalid Relay URL");
        return false;
    }

    EnterCriticalSection(&g_relay_cs);
    g_stop_flag = 0;
    job->gen = InterlockedIncrement(&g_gen);
    g_rx_head = g_rx_tail = 0;
    g_state = RELAY_CONNECTING;
    snprintf(g_status, sizeof(g_status), "Connecting to relay room %s...", room_code);
    LeaveCriticalSection(&g_relay_cs);

    coop_log("[relay] connecting to %s://%s:%u%s",
             job->secure ? "wss" : "ws", job->host, (unsigned)job->port, job->path);

    g_thread = CreateThread(NULL, 0, relay_io_thread, job, 0, NULL);
    if (!g_thread) {
        HeapFree(GetProcessHeap(), 0, job);
        set_state(RELAY_ERROR, "Thread creation failed");
        return false;
    }
    return true;
}

void relay_disconnect(void) {
    ensure_cs();
    HINTERNET hWs = NULL;
    HANDLE th = NULL;
    EnterCriticalSection(&g_relay_cs);
    g_stop_flag = 1;
    InterlockedIncrement(&g_gen);
    hWs = g_hWebSocket;
    g_hWebSocket = NULL;
    th = g_thread;
    g_thread = NULL;
    g_state = RELAY_DISCONNECTED;
    g_rx_head = g_rx_tail = 0;
    snprintf(g_status, sizeof(g_status), "Relay idle");
    LeaveCriticalSection(&g_relay_cs);

    if (hWs) {
        WinHttpWebSocketClose(hWs, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
    }
    if (th) {
        WaitForSingleObject(th, 1500);
        CloseHandle(th);
    }
}

bool relay_send(const void *data, int len) {
    if (!data || len <= 0 || len > RX_MSG_MAX) return false;
    ensure_cs();
    EnterCriticalSection(&g_relay_cs);
    HINTERNET hWs = g_hWebSocket;
    bool ok = false;
    if (hWs && g_state == RELAY_CONNECTED) {
        DWORD err = WinHttpWebSocketSend(hWs, WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,
                                         (PVOID)data, (DWORD)len);
        ok = (err == NO_ERROR);
    }
    LeaveCriticalSection(&g_relay_cs);
    return ok;
}

int relay_pop_rx(uint8_t *out_buf, int cap) {
    if (!out_buf || cap <= 0) return 0;
    ensure_cs();
    int len = 0;
    EnterCriticalSection(&g_relay_cs);
    if (g_rx_tail != g_rx_head) {
        RelayMsg *m = &g_rx_ring[g_rx_tail];
        if (m->len <= cap) {
            memcpy(out_buf, m->data, (size_t)m->len);
            len = m->len;
        }
        g_rx_tail = (g_rx_tail + 1) % RX_RING_CAP;
    }
    LeaveCriticalSection(&g_relay_cs);
    return len;
}

RelayState relay_get_state(char out_status[96]) {
    ensure_cs();
    EnterCriticalSection(&g_relay_cs);
    RelayState st = g_state;
    if (out_status) snprintf(out_status, 96, "%s", g_status);
    LeaveCriticalSection(&g_relay_cs);
    return st;
}
