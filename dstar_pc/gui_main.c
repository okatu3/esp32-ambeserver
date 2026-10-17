/* dstar_pc: a software-only D-STAR station for reflectors, with a window (README.md).
 * Settings are kept in dstar_pc.ini next to the program. F2 toggles PTT like the button. */
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <commctrl.h>
#include <mmsystem.h>
#include <setupapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "audio_win.h"
#include "engine.h"
#include "mic_win.h"

enum {
    ID_NAME = 100, ID_HOST, ID_MODULE, ID_PROTO, ID_CONNECT, ID_MYCALL, ID_SUFFIX, ID_UR, ID_MSG, ID_MIC, ID_SPK,
    ID_TXGAIN, ID_RXGAIN, ID_JITTER, ID_PTT, ID_STATUS, ID_RXINFO, ID_MICBAR, ID_RXBAR, ID_HEARD, ID_LOG,
    ID_SAVEWAV, ID_MODE, ID_COMPORT, ID_RADIOPORT, ID_RPLAY, ID_RMON, ID_RNET, ID_TUNE, ID_RADIOSTAT, ID_COMHINT, ID_TIMER = 1
};
#define WM_APP_LOG (WM_APP + 1)

static HWND s_wnd, s_ctl[64];
static HFONT s_font, s_big;
static int s_dpi = 96;
static wchar_t s_ini[MAX_PATH];
static bool s_connected, s_tx_warned;
static int s_heard_shown = -1;
static char s_heard_top[32];

static int S(int v)
{
    return MulDiv(v, s_dpi, 96);
}

static HWND ctl(int id)
{
    return s_ctl[id - ID_NAME];
}

static HWND add(const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id)
{
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), s_wnd,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    if (id >= ID_NAME && id - ID_NAME < 64) {
        s_ctl[id - ID_NAME] = c;
    }
    return c;
}

static void label(const wchar_t *text, int x, int y, int w)
{
    add(L"STATIC", text, SS_RIGHT, x, y + 3, w, 18, -1);
}

static void edit(int id, int x, int y, int w, int maxlen, bool upper)
{
    HWND e = add(L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL | (upper ? ES_UPPERCASE : 0), x, y, w, 22, id);
    SendMessageW(e, EM_SETLIMITTEXT, maxlen, 0);
}

/* ------------------------------------------------------------------ COM ports */
/* Fills a COM port drop-down with the ports present now, "COM15  USB Serial Port" (the device's own name). The
 * text typed or picked is kept; only the first word (COM15) is used. */
#define MAX_PORTS 64

/* The ports present now, as "COM15  USB Serial Port", in COM-number order; returns how many. */
static int list_ports(wchar_t items[MAX_PORTS][300])
{
    int n = 0;
    HDEVINFO set = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) {
        return 0;
    }
    SP_DEVINFO_DATA d;
    d.cbSize = sizeof(d);
    for (DWORD i = 0; n < MAX_PORTS && SetupDiEnumDeviceInfo(set, i, &d); ++i) {
        /* The port name is in the device's own registry key ("PortName"): com0com's friendly name has no "(COMn)". */
        wchar_t port[16] = L"";
        HKEY key = SetupDiOpenDevRegKey(set, &d, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (key != INVALID_HANDLE_VALUE) {
            DWORD type, size = sizeof(port) - sizeof(wchar_t);
            if (RegQueryValueExW(key, L"PortName", NULL, &type, (LPBYTE)port, &size) != ERROR_SUCCESS || type != REG_SZ) {
                port[0] = 0;
            }
            port[15] = 0;
            RegCloseKey(key);
        }
        if (wcsncmp(port, L"COM", 3) != 0) {
            continue;
        }
        wchar_t name[256] = L"";
        if (!SetupDiGetDeviceRegistryPropertyW(set, &d, SPDRP_FRIENDLYNAME, NULL, (PBYTE)name, sizeof(name), NULL)) {
            SetupDiGetDeviceRegistryPropertyW(set, &d, SPDRP_DEVICEDESC, NULL, (PBYTE)name, sizeof(name), NULL);
        }
        wchar_t *paren = wcsstr(name, L" (COM");        /* "USB Serial Port (COM15)" -> "USB Serial Port" */
        if (paren) {
            *paren = 0;
        }
        int num = _wtoi(port + 3), at = n;
        while (at > 0 && _wtoi(items[at - 1] + 3) > num) {   /* insertion sort by COM number */
            wcscpy(items[at], items[at - 1]);
            --at;
        }
        swprintf(items[at], 300, L"%ls  %ls", port, name);
        ++n;
    }
    SetupDiDestroyDeviceInfoList(set);
    return n;
}

