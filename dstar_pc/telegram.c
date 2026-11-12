#include "telegram.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TG_HOST L"api.telegram.org"
#define BOUNDARY "----dstar_pc_7f3a9c1e5b"

typedef struct job {
    struct job *next;
    char token[128], chat[64], method[16];
    char *caption, *filename;     /* filename NULL = text message (caption is the text) */
    int16_t *pcm;
    uint32_t samples;
    tg_log_fn log;
} job_t;

static CRITICAL_SECTION s_cs;
static HANDLE s_wake, s_thread;
static job_t *s_head, *s_tail;
static volatile LONG s_busy;      /* jobs queued or uploading */
static CRITICAL_SECTION s_abort_cs;
static INIT_ONCE s_abort_once = INIT_ONCE_STATIC_INIT;

static void logf_(tg_log_fn log, const char *fmt, ...)
{
    if (!log) {
        return;
    }
    char line[512];
    SYSTEMTIME st;
    GetLocalTime(&st);
    int n = snprintf(line, sizeof(line), "%02u:%02u:%02u  ", st.wHour % 24u, st.wMinute % 60u, st.wSecond % 60u);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - (size_t)n, fmt, ap);
    va_end(ap);
    log(line);
}

bool tg_token_ok(const char *t)   /* "123456:ABC-def_..." (it goes into the URL path) */
{
    if (!t || !t[0] || !strchr(t, ':')) {
        return false;
    }
    for (; *t; ++t) {
        if (!((*t >= '0' && *t <= '9') || (*t >= 'A' && *t <= 'Z') || (*t >= 'a' && *t <= 'z') || *t == ':' ||
              *t == '_' || *t == '-')) {
            return false;
        }
    }
    return true;
}

