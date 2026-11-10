/* ysf_pc: a window for the YSF (C4FM DN) station of ysf_engine.c.
 * Left: reflector (Pi-Star's YSF list in hosts\YSFHosts.txt, filtered as you type), host and port, callsign,
 * DG-ID, radio ID, microphone, connect, the PTT (F2 toggles it like the button), meters. Right: the call being
 * heard, last heard and the log. Settings are kept in ysf_pc.ini next to the program. */
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "mic_win.h"
#include "ysf_engine.h"

enum {
    ID_FILTER = 100, ID_REFL, ID_HOST, ID_PORT, ID_CALL, ID_DGID, ID_RID, ID_MIC, ID_SAVE, ID_CONNECT, ID_PTT,
    ID_STATUS, ID_RXINFO, ID_MICBAR, ID_RXBAR, ID_HEARD, ID_LOG, ID_TIMER = 1, WM_LOGLINE = WM_APP + 1
};

static HWND s_wnd, s_ctl[64];
static HFONT s_font, s_big;
static int s_dpi = 96;
static wchar_t s_ini[MAX_PATH], s_dir[MAX_PATH];
static bool s_connected;
static int s_heard_shown = -1;
static char s_heard_top[40];

static int S(int v)
{
    return MulDiv(v, s_dpi, 96);
}

static HWND ctl(int id)
{
    return s_ctl[id - 100];
}

static HWND add(const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id)
{
    HWND c = CreateWindowExW(!wcscmp(cls, L"EDIT") || !wcscmp(cls, WC_LISTVIEWW) ? WS_EX_CLIENTEDGE : 0, cls, text,
                             WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), s_wnd,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    if (id >= 100 && id < 164) {
        s_ctl[id - 100] = c;
    }
    return c;
}

static void label(const wchar_t *t, int x, int y, int w)
{
    add(L"STATIC", t, SS_LEFT, x, y + 3, w, 20, 0);
}

/* ---------------------------------------------------------------- reflector list */
typedef struct {
    char id[16], name[32], desc[48], host[64];
    unsigned port;
} refl_t;
static refl_t *s_refl;
static int s_refl_n;
static int s_shown[2000];                   /* combo row -> s_refl index */
static int s_shown_n;

static int refl_cmp(const void *a, const void *b)
{
    const refl_t *x = a, *y = b;
    int jx = !strncmp(x->name, "JP-", 3), jy = !strncmp(y->name, "JP-", 3);
    if (jx != jy) {
        return jy - jx;                          /* Japanese reflectors first */
    }
    return _stricmp(x->name, y->name);
}

static void load_reflectors(void)
{
    wchar_t path[MAX_PATH];
    swprintf(path, MAX_PATH, L"%ls\\hosts\\YSFHosts.txt", s_dir);
    FILE *f = _wfopen(path, L"r");
    if (!f) {
        return;
    }
    char line[512];
    int cap = 0;
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n') {
            continue;
        }
        char *fld[6] = { 0 };
        int n = 0;
        char *p = line;
        while (n < 6) {
            fld[n++] = p;
            char *q = strchr(p, ';');
            if (!q) {
                break;
            }
            *q = 0;
            p = q + 1;
        }
        if (n < 5 || !fld[3][0]) {
            continue;
        }
        if (s_refl_n == cap) {
            cap = cap ? cap * 2 : 512;
            s_refl = realloc(s_refl, (size_t)cap * sizeof(refl_t));
        }
        refl_t *r = &s_refl[s_refl_n++];
        snprintf(r->id, sizeof(r->id), "%s", fld[0]);
        snprintf(r->name, sizeof(r->name), "%s", fld[1]);
        snprintf(r->desc, sizeof(r->desc), "%s", fld[2]);
        snprintf(r->host, sizeof(r->host), "%s", fld[3]);
        r->port = (unsigned)atoi(fld[4]);
    }
    fclose(f);
    qsort(s_refl, (size_t)s_refl_n, sizeof(refl_t), refl_cmp);
}

static bool contains_ci(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    if (!n) {
        return true;
    }
    for (; *hay; ++hay) {
        if (!_strnicmp(hay, needle, n)) {
            return true;
        }
    }
    return false;
}