/* Puts the present ports in a COM drop-down. It is rebuilt only when the set of ports changed: rebuilding a list that
 * is just being opened could leave it empty. The text typed or picked is kept; only its first word (COM15) is used. */
static void fill_ports(HWND combo)
{
    static wchar_t items[MAX_PORTS][300];
    int n = list_ports(items);
    bool same = (int)SendMessageW(combo, CB_GETCOUNT, 0, 0) == n;
    for (int i = 0; same && i < n; ++i) {
        wchar_t cur[300];
        SendMessageW(combo, CB_GETLBTEXT, i, (LPARAM)cur);
        same = wcscmp(cur, items[i]) == 0;
    }
    if (same) {
        return;
    }
    wchar_t keep[300];
    GetWindowTextW(combo, keep, 300);
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < n; ++i) {
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)items[i]);
    }
    SetWindowTextW(combo, keep);
}


static void port_box(int id, int x, int y, int w)
{
    HWND c = add(L"COMBOBOX", L"", CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_TABSTOP | WS_VSCROLL, x, y, w, 220, id);
    SendMessageW(c, CB_SETDROPPEDWIDTH, S(360), 0);
    fill_ports(c);
}

/* One COM field serves every mode: in RS-MS3W mode it is our end of the com0com pair (COM21), in the other modes
 * the real radio (COM15; empty in reflector mode = no radio). Each mode's last choice is kept and shown again. */
static wchar_t s_port_rs[300], s_port_radio[300];
static LRESULT s_mode_shown = -1;

static void sync_port_field(void)               /* the field's text -> the variable of the mode it shows */
{
    if (s_mode_shown == 1) {
        GetWindowTextW(ctl(ID_COMPORT), s_port_rs, 300);
    } else if (s_mode_shown >= 0) {
        GetWindowTextW(ctl(ID_COMPORT), s_port_radio, 300);
    }
}

/* ------------------------------------------------------------------ settings (dstar_pc.ini) */
static void ini_get(const wchar_t *key, const wchar_t *def, int id)
{
    wchar_t v[256];
    GetPrivateProfileStringW(L"station", key, def, v, 256, s_ini);
    SetWindowTextW(ctl(id), v);
}

static void ini_put(const wchar_t *key, int id)
{
    wchar_t v[256];
    GetWindowTextW(ctl(id), v, 256);
    WritePrivateProfileStringW(L"station", key, v, s_ini);
}

static void load_settings(void)
{
    GetPrivateProfileStringW(L"station", L"com_port", L"COM21", s_port_rs, 300, s_ini);
    GetPrivateProfileStringW(L"station", L"radio_port", L"", s_port_radio, 300, s_ini);
    ini_get(L"tune", L"", ID_TUNE);
    SendMessageW(ctl(ID_RPLAY), BM_SETCHECK, GetPrivateProfileIntW(L"station", L"radio_play", 1, s_ini), 0);
    SendMessageW(ctl(ID_RMON), BM_SETCHECK, GetPrivateProfileIntW(L"station", L"radio_monitor", 0, s_ini), 0);
    SendMessageW(ctl(ID_RNET), BM_SETCHECK, GetPrivateProfileIntW(L"station", L"radio_net", 1, s_ini), 0);
    ini_get(L"reflector", L"XLX745", ID_NAME);
    ini_get(L"host", L"131.129.105.238", ID_HOST);
    ini_get(L"module", L"P", ID_MODULE);
    ini_get(L"mycall", L"", ID_MYCALL);
    ini_get(L"suffix", L"", ID_SUFFIX);
    ini_get(L"ur", L"CQCQCQ", ID_UR);
    ini_get(L"message", L"", ID_MSG);
    ini_get(L"tx_gain_db", L"0", ID_TXGAIN);
    ini_get(L"rx_gain_db", L"0", ID_RXGAIN);
    ini_get(L"jitter_ms", L"300", ID_JITTER);
    SendMessageW(ctl(ID_PROTO), CB_SETCURSEL, GetPrivateProfileIntW(L"station", L"protocol", 0, s_ini), 0);
    SendMessageW(ctl(ID_MODE), CB_SETCURSEL, GetPrivateProfileIntW(L"station", L"mode", 0, s_ini), 0);
    SendMessageW(ctl(ID_MIC), CB_SETCURSEL, GetPrivateProfileIntW(L"station", L"mic", -1, s_ini) + 1, 0);
    SendMessageW(ctl(ID_SPK), CB_SETCURSEL, GetPrivateProfileIntW(L"station", L"speaker", -1, s_ini) + 1, 0);
    SendMessageW(ctl(ID_SAVEWAV), BM_SETCHECK, GetPrivateProfileIntW(L"station", L"save_wav", 0, s_ini), 0);
}