void tg_buf_put(tg_buf_t *b, const void *d, size_t n)
{
    if (b->bad) {
        return;
    }
    if (b->n + n > b->cap) {
        size_t cap = (b->cap ? b->cap * 2 : 4096) + n;
        char *p = realloc(b->p, cap);
        if (!p) {
            b->bad = true;
            return;
        }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}

static void puts_(tg_buf_t *b, const char *s) { tg_buf_put(b, s, strlen(s)); }

static void put_le(tg_buf_t *b, uint32_t v, int bytes)
{
    uint8_t x[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    tg_buf_put(b, x, (size_t)bytes);
}

void tg_buf_field(tg_buf_t *b, const char *name, const char *value)
{
    puts_(b, "--" BOUNDARY "\r\nContent-Disposition: form-data; name=\"");
    puts_(b, name);
    puts_(b, "\"\r\n\r\n");
    puts_(b, value);
    puts_(b, "\r\n");
}

void tg_buf_end(tg_buf_t *b) { puts_(b, "--" BOUNDARY "--\r\n"); }

/* The reply is JSON: {"ok":true,...} or {"ok":false,"error_code":400,"description":"..."} */
void tg_describe(const char *body, char *out, size_t n)
{
    const char *d = body ? strstr(body, "\"description\"") : NULL;
    out[0] = 0;
    if (d) {
        d += 13;
        while (*d == ' ' || *d == ':') {
            ++d;
        }
        d += *d == '"';
        size_t i = 0;
        while (*d && *d != '"' && i + 1 < n) {
            out[i++] = *d++;
        }
        out[i] = 0;
    }
}

bool tg_reply_ok(const char *body)   /* "ok": true, with or without spaces */
{
    const char *p = body ? strstr(body, "\"ok\"") : NULL;
    if (!p) {
        return false;
    }
    p += 4;
    while (*p == ' ' || *p == ':') {
        ++p;
    }
    return strncmp(p, "true", 4) == 0;
}

static BOOL CALLBACK abort_init(PINIT_ONCE o, PVOID p, PVOID *c)
{
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&s_abort_cs);
    return TRUE;
}

void tg_http_abort(void *volatile *slot)
{
    InitOnceExecuteOnce(&s_abort_once, abort_init, NULL, NULL);
    EnterCriticalSection(&s_abort_cs);
    if (*slot) {
        WinHttpCloseHandle((HINTERNET)*slot);   /* the waiting call returns with an error */
        *slot = NULL;
    }
    LeaveCriticalSection(&s_abort_cs);
}

char *tg_http(const char *token, const char *path, bool file, const tg_buf_t *body, unsigned timeout_ms,
              size_t *len, unsigned long *status, void *volatile *slot)
{
    InitOnceExecuteOnce(&s_abort_once, abort_init, NULL, NULL);
    *status = 0;
    if (len) {
        *len = 0;
    }
    wchar_t wpath[1200];
    swprintf(wpath, 1200, L"/%hsbot%hs/%hs", file ? "file/" : "", token, path);
    HINTERNET s = WinHttpOpen(L"dstar_pc/1.0", 4 /* automatic proxy, Windows 8.1+ */, NULL, NULL, 0);
    if (!s) {
        s = WinHttpOpen(L"dstar_pc/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    }
    /* tests: DSTAR_TG_API=127.0.0.1:8099 sends to a local stand-in over plain HTTP instead */
    wchar_t host[64] = TG_HOST;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    DWORD flags = WINHTTP_FLAG_SECURE;
    const char *api = getenv("DSTAR_TG_API");
    if (api && api[0]) {
        char h[64];
        snprintf(h, sizeof(h), "%s", api);
        char *colon = strchr(h, ':');
        port = colon ? (INTERNET_PORT)atoi(colon + 1) : 80;
        if (colon) {
            *colon = 0;
        }
        swprintf(host, 64, L"%hs", h);
        flags = 0;
    }
    HINTERNET c = s ? WinHttpConnect(s, host, port, 0) : NULL;
    HINTERNET r = c ? WinHttpOpenRequest(c, body ? L"POST" : L"GET", wpath, NULL, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, flags) : NULL;
    if (s) {
        WinHttpSetTimeouts(s, 10000, 10000, (int)timeout_ms, (int)timeout_ms);
    }
    if (slot) {
        EnterCriticalSection(&s_abort_cs);
        *slot = r;
        LeaveCriticalSection(&s_abort_cs);
    }
    static const wchar_t hdr[] = L"Content-Type: multipart/form-data; boundary=" BOUNDARY;
    char *reply = NULL;
    BOOL sent = r && (body ? WinHttpSendRequest(r, hdr, (DWORD)-1L, body->p, (DWORD)body->n, (DWORD)body->n, 0)
                           : WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0));
    if (sent && WinHttpReceiveResponse(r, NULL)) {
        DWORD st = 0, size = sizeof(st);
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &st, &size, WINHTTP_NO_HEADER_INDEX);
        size_t n = 0, cap = 8192;
        reply = malloc(cap + 1);
        DWORD got;
        while (reply && WinHttpReadData(r, reply + n, (DWORD)(cap - n), &got) && got > 0) {
            n += got;
            if (n == cap) {
                if (cap >= 32u << 20) {             /* 32 MB: more than the Bot API gives */
                    break;
                }
                char *p = realloc(reply, cap * 2 + 1);
                if (!p) {
                    break;
                }
                reply = p;
                cap *= 2;
            }
        }
        if (reply) {
            reply[n] = 0;
            *status = st;
            if (len) {
                *len = n;
            }
        }
    }
    if (slot) {
        EnterCriticalSection(&s_abort_cs);
        bool mine = *slot == r;                     /* (else tg_http_abort closed it already) */
        *slot = NULL;
        LeaveCriticalSection(&s_abort_cs);
        if (mine && r) {
            WinHttpCloseHandle(r);
        }
    } else if (r) {
        WinHttpCloseHandle(r);
    }
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return reply;
}

static void run_job(const job_t *j)
{
    tg_buf_t b = { 0 };
    tg_buf_field(&b, "chat_id", j->chat);
    if (!j->filename) {
        tg_buf_field(&b, "text", j->caption);
    } else {
        if (j->caption[0]) {
            tg_buf_field(&b, "caption", j->caption);
        }
        puts_(&b, "--" BOUNDARY "\r\nContent-Disposition: form-data; name=\"document\"; filename=\"");
        puts_(&b, j->filename);
        puts_(&b, "\"\r\nContent-Type: audio/wav\r\n\r\n");
        uint32_t data = j->samples * 2;          /* WAV: 8 kHz, 16 bit, mono */
        puts_(&b, "RIFF");
        put_le(&b, 36 + data, 4);
        puts_(&b, "WAVEfmt ");
        put_le(&b, 16, 4);
        put_le(&b, 1, 2);
        put_le(&b, 1, 2);
        put_le(&b, 8000, 4);
        put_le(&b, 16000, 4);
        put_le(&b, 2, 2);
        put_le(&b, 16, 2);
        puts_(&b, "data");
        put_le(&b, data, 4);
        tg_buf_put(&b, j->pcm, data);            /* (little-endian like the file) */
        puts_(&b, "\r\n");
    }
    tg_buf_end(&b);
    if (b.bad) {
        logf_(j->log, "[W] Telegram: out of memory");
        free(b.p);
        return;
    }
    unsigned long status;
    char *reply = tg_http(j->token, j->method, false, &b, 60000, NULL, &status, NULL);
    if (status == 200 && tg_reply_ok(reply)) {
        if (j->filename) {
            logf_(j->log, "    Telegram: sent %s (%.1f s)", j->filename, j->samples / 8000.0);
        } else {
            logf_(j->log, "Telegram: test message sent");
        }
    } else {
        char d[200];
        tg_describe(reply, d, sizeof(d));
        if (status) {
            logf_(j->log, "[W] Telegram: %s not sent: HTTP %lu%s%s", j->filename ? j->filename : "message", status,
                  d[0] ? ": " : "", d);
        } else {
            logf_(j->log, "[W] Telegram: %s not sent: no connection to api.telegram.org",
                  j->filename ? j->filename : "message");
        }
    }
    free(reply);
    free(b.p);
}

static DWORD WINAPI worker(LPVOID arg)
{
    (void)arg;
    for (;;) {
        WaitForSingleObject(s_wake, INFINITE);
        for (;;) {
            EnterCriticalSection(&s_cs);
            job_t *j = s_head;
            if (j) {
                s_head = j->next;
                if (!s_head) {
                    s_tail = NULL;
                }
            }
            LeaveCriticalSection(&s_cs);
            if (!j) {
                break;
            }
            run_job(j);
            free(j->pcm);
            free(j->caption);
            free(j->filename);
            free(j);
            InterlockedDecrement(&s_busy);
        }
    }
    return 0;
}

static void enqueue(job_t *j)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    BOOL pending;
    if (InitOnceBeginInitialize(&once, 0, &pending, NULL) && pending) {
        InitializeCriticalSection(&s_cs);
        s_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
        s_thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);
        InitOnceComplete(&once, 0, NULL);
    }
    InterlockedIncrement(&s_busy);
    EnterCriticalSection(&s_cs);
    if (s_tail) {
        s_tail->next = j;
    } else {
        s_head = j;
    }
    s_tail = j;
    LeaveCriticalSection(&s_cs);
    SetEvent(s_wake);
}