static void fill_reflectors(void)
{
    char flt[64];
    GetWindowTextA(ctl(ID_FILTER), flt, sizeof(flt));
    HWND cb = ctl(ID_REFL);
    SendMessageW(cb, WM_SETREDRAW, FALSE, 0);
    SendMessageW(cb, CB_RESETCONTENT, 0, 0);
    s_shown_n = 0;
    for (int i = 0; i < s_refl_n && s_shown_n < (int)(sizeof(s_shown) / sizeof(s_shown[0])); ++i) {
        const refl_t *r = &s_refl[i];
        if (!contains_ci(r->name, flt) && !contains_ci(r->desc, flt) && !contains_ci(r->id, flt)) {
            continue;
        }
        char a[128];
        wchar_t w[128];
        snprintf(a, sizeof(a), "%s  %s  (%s)", r->name, r->desc, r->id);
        MultiByteToWideChar(CP_UTF8, 0, a, -1, w, 128);
        SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)w);
        s_shown[s_shown_n++] = i;
    }
    SendMessageW(cb, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(cb, NULL, TRUE);
}

static void pick_reflector(void)
{
    int row = (int)SendMessageW(ctl(ID_REFL), CB_GETCURSEL, 0, 0);
    if (row < 0 || row >= s_shown_n) {
        return;
    }
    const refl_t *r = &s_refl[s_shown[row]];
    SetWindowTextA(ctl(ID_HOST), r->host);
    char port[12];
    snprintf(port, sizeof(port), "%u", r->port ? r->port : 42000);
    SetWindowTextA(ctl(ID_PORT), port);
}

/* ---------------------------------------------------------------- settings */
static void ini_get(const wchar_t *key, const wchar_t *def, int id)
{
    wchar_t v[256];
    GetPrivateProfileStringW(L"ysf_pc", key, def, v, 256, s_ini);
    SetWindowTextW(ctl(id), v);
}

static void ini_put(const wchar_t *key, int id)
{
    wchar_t v[256];
    GetWindowTextW(ctl(id), v, 256);
    WritePrivateProfileStringW(L"ysf_pc", key, v, s_ini);
}

static void load_settings(void)
{
    ini_get(L"host", L"", ID_HOST);
    ini_get(L"port", L"42000", ID_PORT);
    ini_get(L"callsign", L"", ID_CALL);
    ini_get(L"dgid", L"0", ID_DGID);
    ini_get(L"radio_id", L"", ID_RID);
    ini_get(L"filter", L"JP-", ID_FILTER);
    int mic = GetPrivateProfileIntW(L"ysf_pc", L"mic", -1, s_ini);
    SendMessageW(ctl(ID_MIC), CB_SETCURSEL, (WPARAM)(mic + 1), 0);
    SendMessageW(ctl(ID_SAVE), BM_SETCHECK, GetPrivateProfileIntW(L"ysf_pc", L"save_rx", 0, s_ini) ? BST_CHECKED : 0, 0);
}

static void save_settings(void)
{
    ini_put(L"host", ID_HOST);
    ini_put(L"port", ID_PORT);
    ini_put(L"callsign", ID_CALL);
    ini_put(L"dgid", ID_DGID);
    ini_put(L"radio_id", ID_RID);
    ini_put(L"filter", ID_FILTER);
    wchar_t v[16];
    swprintf(v, 16, L"%d", (int)SendMessageW(ctl(ID_MIC), CB_GETCURSEL, 0, 0) - 1);
    WritePrivateProfileStringW(L"ysf_pc", L"mic", v, s_ini);
    WritePrivateProfileStringW(L"ysf_pc", L"save_rx",
                               SendMessageW(ctl(ID_SAVE), BM_GETCHECK, 0, 0) == BST_CHECKED ? L"1" : L"0", s_ini);
}

static void get_a(int id, char *out, int size)
{
    wchar_t w[256];
    GetWindowTextW(ctl(id), w, 256);
    WideCharToMultiByte(CP_ACP, 0, w, -1, out, size, NULL, NULL);
    char *s = out;                               /* trim */
    while (*s == ' ') {
        ++s;
    }
    memmove(out, s, strlen(s) + 1);
    size_t n = strlen(out);
    while (n && out[n - 1] == ' ') {
        out[--n] = 0;
    }
}