static void save_settings(void)
{
    sync_port_field();
    WritePrivateProfileStringW(L"station", L"com_port", s_port_rs, s_ini);
    WritePrivateProfileStringW(L"station", L"radio_port", s_port_radio, s_ini);
    ini_put(L"tune", ID_TUNE);
    {
        wchar_t b[8];
        swprintf(b, 8, L"%d", (int)SendMessageW(ctl(ID_RPLAY), BM_GETCHECK, 0, 0));
        WritePrivateProfileStringW(L"station", L"radio_play", b, s_ini);
        swprintf(b, 8, L"%d", (int)SendMessageW(ctl(ID_RMON), BM_GETCHECK, 0, 0));
        WritePrivateProfileStringW(L"station", L"radio_monitor", b, s_ini);
        swprintf(b, 8, L"%d", (int)SendMessageW(ctl(ID_RNET), BM_GETCHECK, 0, 0));
        WritePrivateProfileStringW(L"station", L"radio_net", b, s_ini);
    }
    ini_put(L"reflector", ID_NAME);
    ini_put(L"host", ID_HOST);
    ini_put(L"module", ID_MODULE);
    ini_put(L"mycall", ID_MYCALL);
    ini_put(L"suffix", ID_SUFFIX);
    ini_put(L"ur", ID_UR);
    ini_put(L"message", ID_MSG);
    ini_put(L"tx_gain_db", ID_TXGAIN);
    ini_put(L"rx_gain_db", ID_RXGAIN);
    ini_put(L"jitter_ms", ID_JITTER);
    wchar_t v[16];
    swprintf(v, 16, L"%d", (int)SendMessageW(ctl(ID_PROTO), CB_GETCURSEL, 0, 0));
    WritePrivateProfileStringW(L"station", L"protocol", v, s_ini);
    swprintf(v, 16, L"%d", (int)SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0));
    WritePrivateProfileStringW(L"station", L"mode", v, s_ini);
    swprintf(v, 16, L"%d", (int)SendMessageW(ctl(ID_MIC), CB_GETCURSEL, 0, 0) - 1);
    WritePrivateProfileStringW(L"station", L"mic", v, s_ini);
    swprintf(v, 16, L"%d", (int)SendMessageW(ctl(ID_SPK), CB_GETCURSEL, 0, 0) - 1);
    WritePrivateProfileStringW(L"station", L"speaker", v, s_ini);
    swprintf(v, 16, L"%d", (int)SendMessageW(ctl(ID_SAVEWAV), BM_GETCHECK, 0, 0));
    WritePrivateProfileStringW(L"station", L"save_wav", v, s_ini);
}

static void get_a(int id, char *out, int size)
{
    wchar_t w[256];
    GetWindowTextW(ctl(id), w, 256);
    WideCharToMultiByte(CP_ACP, 0, w, -1, out, size, NULL, NULL);
    /* trim spaces */
    char *s = out;
    while (*s == ' ') {
        ++s;
    }
    memmove(out, s, strlen(s) + 1);
    for (int n = (int)strlen(out); n > 0 && out[n - 1] == ' '; --n) {
        out[n - 1] = 0;
    }
}

/* "COM15  USB Serial Port" -> "COM15" */
static void get_port(int id, char *out, int size)
{
    get_a(id, out, size);
    char *sp = strchr(out, ' ');
    if (sp) {
        *sp = 0;
    }
}

/* ------------------------------------------------------------------ log, status */
static void append_log(const char *line)
{
    wchar_t w[600];
    MultiByteToWideChar(CP_ACP, 0, line, -1, w, 600);
    HWND lb = ctl(ID_LOG);
    if (SendMessageW(lb, LB_GETCOUNT, 0, 0) > 500) {
        SendMessageW(lb, LB_DELETESTRING, 0, 0);
    }
    LRESULT i = SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)w);
    SendMessageW(lb, LB_SETTOPINDEX, i, 0);
}

static void engine_log(const char *line)    /* engine thread: hand the line to the window thread */
{
    size_t n = strlen(line) + 1;
    char *copy = malloc(n);
    memcpy(copy, line, n);
    if (!PostMessageW(s_wnd, WM_APP_LOG, 0, (LPARAM)copy)) {
        free(copy);
    }
}