static job_t *new_job(const char *token, const char *chat_id, const char *method, const char *caption,
                      tg_log_fn log)
{
    if (!tg_token_ok(token) || !chat_id[0]) {
        logf_(log, "[W] Telegram: the bot token or chat ID is missing or not valid");
        return NULL;
    }
    job_t *j = calloc(1, sizeof(*j));
    if (!j) {
        return NULL;
    }
    snprintf(j->token, sizeof(j->token), "%s", token);
    snprintf(j->chat, sizeof(j->chat), "%s", chat_id);
    snprintf(j->method, sizeof(j->method), "%s", method);
    j->caption = _strdup(caption ? caption : "");
    j->log = log;
    return j;
}

void tg_send_wav(const char *token, const char *chat_id, int16_t *pcm, uint32_t samples, const char *caption,
                 const char *filename, tg_log_fn log)
{
    job_t *j = new_job(token, chat_id, "sendDocument", caption, log);
    if (!j) {
        free(pcm);
        return;
    }
    j->pcm = pcm;
    j->samples = samples;
    j->filename = _strdup(filename);
    enqueue(j);
}

void tg_send_text(const char *token, const char *chat_id, const char *text, tg_log_fn log)
{
    job_t *j = new_job(token, chat_id, "sendMessage", text, log);
    if (j) {
        enqueue(j);
    }
}

void tg_flush(unsigned ms)
{
    for (unsigned t = 0; s_busy > 0 && t < ms; t += 50) {
        Sleep(50);
    }
}