/* ---------------------------------------------------------------- log */
static void append_log(const char *line)
{
    HWND e = ctl(ID_LOG);
    wchar_t w[600];
    int n = MultiByteToWideChar(CP_ACP, 0, line, -1, w, 590);
    if (n <= 0) {
        return;
    }
    wcscat(w, L"\r\n");
    int len = GetWindowTextLengthW(e);
    if (len > 60000) {
        SendMessageW(e, EM_SETSEL, 0, 20000);
        SendMessageW(e, EM_REPLACESEL, FALSE, (LPARAM)L"");
        len = GetWindowTextLengthW(e);
    }
    SendMessageW(e, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    SendMessageW(e, EM_REPLACESEL, FALSE, (LPARAM)w);
}

static void engine_log(const char *line)          /* engine thread -> window thread */
{
    char *copy = _strdup(line);
    if (!copy || !PostMessageW(s_wnd, WM_LOGLINE, 0, (LPARAM)copy)) {
        free(copy);
    }
}

/* ---------------------------------------------------------------- connect / PTT */
static void set_enabled_fields(bool on)
{
    static const int ids[] = { ID_FILTER, ID_REFL, ID_HOST, ID_PORT, ID_CALL, ID_DGID, ID_RID, ID_MIC, ID_SAVE };
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
        EnableWindow(ctl(ids[i]), on);
    }
}

static void do_connect(void)
{
    if (s_connected) {
        ye_stop();
        s_connected = false;
        SetWindowTextW(ctl(ID_CONNECT), L"接続");
        set_enabled_fields(true);
        return;
    }
    ye_cfg_t c;
    ye_default_cfg(&c);
    get_a(ID_HOST, c.host, sizeof(c.host));
    char tmp[32];
    get_a(ID_PORT, tmp, sizeof(tmp));
    c.port = (uint16_t)(atoi(tmp) ? atoi(tmp) : 42000);
    get_a(ID_CALL, c.callsign, sizeof(c.callsign));
    CharUpperA(c.callsign);
    get_a(ID_DGID, tmp, sizeof(tmp));
    c.dgid = (unsigned)atoi(tmp) % 100;
    get_a(ID_RID, c.radio_id, sizeof(c.radio_id));
    c.mic_device = (int)SendMessageW(ctl(ID_MIC), CB_GETCURSEL, 0, 0) - 1;
    {   /* encoder tuning and gains: only in ysf_pc.ini (same ids as dstar_pc's tuning window) */
        wchar_t w[256];
        GetPrivateProfileStringW(L"ysf_pc", L"tune", L"", w, 256, s_ini);
        WideCharToMultiByte(CP_ACP, 0, w, -1, c.tune, sizeof(c.tune), NULL, NULL);
        c.tx_gain_db = (float)GetPrivateProfileIntW(L"ysf_pc", L"tx_gain_db", 3, s_ini);
        c.rx_gain_db = (float)GetPrivateProfileIntW(L"ysf_pc", L"rx_gain_db", 0, s_ini);
    }
    if (SendMessageW(ctl(ID_SAVE), BM_GETCHECK, 0, 0) == BST_CHECKED) {
        wchar_t d[MAX_PATH];
        swprintf(d, MAX_PATH, L"%ls\\recordings", s_dir);
        CreateDirectoryW(d, NULL);
        WideCharToMultiByte(CP_ACP, 0, d, -1, c.wav_dir, sizeof(c.wav_dir), NULL, NULL);
    }
    if (!c.host[0] || !c.callsign[0]) {
        MessageBoxW(s_wnd, L"反射器（ホスト）とコールサインを入れてください。", L"ysf_pc", MB_ICONINFORMATION);
        return;
    }
    save_settings();
    if (!ye_start(&c, engine_log)) {
        append_log("[E] cannot start (codec or audio)");
        return;
    }
    s_connected = true;
    SetWindowTextW(ctl(ID_CONNECT), L"切断");
    set_enabled_fields(false);
}