static int bar_pos(float dbfs)
{
    int v = (int)(dbfs + 60.0f);             /* -60..0 dBFS -> 0..60 */
    return v < 0 ? 0 : (v > 60 ? 60 : v);
}

static void update_status(void)
{
    engine_status_t st;
    engine_get_status(&st);
    wchar_t s[200];
    char name[16], mod[4];
    get_a(ID_NAME, name, sizeof(name));
    get_a(ID_MODULE, mod, sizeof(mod));
    if (!engine_running()) {
        swprintf(s, 200, L"未接続");
        if (s_connected) {
            s_connected = false;
            SetWindowTextW(ctl(ID_CONNECT), L"接続");
        }
    } else if (st.tx) {
        swprintf(s, 200, L"● 送信中  %.1f 秒", st.tx_seconds);
    } else if (st.rx) {
        swprintf(s, 200, L"受信中  %hs", st.rx_call);
    } else if (st.link == LINK_UP) {
        if (SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0) == 1) {
            char port[16];
            get_port(ID_COMPORT, port, sizeof(port));
            swprintf(s, 200, L"接続中  RS-MS3W（%hs）", port);
        } else if (SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0) == 2) {
            swprintf(s, 200, L"ローカル  無線機とだけ");
        } else {
            swprintf(s, 200, L"接続中  %hs %hs", name, mod);
        }
    } else if (st.link == LINK_REFUSED) {
        swprintf(s, 200, L"接続を断られました（コールサインかモジュールを確認）");
    } else {
        swprintf(s, 200, L"接続しています …");
    }
    wchar_t old[200];
    GetWindowTextW(ctl(ID_STATUS), old, 200);
    if (wcscmp(old, s) != 0) {
        SetWindowTextW(ctl(ID_STATUS), s);
    }
    EnableWindow(ctl(ID_PTT), st.link == LINK_UP);
    SetWindowTextW(ctl(ID_PTT), st.tx ? L"送信をやめる (F2)" : L"送信 PTT (F2)");
    SendMessageW(ctl(ID_MICBAR), PBM_SETPOS, bar_pos(st.mic_dbfs), 0);
    SendMessageW(ctl(ID_RXBAR), PBM_SETPOS, st.rx ? bar_pos(st.rx_dbfs) : 0, 0);
    {
        char rport[16];
        rport[0] = 0;
        if (SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0) != 1) {
            get_port(ID_COMPORT, rport, sizeof(rport));
        }
        wchar_t r[160];
        switch (engine_running() ? st.radio : RADIO_NONE) {
        case RADIO_WAITING: swprintf(r, 160, L"無線機（%hs）：応答を待っています（ターミナルモードにし、RS-MS3W は閉じる）", rport); break;
        case RADIO_UP:      swprintf(r, 160, L"無線機（%hs）：接続", rport); break;
        case RADIO_TX:      swprintf(r, 160, L"無線機（%hs）：● 無線機が送信中  %hs  %.1f 秒（本物の AMBE）", rport,
                                     st.radio_call, st.radio_seconds); break;
        default:            swprintf(r, 160, rport[0] ? L"無線機（%hs）：未接続" : L"無線機：使わない", rport); break;
        }
        wchar_t o[160];
        GetWindowTextW(ctl(ID_RADIOSTAT), o, 160);
        if (wcscmp(o, r) != 0) {
            SetWindowTextW(ctl(ID_RADIOSTAT), r);
        }
    }

    if (st.rx) {
        swprintf(s, 200, L"%hs   UR %hs   RPT1 %hs   %hs", st.rx_call, st.rx_ur, st.rx_rpt1, st.rx_msg);
    } else {
        s[0] = 0;
    }
    GetWindowTextW(ctl(ID_RXINFO), old, 200);
    if (wcscmp(old, s) != 0) {
        SetWindowTextW(ctl(ID_RXINFO), s);
    }
    if (st.heard_n != s_heard_shown || (st.heard_n && strcmp(st.heard[0].time, s_heard_top) != 0)) {
        HWND lb = ctl(ID_HEARD);
        SendMessageW(lb, LB_RESETCONTENT, 0, 0);
        for (int i = 0; i < st.heard_n; ++i) {
            const heard_t *h = &st.heard[i];
            swprintf(s, 200, L"%hs  %-12hs  %5.1f 秒   UR %-8hs  RPT1 %hs", h->time, h->call, h->seconds, h->ur, h->rpt1);
            SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)s);
        }
        s_heard_shown = st.heard_n;
        snprintf(s_heard_top, sizeof(s_heard_top), "%s", st.heard_n ? st.heard[0].time : "");
    }
}

/* ------------------------------------------------------------------ actions */
static void normalize_ur(char *ur);

static void do_connect(void)
{
    if (s_connected) {
        engine_stop();
        s_connected = false;
        SetWindowTextW(ctl(ID_CONNECT), L"接続");
        return;
    }
    engine_cfg_t c;
    engine_default_cfg(&c);
    get_a(ID_HOST, c.host, sizeof(c.host));
    get_a(ID_NAME, c.refl.reflector, sizeof(c.refl.reflector));
    char mod[4];
    get_a(ID_MODULE, mod, sizeof(mod));
    c.refl.module = mod[0];
    get_a(ID_MYCALL, c.refl.mycall, sizeof(c.refl.mycall));
    c.refl.proto = SendMessageW(ctl(ID_PROTO), CB_GETCURSEL, 0, 0) == 1 ? REFL_DCS : REFL_DEXTRA;
    LRESULT mi = SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0);
    c.mode = mi == 1 ? MODE_RSMS3W : (mi == 2 ? MODE_LOCAL : MODE_REFLECTOR);
    if (mi != 1) {
        get_port(ID_COMPORT, c.radio_port, sizeof(c.radio_port));     /* the radio (ID-31 ...) */
    }
    get_a(ID_TUNE, c.tune, sizeof(c.tune));
    c.radio_play_rx = SendMessageW(ctl(ID_RPLAY), BM_GETCHECK, 0, 0) != 0;
    c.radio_monitor_tx = SendMessageW(ctl(ID_RMON), BM_GETCHECK, 0, 0) != 0;
    c.radio_to_net = SendMessageW(ctl(ID_RNET), BM_GETCHECK, 0, 0) != 0;
    if (mi == 1) {
        get_port(ID_COMPORT, c.com_port, sizeof(c.com_port));         /* our end of the com0com pair */
    }
    get_a(ID_SUFFIX, c.suffix, sizeof(c.suffix));
    char ur[16];
    get_a(ID_UR, ur, sizeof(ur));
    normalize_ur(ur);
    snprintf(c.ur, sizeof(c.ur), "%.8s", ur);
    get_a(ID_MSG, c.message, sizeof(c.message));
    c.mic_device = (int)SendMessageW(ctl(ID_MIC), CB_GETCURSEL, 0, 0) - 1;
    c.spk_device = (int)SendMessageW(ctl(ID_SPK), CB_GETCURSEL, 0, 0) - 1;
    char v[16];
    get_a(ID_TXGAIN, v, sizeof(v));
    c.tx_gain_db = (float)atof(v);
    get_a(ID_RXGAIN, v, sizeof(v));
    c.rx_gain_db = (float)atof(v);
    get_a(ID_JITTER, v, sizeof(v));
    c.jitter_ms = (unsigned)atoi(v) ? (unsigned)atoi(v) : 300;
    if (SendMessageW(ctl(ID_SAVEWAV), BM_GETCHECK, 0, 0)) {
        /* recordings\ next to the program */
        wchar_t dir[MAX_PATH];
        wcscpy(dir, s_ini);
        wchar_t *slash = wcsrchr(dir, L'\\');
        wcscpy(slash ? slash + 1 : dir, L"recordings");
        CreateDirectoryW(dir, NULL);
        WideCharToMultiByte(CP_ACP, 0, dir, -1, c.wav_dir, sizeof(c.wav_dir), NULL, NULL);
    }
    if (!c.refl.mycall[0]) {
        MessageBoxW(s_wnd, L"「自局」にコールサインを入れてください。", L"dstar_pc", MB_ICONINFORMATION);
        return;
    }
    if (c.mode == MODE_LOCAL && !c.radio_port[0]) {
        MessageBoxW(s_wnd, L"ローカルでは「無線機 COM」で、無線機（ID-31）のポートを選んでください（例 COM15  USB Serial Port）。",
                    L"dstar_pc", MB_ICONINFORMATION);
        return;
    }
    if (c.mode == MODE_RSMS3W && !c.com_port[0]) {
        MessageBoxW(s_wnd, L"RS-MS3W では「COM ポート」で、com0com の組の RS-MS3W とは反対側を選んでください（例 COM21）。",
                    L"dstar_pc", MB_ICONINFORMATION);
        return;
    }
    if (c.mode == MODE_RSMS3W && c.ur[0] != '/') {
        wchar_t q[300];
        swprintf(q, 300, L"UR が「%hs」です。\n\nレピーターへ出るときは、UR に「/JP4YEFA」の形（/ ＋ コールサイン ＋ 8 文字目にモジュール）"
                         L"で宛先を入れます。CQCQCQ のままでは行き先がなく、RS-MS3W は「Failed to Connect Network」になります。"
                         L"\n\nこのまま接続しますか？", c.ur);
        if (MessageBoxW(s_wnd, q, L"dstar_pc", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
            return;
        }
    }
    if (c.mode == MODE_REFLECTOR && (!c.host[0] || !c.refl.reflector[0] || !c.refl.module || !c.refl.mycall[0])) {
        MessageBoxW(s_wnd, L"リフレクター、ホスト、モジュール、自局のコールサインを入れてください。", L"dstar_pc",
                    MB_ICONINFORMATION);
        return;
    }
    save_settings();
    if (engine_start(&c, engine_log)) {
        s_connected = true;
        SetWindowTextW(ctl(ID_CONNECT), L"切断");
    } else {
        MessageBoxW(s_wnd, L"開始できませんでした（コーデックかネットワーク）。", L"dstar_pc", MB_ICONERROR);
    }
}