static void toggle_ptt(void)
{
    ye_status_t st;
    ye_get_status(&st);
    if (!s_connected || st.link != YL_UP) {
        return;
    }
    ye_set_ptt(!st.tx);
}

/* ---------------------------------------------------------------- status */
static int bar_pos(float dbfs)                   /* -60..0 dBFS -> 0..60 */
{
    int v = (int)(dbfs + 60.0f);
    return v < 0 ? 0 : (v > 60 ? 60 : v);
}

static void set_text_if(HWND c, const wchar_t *t)
{
    wchar_t cur[300];
    GetWindowTextW(c, cur, 300);
    if (wcscmp(cur, t)) {
        SetWindowTextW(c, t);
    }
}

static void update_status(void)
{
    ye_status_t st;
    ye_get_status(&st);
    if (s_connected && !ye_running()) {          /* the engine stopped by itself (socket, codec) */
        s_connected = false;
        SetWindowTextW(ctl(ID_CONNECT), L"接続");
        set_enabled_fields(true);
    }
    wchar_t t[300];
    if (!s_connected) {
        wcscpy(t, L"未接続");
    } else if (st.tx) {
        swprintf(t, 300, L"送信中  %.1f 秒", st.tx_seconds);
    } else if (st.link == YL_UP) {
        wcscpy(t, st.rx ? L"受信中" : L"接続中（待受）");
    } else {
        wcscpy(t, L"接続しています…");
    }
    set_text_if(ctl(ID_STATUS), t);
    if (st.rx) {
        swprintf(t, 300, L"%hs  経由 %hs  %hs  DG-ID %u  誤り %u %%", st.rx_call, st.rx_gateway, st.rx_mode, st.rx_dgid,
                 st.rx_ber_pct);
    } else {
        t[0] = 0;
    }
    set_text_if(ctl(ID_RXINFO), t);
    set_text_if(ctl(ID_PTT), st.tx ? L"送信をやめる (F2)" : L"送信 PTT (F2)");
    EnableWindow(ctl(ID_PTT), s_connected && st.link == YL_UP);
    SendMessageW(ctl(ID_MICBAR), PBM_SETPOS, (WPARAM)(st.tx ? bar_pos(st.mic_dbfs) : 0), 0);
    SendMessageW(ctl(ID_RXBAR), PBM_SETPOS, (WPARAM)(st.rx ? bar_pos(st.rx_dbfs) : 0), 0);

    char top[40] = "";
    if (st.heard_n) {
        snprintf(top, sizeof(top), "%s%s", st.heard[0].time, st.heard[0].call);
    }
    if (st.heard_n != s_heard_shown || strcmp(top, s_heard_top)) {
        HWND lv = ctl(ID_HEARD);
        ListView_DeleteAllItems(lv);
        for (int i = 0; i < st.heard_n; ++i) {
            const ye_heard_t *h = &st.heard[i];
            wchar_t c0[16], c1[16], c2[16], c3[8], c4[16];
            swprintf(c0, 16, L"%hs", h->time);
            swprintf(c1, 16, L"%hs", h->call);
            swprintf(c2, 16, L"%hs", h->gateway);
            swprintf(c3, 8, L"%hs", h->mode);
            swprintf(c4, 16, L"%.1f 秒", h->seconds);
            LVITEMW it = { 0 };
            it.mask = LVIF_TEXT;
            it.iItem = i;
            it.pszText = c0;
            ListView_InsertItem(lv, &it);
            ListView_SetItemText(lv, i, 1, c1);
            ListView_SetItemText(lv, i, 2, c2);
            ListView_SetItemText(lv, i, 3, c3);
            ListView_SetItemText(lv, i, 4, c4);
        }
        s_heard_shown = st.heard_n;
        snprintf(s_heard_top, sizeof(s_heard_top), "%s", top);
    }
}