/* RS-MS3W uses only the COM port; the reflector fields are greyed out (and the other way round). */
static void update_mode_fields(void)
{
    LRESULT mi = SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0);
    bool refl = mi == 0, rs = mi == 1;
    EnableWindow(ctl(ID_NAME), refl);
    EnableWindow(ctl(ID_HOST), refl);
    EnableWindow(ctl(ID_MODULE), refl);
    EnableWindow(ctl(ID_PROTO), refl);
    if (s_mode_shown != mi) {                      /* show this mode's port */
        sync_port_field();
        SetWindowTextW(ctl(ID_COMPORT), rs ? s_port_rs : s_port_radio);
        s_mode_shown = mi;
    }
    SetWindowTextW(ctl(ID_COMHINT), rs ? L"com0com の組の側" : (refl ? L"無線機（空＝なし）" : L"無線機"));
    EnableWindow(ctl(ID_RPLAY), refl);
    EnableWindow(ctl(ID_RMON), refl);
    EnableWindow(ctl(ID_RNET), refl);
}

/* UR for a repeater is "/" + callsign + the module in the 8th character: "/JP4YEF A" or "/JR3VH B" -> "/JP4YEFA",
 * "/JR3VH B". Anything else (CQCQCQ, a station's callsign) is left as it is. */
static void normalize_ur(char *ur)
{
    if (ur[0] != '/') {
        return;
    }
    char call[16] = "", mod = 0;
    const char *sp = strchr(ur, ' ');
    if (sp) {
        snprintf(call, sizeof(call), "%.*s", (int)(sp - ur - 1), ur + 1);
        while (*sp == ' ') {
            ++sp;
        }
        mod = *sp;
    } else if (strlen(ur) == 8) {
        return;                               /* already "/CALLSIGNm" */
    } else {
        return;
    }
    char out[9];
    memset(out, ' ', 8);
    out[0] = '/';
    memcpy(out + 1, call, strlen(call) > 6 ? 6 : strlen(call));
    out[7] = mod ? mod : ' ';
    out[8] = 0;
    strcpy(ur, out);
}

static void toggle_ptt(void)
{
    engine_status_t st;
    engine_get_status(&st);
    if (st.tx) {
        engine_set_ptt(false);
        return;
    }
    if (st.link != LINK_UP) {
        return;
    }
    if (!s_tx_warned) {
        int r = MessageBoxW(s_wnd,
            SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0) == 1 ?
            L"送信すると、RS-MS3W から JARL 網へ送られ、UR の宛先（例 /JP4YEFA）のレピーターから電波で出ます。\n\n"
            L"無線機を使わない送信です。あなたの判断と責任で行ってください。\n\n送信しますか？" :
            L"送信すると、自分の声がリフレクターに流れます。リフレクターがレピーターとつながっていれば、"
            L"そのレピーターから電波で出ます。\n\n無線機を使わない送信が、あなたの免許と JARL などの規約で"
            L"認められていることを確かめたうえで使ってください。\n\n送信しますか？",
            L"dstar_pc - 送信の前に", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
        if (r != IDYES) {
            return;
        }
        s_tx_warned = true;
    }
    engine_set_ptt(true);
}

/* ------------------------------------------------------------------ window */
static void create_controls(void)
{
    int y = 10;
    label(L"接続のしかた", 0, y, 80);
    HWND md = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 85, y, 330, 200, ID_MODE);
    SendMessageW(md, CB_ADDSTRING, 0, (LPARAM)L"リフレクター（XRF・XLX・DCS）");
    SendMessageW(md, CB_ADDSTRING, 0, (LPARAM)L"RS-MS3W（JARL 網・ターミナルモード、UR で宛先）");
    SendMessageW(md, CB_ADDSTRING, 0, (LPARAM)L"ローカル（ネットなし。無線機とだけ）");
    label(L"COM ポート", 415, y, 70);
    port_box(ID_COMPORT, 490, y, 80);
    add(L"STATIC", L"", SS_LEFT, 575, y + 3, 105, 18, ID_COMHINT);
    y += 32;
    label(L"リフレクター", 0, y, 80);
    edit(ID_NAME, 85, y, 80, 8, true);
    label(L"ホスト", 165, y, 45);
    edit(ID_HOST, 215, y, 160, 120, false);
    label(L"モジュール", 375, y, 65);
    edit(ID_MODULE, 445, y, 28, 1, true);
    HWND p = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 480, y, 90, 200, ID_PROTO);
    SendMessageW(p, CB_ADDSTRING, 0, (LPARAM)L"DExtra");
    SendMessageW(p, CB_ADDSTRING, 0, (LPARAM)L"DCS");
    add(L"BUTTON", L"接続", BS_PUSHBUTTON | WS_TABSTOP, 580, y - 1, 90, 25, ID_CONNECT);

    y += 32;
    label(L"自局", 0, y, 80);
    edit(ID_MYCALL, 85, y, 80, 8, true);
    label(L"サフィックス", 165, y, 75);
    edit(ID_SUFFIX, 245, y, 50, 4, true);
    label(L"UR", 295, y, 30);
    edit(ID_UR, 330, y, 80, 9, true);           /* 9: "/JP4YEF A" is accepted and made "/JP4YEFA" */
    label(L"メッセージ", 410, y, 65);
    edit(ID_MSG, 480, y, 190, 20, false);

    y += 32;
    label(L"マイク", 0, y, 80);
    HWND m = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 85, y, 250, 200, ID_MIC);
    label(L"スピーカー", 335, y, 75);
    HWND sp = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 415, y, 255, 200, ID_SPK);
    SendMessageW(m, CB_ADDSTRING, 0, (LPARAM)L"Windows の既定");
    SendMessageW(sp, CB_ADDSTRING, 0, (LPARAM)L"Windows の既定");
    char name[64];
    wchar_t w[64];
    for (int i = 0; i < mic_device_count(); ++i) {
        if (mic_device_name(i, name, sizeof(name))) {
            MultiByteToWideChar(CP_ACP, 0, name, -1, w, 64);
            SendMessageW(m, CB_ADDSTRING, 0, (LPARAM)w);
        }
    }
    for (UINT i = 0; i < (UINT)waveOutGetNumDevs(); ++i) {
        WAVEOUTCAPSW caps;
        if (waveOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            SendMessageW(sp, CB_ADDSTRING, 0, (LPARAM)caps.szPname);
        }
    }

    y += 32;
    label(L"送信の音量 dB", 0, y, 80);
    edit(ID_TXGAIN, 85, y, 40, 5, false);
    label(L"受信の音量 dB", 130, y, 85);
    edit(ID_RXGAIN, 220, y, 40, 5, false);
    label(L"バッファー ms", 265, y, 80);
    edit(ID_JITTER, 350, y, 45, 5, false);
    add(L"BUTTON", L"受信した交信を WAV で保存（recordings）", BS_AUTOCHECKBOX | WS_TABSTOP, 410, y, 260, 22, ID_SAVEWAV);

    y += 32;
    label(L"無線機", 0, y, 80);
    add(L"BUTTON", L"受信を無線機で鳴らす", BS_AUTOCHECKBOX | WS_TABSTOP, 85, y, 160, 22, ID_RPLAY);
    add(L"BUTTON", L"自分の送信も無線機へ", BS_AUTOCHECKBOX | WS_TABSTOP, 250, y, 160, 22, ID_RMON);
    add(L"BUTTON", L"無線機の送信をリフレクターへ", BS_AUTOCHECKBOX | WS_TABSTOP, 415, y, 255, 22, ID_RNET);

    y += 32;
    label(L"調整（F2）", 0, y, 80);
    edit(ID_TUNE, 85, y, 300, 150, false);
    add(L"STATIC", L"例 7=6,20=1（id=値。空なら既定）", SS_LEFT, 392, y + 3, 280, 18, -1);

    y += 38;
    HWND ptt = add(L"BUTTON", L"送信 PTT (F2)", BS_PUSHBUTTON | WS_TABSTOP, 10, y, 200, 56, ID_PTT);
    SendMessageW(ptt, WM_SETFONT, (WPARAM)s_big, TRUE);
    HWND st = add(L"STATIC", L"未接続", SS_LEFT, 225, y, 445, 26, ID_STATUS);
    SendMessageW(st, WM_SETFONT, (WPARAM)s_big, TRUE);
    add(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 225, y + 32, 445, 20, ID_RXINFO);

    y += 66;
    label(L"マイク", 0, y, 50);
    HWND b1 = add(PROGRESS_CLASSW, L"", PBS_SMOOTH, 55, y + 2, 270, 16, ID_MICBAR);
    label(L"受信", 330, y, 50);
    HWND b2 = add(PROGRESS_CLASSW, L"", PBS_SMOOTH, 385, y + 2, 285, 16, ID_RXBAR);
    SendMessageW(b1, PBM_SETRANGE, 0, MAKELPARAM(0, 60));
    SendMessageW(b2, PBM_SETRANGE, 0, MAKELPARAM(0, 60));
    y += 22;
    add(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 10, y, 660, 18, ID_RADIOSTAT);

    y += 26;
    add(L"STATIC", L"ラストハード", SS_LEFT, 10, y, 200, 18, -1);
    add(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOINTEGRALHEIGHT | LBS_NOSEL, 10, y + 20, 660, 120, ID_HEARD);
    y += 146;
    add(L"STATIC", L"ログ", SS_LEFT, 10, y, 200, 18, -1);
    add(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | WS_HSCROLL | LBS_NOINTEGRALHEIGHT | LBS_NOSEL, 10, y + 20, 660, 150,
        ID_LOG);
    SendMessageW(ctl(ID_LOG), LB_SETHORIZONTALEXTENT, S(1200), 0);
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        s_wnd = h;
        create_controls();
        load_settings();
        update_mode_fields();
        SetTimer(h, ID_TIMER, 100, NULL);
        return 0;
    case WM_TIMER:
        update_status();
        return 0;
    case WM_APP_LOG:
        append_log((const char *)lp);
        free((void *)lp);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == ID_CONNECT) {
            do_connect();
        } else if (LOWORD(wp) == ID_PTT) {
            toggle_ptt();
        } else if (LOWORD(wp) == ID_COMPORT && HIWORD(wp) == CBN_DROPDOWN) {
            fill_ports((HWND)lp);                  /* a cable plugged in since: list it */
        } else if (LOWORD(wp) == ID_MODE && HIWORD(wp) == CBN_SELCHANGE) {
            update_mode_fields();
        }
        return 0;
    case WM_CTLCOLORSTATIC:
        if ((HWND)lp == ctl(ID_STATUS)) {
            engine_status_t st;
            engine_get_status(&st);
            HDC dc = (HDC)wp;
            SetTextColor(dc, st.tx ? RGB(200, 0, 0) : (st.rx ? RGB(0, 120, 0) : GetSysColor(COLOR_WINDOWTEXT)));
            SetBkMode(dc, TRANSPARENT);
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        break;
    case WM_CLOSE:
        if (engine_running()) {
            engine_stop();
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

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    (void)prev;
    (void)cmd;
    SetProcessDPIAware();
    HDC dc = GetDC(NULL);
    s_dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(NULL, dc);
    GetModuleFileNameW(NULL, s_ini, MAX_PATH);
    wchar_t *dot = wcsrchr(s_ini, L'.');
    wcscpy(dot ? dot : s_ini + wcslen(s_ini), L".ini");

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    NONCLIENTMETRICSW ncm;
    memset(&ncm, 0, sizeof(ncm));
    ncm.cbSize = sizeof(ncm);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    s_font = CreateFontIndirectW(&ncm.lfMessageFont);
    LOGFONTW big = ncm.lfMessageFont;
    big.lfHeight = -S(16);
    big.lfWeight = FW_BOLD;
    s_big = CreateFontIndirectW(&big);

    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"dstar_pc";
    wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    RegisterClassW(&wc);
    RECT r = { 0, 0, S(680), S(718) };
    AdjustWindowRect(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    CreateWindowW(L"dstar_pc", L"dstar_pc - D-STAR（ソフトウェア AMBE）", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                  WS_MINIMIZEBOX | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                  NULL, NULL, inst, NULL);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (m.message == WM_KEYDOWN && m.wParam == VK_F2 && !(m.lParam & (1 << 30))) {
            toggle_ptt();                         /* F2 anywhere in the window (key repeat ignored) */
            continue;
        }
        if (IsDialogMessageW(s_wnd, &m)) {        /* Tab between the fields */
            continue;
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