/* ---------------------------------------------------------------- window */
static void create_controls(void)
{
    int x = 12, y = 12;
    label(L"反射器の絞り込み", x, y, 110);
    add(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, x + 116, y, 140, 24, ID_FILTER);
    add(L"STATIC", L"（名前・説明・番号の一部）", SS_LEFT, x + 264, y + 3, 200, 20, 0);
    y += 32;
    label(L"反射器", x, y, 110);
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x + 116, y, 344, 400, ID_REFL);
    y += 32;
    label(L"ホスト", x, y, 110);
    add(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, x + 116, y, 220, 24, ID_HOST);
    label(L"ポート", x + 346, y, 40);
    add(L"EDIT", L"42000", ES_NUMBER | WS_TABSTOP, x + 390, y, 70, 24, ID_PORT);
    y += 32;
    label(L"コールサイン", x, y, 110);
    add(L"EDIT", L"", ES_UPPERCASE | ES_AUTOHSCROLL | WS_TABSTOP, x + 116, y, 110, 24, ID_CALL);
    SendMessageW(ctl(ID_CALL), EM_LIMITTEXT, 10, 0);
    label(L"DG-ID", x + 236, y, 44);
    add(L"EDIT", L"0", ES_NUMBER | WS_TABSTOP, x + 282, y, 40, 24, ID_DGID);
    SendMessageW(ctl(ID_DGID), EM_LIMITTEXT, 2, 0);
    label(L"無線機ID", x + 332, y, 58);
    add(L"EDIT", L"", ES_UPPERCASE | WS_TABSTOP, x + 390, y, 70, 24, ID_RID);
    SendMessageW(ctl(ID_RID), EM_LIMITTEXT, 5, 0);
    y += 32;
    label(L"マイク", x, y, 110);
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x + 116, y, 344, 300, ID_MIC);
    SendMessageW(ctl(ID_MIC), CB_ADDSTRING, 0, (LPARAM)L"Windows の既定");
    for (int i = 0; i < mic_device_count(); ++i) {
        char name[128];
        wchar_t w[128];
        if (mic_device_name(i, name, sizeof(name))) {
            MultiByteToWideChar(CP_ACP, 0, name, -1, w, 128);
            SendMessageW(ctl(ID_MIC), CB_ADDSTRING, 0, (LPARAM)w);
        }
    }
    y += 32;
    add(L"BUTTON", L"受信した通話を recordings\\ に保存", BS_AUTOCHECKBOX | WS_TABSTOP, x + 116, y, 344, 24, ID_SAVE);
    y += 40;
    add(L"BUTTON", L"接続", BS_PUSHBUTTON | WS_TABSTOP, x, y, 120, 36, ID_CONNECT);
    y += 48;
    HWND ptt = add(L"BUTTON", L"送信 PTT (F2)", BS_PUSHBUTTON | WS_TABSTOP, x, y, 200, 80, ID_PTT);
    SendMessageW(ptt, WM_SETFONT, (WPARAM)s_big, TRUE);
    EnableWindow(ptt, FALSE);
    add(L"STATIC", L"未接続", SS_LEFT | SS_NOPREFIX, x + 214, y, 250, 22, ID_STATUS);
    SendMessageW(ctl(ID_STATUS), WM_SETFONT, (WPARAM)s_big, TRUE);
    add(L"STATIC", L"マイク", SS_LEFT, x + 214, y + 32, 50, 20, 0);
    add(PROGRESS_CLASSW, L"", PBS_SMOOTH, x + 268, y + 34, 192, 14, ID_MICBAR);
    add(L"STATIC", L"受信", SS_LEFT, x + 214, y + 56, 50, 20, 0);
    add(PROGRESS_CLASSW, L"", PBS_SMOOTH, x + 268, y + 58, 192, 14, ID_RXBAR);
    SendMessageW(ctl(ID_MICBAR), PBM_SETRANGE, 0, MAKELPARAM(0, 60));
    SendMessageW(ctl(ID_RXBAR), PBM_SETRANGE, 0, MAKELPARAM(0, 60));
    y += 92;
    add(L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, x, y, 460, 22, ID_RXINFO);
    y += 28;
    add(L"STATIC", L"送信は DN（V/D モード 2）です。受信は DN と VW（フルレート）を再生します。",
        SS_LEFT, x, y, 460, 40, 0);

    int rx = 488;
    add(L"STATIC", L"受信履歴", SS_LEFT, rx, 12, 200, 20, 0);
    HWND lv = add(WC_LISTVIEWW, L"", LVS_REPORT | LVS_NOSORTHEADER | LVS_SINGLESEL, rx, 34, 460, 200, ID_HEARD);
    ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    static const wchar_t *cols[5] = { L"時刻", L"コールサイン", L"経由", L"方式", L"長さ" };
    static const int widths[5] = { 70, 110, 110, 50, 80 };
    for (int i = 0; i < 5; ++i) {
        LVCOLUMNW c = { 0 };
        c.mask = LVCF_TEXT | LVCF_WIDTH;
        c.pszText = (wchar_t *)cols[i];
        c.cx = S(widths[i]);
        ListView_InsertColumn(lv, i, &c);
    }
    add(L"STATIC", L"ログ", SS_LEFT, rx, 244, 200, 20, 0);
    add(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, rx, 266, 460, 226, ID_LOG);
}

static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_FILTER:
            if (HIWORD(wp) == EN_CHANGE) {
                fill_reflectors();
            }
            return 0;
        case ID_REFL:
            if (HIWORD(wp) == CBN_SELCHANGE) {
                pick_reflector();
            }
            return 0;
        case ID_CONNECT:
            do_connect();
            return 0;
        case ID_PTT:
            toggle_ptt();
            return 0;
        }
        break;
    case WM_TIMER:
        update_status();
        return 0;
    case WM_LOGLINE:
        append_log((const char *)lp);
        free((void *)lp);
        return 0;
    case WM_CTLCOLORSTATIC:
        if ((HWND)lp == ctl(ID_STATUS)) {
            ye_status_t st;
            ye_get_status(&st);
            SetTextColor((HDC)wp, st.tx ? RGB(0xC0, 0x10, 0x10) : (st.rx ? RGB(0x10, 0x70, 0x10) : RGB(0x30, 0x30, 0x30)));
            SetBkMode((HDC)wp, TRANSPARENT);
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        break;
    case WM_CLOSE:
        if (s_connected) {
            ye_stop();
        }
        save_settings();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmd, int show)
{
    (void)prev;
    (void)cmd;
    SetProcessDPIAware();
    HDC dc = GetDC(NULL);
    s_dpi = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(NULL, dc);
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS };
    InitCommonControlsEx(&icc);

    GetModuleFileNameW(NULL, s_dir, MAX_PATH);
    wchar_t *slash = wcsrchr(s_dir, L'\\');
    if (slash) {
        *slash = 0;
    }
    swprintf(s_ini, MAX_PATH, L"%ls\\ysf_pc.ini", s_dir);

    NONCLIENTMETRICSW ncm;
    memset(&ncm, 0, sizeof(ncm));
    ncm.cbSize = sizeof(ncm);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    ncm.lfMessageFont.lfHeight = -S(13);
    s_font = CreateFontIndirectW(&ncm.lfMessageFont);
    ncm.lfMessageFont.lfHeight = -S(17);
    ncm.lfMessageFont.lfWeight = FW_BOLD;
    s_big = CreateFontIndirectW(&ncm.lfMessageFont);

    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"ysf_pc";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    RegisterClassW(&wc);
    RECT r = { 0, 0, S(960), S(504) };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX), FALSE);
    s_wnd = CreateWindowW(L"ysf_pc", L"ysf_pc  -  YSF (C4FM DN) 反射器", WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX),
                          CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
    create_controls();
    load_reflectors();
    load_settings();
    fill_reflectors();
    if (!s_refl_n) {
        append_log("[W] hosts\\YSFHosts.txt not found next to the program: type the host yourself");
    } else {
        char line[96];
        snprintf(line, sizeof(line), "%d reflectors in hosts\\YSFHosts.txt", s_refl_n);
        append_log(line);
    }
    SetTimer(s_wnd, ID_TIMER, 100, NULL);
    ShowWindow(s_wnd, show);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (m.message == WM_KEYDOWN && m.wParam == VK_F2 && !(m.lParam & 0x40000000)) {
            toggle_ptt();
            continue;
        }
        if (!IsDialogMessageW(s_wnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    return 0;
}
