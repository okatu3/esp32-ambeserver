/* dstar_pc: a software-only D-STAR station for reflectors, with a window (README.md).
 * Settings are kept in dstar_pc.ini next to the program. F2 toggles PTT like the button.
 * Look: a dark theme drawn over the standard Windows controls, after a radio's display - the main window shows a
 * black panel with what we are linked to in green, the connection fields, last heard, the log, the yellow PTT key
 * and the meters; every other setting is in the 設定 window, the encoder tuning in its own (調整). */
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <commctrl.h>
#include <mmsystem.h>
#include <setupapi.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <ctype.h>

#include "audio_win.h"
#include "engine.h"
#include "version.h"
#include "telegram.h"
#include "mic_win.h"

enum {
    ID_NAME = 100, ID_HOST, ID_MODULE, ID_PROTO, ID_CONNECT, ID_MYCALL, ID_SUFFIX, ID_UR, ID_MSG, ID_MIC, ID_SPK,
    ID_TXGAIN, ID_RXGAIN, ID_JITTER, ID_PTT, ID_STATUS, ID_RXINFO, ID_HEARD, ID_LOG,
    ID_SAVEWAV, ID_MODE, ID_COMPORT, ID_RPLAY, ID_RMON, ID_RNET, ID_RADIOSTAT, ID_COMHINT, ID_TUNEBTN, ID_CODER,
    ID_CODERADDR, ID_SETBTN, ID_SETCLOSE, ID_COMPICK, ID_REFLPICK, ID_REFLHINT, ID_URKIND, ID_TGON, ID_TGFILTER,
    ID_TGTOKEN, ID_TGCHAT, ID_TGOWN, ID_TGTEST, ID_TGREMOTE, ID_TGNOCONF, ID_TIMER = 1
};
#define WM_APP_LOG (WM_APP + 1)
#define WM_APP_HOSTS (WM_APP + 2)   /* the list download finished (wp = files fetched) */

static HWND s_wnd, s_set_wnd, s_ctl[64];
static HFONT s_font, s_small, s_val, s_big, s_ptt, s_mono, s_hero;
static int s_dpi = 96;
static wchar_t s_ini[MAX_PATH];
static bool s_connected, s_tx_warned;
static int s_heard_shown = -1;
static char s_heard_top[32];
static char s_tune[256];           /* encoder tuning that differs from the defaults (tuning window) */
static bool s_loading;             /* settings being filled in: no auto-fill, hints or completion */

static int S(int v)
{
    return MulDiv(v, s_dpi, 96);
}

static HWND ctl(int id)
{
    return s_ctl[id - ID_NAME];
}

/* ------------------------------------------------------------------ look: colours, drawing helpers */
/* A radio's display: neutral near-black surfaces, black panels with a thin rim for what the station shows
 * (reflector, log), phosphor green for live values, and one strong colour, the yellow PTT. */
#define C_BG        RGB(0x16, 0x18, 0x1d)
#define C_CARD      RGB(0x1e, 0x20, 0x26)
#define C_PANEL     RGB(0x05, 0x05, 0x06)
#define C_RIM       RGB(0x2c, 0x2f, 0x36)
#define C_FIELD     RGB(0x10, 0x11, 0x15)
#define C_FIELD_OFF RGB(0x19, 0x1b, 0x20)
#define C_TEXT      RGB(0xe4, 0xe6, 0xea)
#define C_LABEL     RGB(0x9a, 0x9e, 0xa8)
#define C_MUTED     RGB(0x6a, 0x6e, 0x78)
#define C_LINE      RGB(0x34, 0x37, 0x3e)
#define C_BTN       RGB(0x24, 0x26, 0x2c)
#define C_BTN_DOWN  RGB(0x32, 0x35, 0x3c)
#define C_BTN_RIM   RGB(0x38, 0x3b, 0x42)
#define C_BTN_TEXT  RGB(0xe4, 0xe6, 0xea)
#define C_GREEN     RGB(0x7d, 0xfc, 0x9a)
#define C_GREEN_DIM RGB(0x5f, 0xc9, 0x7e)
#define C_ON        C_GREEN
#define C_PTT       RGB(0xf2, 0xb7, 0x05)
#define C_PTT_DOWN  RGB(0xd9, 0xa4, 0x04)
#define C_PTT_EDGE  RGB(0xa4, 0x7a, 0x02)
#define C_PTT_TEXT  RGB(0x1a, 0x16, 0x08)
#define C_TX        RGB(0xe5, 0x48, 0x4d)
#define C_TX_EDGE   RGB(0x9c, 0x2a, 0x2e)
#define C_TX_TEXT   RGB(0x2c, 0x07, 0x08)
#define C_TX_LABEL  RGB(0xff, 0x8f, 0x8f)
#define C_RX        C_GREEN
#define C_RX_LABEL  C_GREEN

enum { K_BUTTON = 1, K_PTT, K_TOGGLE };   /* owner-drawn button kinds (property "kind") */

static COLORREF s_cur_bg = C_BG;          /* surface the controls being created sit on */
static HWND s_parent;                     /* window the controls being created go into */

static HBRUSH brush(COLORREF c)
{
    static COLORREF key[24];
    static HBRUSH b[24];
    static int n;
    for (int i = 0; i < n; ++i) {
        if (key[i] == c) {
            return b[i];
        }
    }
    if (n == 24) {
        return (HBRUSH)GetStockObject(BLACK_BRUSH);
    }
    key[n] = c;
    b[n] = CreateSolidBrush(c);
    return b[n++];
}

static void set_color(HWND h, const wchar_t *key, COLORREF c)
{
    SetPropW(h, key, (HANDLE)(INT_PTR)(c + 1));
}

static COLORREF get_color(HWND h, const wchar_t *key, COLORREF def)
{
    INT_PTR v = (INT_PTR)GetPropW(h, key);
    return v ? (COLORREF)(v - 1) : def;
}

/* GDI+ (flat API, loaded at run time) for smooth rounded shapes; plain GDI RoundRect if it is not there. */
static struct {
    bool ok;
    int(WINAPI *from_hdc)(HDC, void **);
    int(WINAPI *smoothing)(void *, int);
    int(WINAPI *pixel_offset)(void *, int);
    int(WINAPI *solid)(DWORD, void **);
    int(WINAPI *path)(int, void **);
    int(WINAPI *arc)(void *, float, float, float, float, float, float);
    int(WINAPI *close)(void *);
    int(WINAPI *fill)(void *, void *, void *);
    int(WINAPI *del_path)(void *);
    int(WINAPI *del_brush)(void *);
    int(WINAPI *del_graphics)(void *);
} gp;

static void gdiplus_init(void)
{
    HMODULE m = LoadLibraryW(L"gdiplus.dll");
    if (!m) {
        return;
    }
    struct { UINT32 version; void *debug; BOOL no_thread, no_codecs; } in = { 1, NULL, FALSE, FALSE };
    int(WINAPI *startup)(ULONG_PTR *, const void *, void *) = (void *)GetProcAddress(m, "GdiplusStartup");
    gp.from_hdc = (void *)GetProcAddress(m, "GdipCreateFromHDC");
    gp.smoothing = (void *)GetProcAddress(m, "GdipSetSmoothingMode");
    gp.pixel_offset = (void *)GetProcAddress(m, "GdipSetPixelOffsetMode");
    gp.solid = (void *)GetProcAddress(m, "GdipCreateSolidFill");
    gp.path = (void *)GetProcAddress(m, "GdipCreatePath");
    gp.arc = (void *)GetProcAddress(m, "GdipAddPathArc");
    gp.close = (void *)GetProcAddress(m, "GdipClosePathFigure");
    gp.fill = (void *)GetProcAddress(m, "GdipFillPath");
    gp.del_path = (void *)GetProcAddress(m, "GdipDeletePath");
    gp.del_brush = (void *)GetProcAddress(m, "GdipDeleteBrush");
    gp.del_graphics = (void *)GetProcAddress(m, "GdipDeleteGraphics");
    ULONG_PTR token;
    gp.ok = startup && gp.from_hdc && gp.smoothing && gp.pixel_offset && gp.solid && gp.path && gp.arc && gp.close &&
            gp.fill && gp.del_path && gp.del_brush && gp.del_graphics && startup(&token, &in, NULL) == 0;
}

/* A filled rectangle with round corners (radius in device pixels; half the height = a pill). */
static void fill_round(HDC dc, RECT r, int rad, COLORREF c)
{
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) {
        return;
    }
    if (rad * 2 > w) rad = w / 2;
    if (rad * 2 > h) rad = h / 2;
    if (gp.ok && rad > 0) {
        void *g = NULL, *b = NULL, *p = NULL;
        if (gp.from_hdc(dc, &g) == 0) {
            gp.smoothing(g, 4);              /* anti-alias */
            gp.pixel_offset(g, 4);           /* half: edges on pixel boundaries */
            gp.solid(0xFF000000u | ((DWORD)GetRValue(c) << 16) | ((DWORD)GetGValue(c) << 8) | GetBValue(c), &b);
            gp.path(0, &p);
            float x = (float)r.left, y = (float)r.top, d = (float)(rad * 2), fw = (float)w, fh = (float)h;
            gp.arc(p, x, y, d, d, 180.0f, 90.0f);
            gp.arc(p, x + fw - d, y, d, d, 270.0f, 90.0f);
            gp.arc(p, x + fw - d, y + fh - d, d, d, 0.0f, 90.0f);
            gp.arc(p, x, y + fh - d, d, d, 90.0f, 90.0f);
            gp.close(p);
            gp.fill(g, b, p);
            gp.del_path(p);
            gp.del_brush(b);
            gp.del_graphics(g);
            return;
        }
    }
    HGDIOBJ ob = SelectObject(dc, brush(c)), op = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, r.left, r.top, r.right + 1, r.bottom + 1, rad * 2, rad * 2);
    SelectObject(dc, ob);
    SelectObject(dc, op);
}

static RECT rect_s(int x, int y, int w, int h)      /* logical (96 dpi) -> device */
{
    RECT r = { S(x), S(y), S(x + w), S(y + h) };
    return r;
}

static void text_at(HDC dc, HFONT f, COLORREF c, int x, int y, int w, int h, const wchar_t *t, UINT fmt)
{
    RECT r = rect_s(x, y, w, h);
    SelectObject(dc, f);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, t, -1, &r, fmt | DT_NOPREFIX | DT_SINGLELINE | DT_END_ELLIPSIS);
}

/* Windows' own dark parts: title bar (DWM), and the dark themes of drop-down lists and scrollbars (uxtheme;
 * ordinals 133/135 are the documented-by-use AllowDarkModeForWindow / SetPreferredAppMode). All optional. */
static HRESULT(WINAPI *s_set_theme)(HWND, LPCWSTR, LPCWSTR);
static BOOL(WINAPI *s_allow_dark)(HWND, BOOL);

static void dark_init(void)
{
    HMODULE ux = LoadLibraryW(L"uxtheme.dll");
    if (!ux) {
        return;
    }
    int(WINAPI *app_mode)(int) = (void *)GetProcAddress(ux, MAKEINTRESOURCEA(135));
    if (app_mode) {
        app_mode(2);                         /* force dark */
    }
    s_allow_dark = (void *)GetProcAddress(ux, MAKEINTRESOURCEA(133));
    s_set_theme = (void *)GetProcAddress(ux, "SetWindowTheme");
}

static void dark_control(HWND c, const wchar_t *theme)
{
    if (s_allow_dark) {
        s_allow_dark(c, TRUE);
    }
    if (s_set_theme) {
        s_set_theme(c, theme, NULL);
    }
}

static void dark_title(HWND h)
{
    HMODULE m = LoadLibraryW(L"dwmapi.dll");
    HRESULT(WINAPI *set)(HWND, DWORD, LPCVOID, DWORD) = m ? (void *)GetProcAddress(m, "DwmSetWindowAttribute") : NULL;
    if (!set) {
        return;
    }
    BOOL on = TRUE;
    if (set(h, 20, &on, sizeof(on)) != S_OK) {   /* DWMWA_USE_IMMERSIVE_DARK_MODE (19 before Windows 10 20H1) */
        set(h, 19, &on, sizeof(on));
    }
    COLORREF cap = C_BG, txt = C_LABEL;
    set(h, 35, &cap, sizeof(cap));               /* caption colour, Windows 11 */
    set(h, 36, &txt, sizeof(txt));
}

/* ------------------------------------------------------------------ controls */
static HWND add(const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id)
{
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), s_parent,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_font, TRUE);
    set_color(c, L"bg", s_cur_bg);
    if (id >= ID_NAME && id - ID_NAME < 64) {
        s_ctl[id - ID_NAME] = c;
    }
    return c;
}

static HWND label(const wchar_t *text, int x, int y, int w)
{
    HWND c = add(L"STATIC", text, SS_LEFT | SS_NOPREFIX, x, y + 7, w, 18, -1);
    set_color(c, L"fg", C_LABEL);
    return c;
}

static HWND note(const wchar_t *text, int x, int y, int w, int h, int id)    /* small muted text */
{
    HWND c = add(L"STATIC", text, SS_LEFT | SS_NOPREFIX, x, y, w, h, id);
    SendMessageW(c, WM_SETFONT, (WPARAM)s_small, TRUE);
    set_color(c, L"fg", C_MUTED);
    return c;
}

/* An input field: a borderless edit inside a rounded box the parent paints (property "field"). */
static HWND field(int id, int x, int y, int w, int maxlen, bool upper, bool right)
{
    HWND e = add(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | (upper ? ES_UPPERCASE : 0) | (right ? ES_RIGHT : 0),
                 x + 9, y + 7, w - 18, 18, id);
    SendMessageW(e, EM_SETLIMITTEXT, maxlen, 0);
    SetPropW(e, L"field", (HANDLE)1);
    return e;
}

/* Drop-downs paint their face themselves (a rounded field and a chevron); the list uses Windows' dark theme. */
static LRESULT CALLBACK combo_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data)
{
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        FillRect(dc, &rc, brush(get_color(h, L"bg", C_BG)));
        bool en = IsWindowEnabled(h);
        fill_round(dc, rc, S(8), en ? C_FIELD : C_FIELD_OFF);
        int cx = rc.right - S(16), cy = (rc.top + rc.bottom) / 2;
        HPEN pen = CreatePen(PS_SOLID, S(2) > 1 ? S(2) - 1 : 1, en ? C_LABEL : C_MUTED);
        HGDIOBJ op = SelectObject(dc, pen);
        POINT v[3] = { { cx - S(4), cy - S(2) }, { cx, cy + S(2) }, { cx + S(4), cy - S(2) } };
        Polyline(dc, v, 3);
        SelectObject(dc, op);
        DeleteObject(pen);
        if ((GetWindowLongW(h, GWL_STYLE) & 3) == CBS_DROPDOWNLIST) {
            wchar_t t[300];
            GetWindowTextW(h, t, 300);
            if (!t[0] && GetPropW(h, L"ph")) {
                wcscpy(t, (const wchar_t *)GetPropW(h, L"ph"));   /* e.g. the fixed UR outside RS-MS3W mode */
            }
            RECT tr = rc;
            tr.left += S(10);
            tr.right -= S(30);
            SelectObject(dc, (HFONT)SendMessageW(h, WM_GETFONT, 0, 0));
            SetTextColor(dc, en ? C_TEXT : C_MUTED);
            SetBkMode(dc, TRANSPARENT);
            DrawTextW(dc, t, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
        EndPaint(h, &ps);
        return 0;
    }
    LRESULT r = DefSubclassProc(h, msg, wp, lp);
    /* the control also draws its face directly on these; paint ours over it */
    if (msg == WM_ENABLE || msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == CB_SETCURSEL || msg == WM_KEYDOWN ||
        msg == WM_CHAR || msg == WM_MOUSEWHEEL || msg == WM_LBUTTONUP || msg == WM_CAPTURECHANGED || msg == WM_SETTEXT) {
        InvalidateRect(h, NULL, FALSE);
    }
    return r;
}

static HWND combo(int id, int x, int y, int w, DWORD style)
{
    HWND c = add(L"COMBOBOX", L"", style | WS_TABSTOP | WS_VSCROLL, x, y, w, 260, id);
    dark_control(c, L"DarkMode_CFD");                       /* (first: a theme change resets the heights) */
    SendMessageW(c, CB_SETITEMHEIGHT, (WPARAM)-1, S(30));   /* face as tall as a field box (32) */
    SendMessageW(c, CB_SETITEMHEIGHT, 0, S(22));
    SetWindowSubclass(c, combo_proc, 1, 0);
    return c;
}

static HWND button(int id, const wchar_t *text, int kind, int x, int y, int w, int h)
{
    HWND b = add(L"BUTTON", text, BS_OWNERDRAW | WS_TABSTOP, x, y, w, h, id);
    SetPropW(b, L"kind", (HANDLE)(INT_PTR)kind);
    return b;
}

static HWND toggle(int id, const wchar_t *text, int x, int y, int w)
{
    return button(id, text, K_TOGGLE, x, y, w, 26);
}

static bool tg_get(HWND b)
{
    return GetPropW(b, L"on") != NULL;
}

static void tg_set(HWND b, bool on)
{
    if (on) {
        SetPropW(b, L"on", (HANDLE)1);
    } else {
        RemovePropW(b, L"on");
    }
    InvalidateRect(b, NULL, FALSE);
}

/* Owner-drawn buttons: pills (K_BUTTON), the PTT (yellow, red while sending) and toggle switches. */
static bool draw_item(const DRAWITEMSTRUCT *d)
{
    if (d->CtlType == ODT_LISTBOX) {           /* rows "name<tab>host<tab>protocols", the selection a soft band */
        if (d->itemID == (UINT)-1) {
            return true;
        }
        HDC dc = d->hDC;
        RECT r = d->rcItem;
        FillRect(dc, &r, brush(get_color(d->hwndItem, L"bg", C_CARD)));
        if (d->itemState & ODS_SELECTED) {
            RECT band = r;
            InflateRect(&band, -S(4), -S(1));
            fill_round(dc, band, S(7), C_BTN_DOWN);
        }
        wchar_t t[200];
        SendMessageW(d->hwndItem, LB_GETTEXT, d->itemID, (LPARAM)t);
        SelectObject(dc, (HFONT)SendMessageW(d->hwndItem, WM_GETFONT, 0, 0));
        SetBkMode(dc, TRANSPARENT);
        static const int COL_REFL[3] = { 14, 112, 330 }, COL_RPT[3] = { 14, 100, 396 };
        const int *COL = GetPropW(d->hwndItem, L"wide2") ? COL_RPT : COL_REFL;
        wchar_t *s = t;
        for (int c = 0; c < 3 && s; ++c) {
            wchar_t *tab = wcschr(s, L'\t');
            if (tab) {
                *tab = 0;
            }
            RECT cr = r;
            cr.left = r.left + S(COL[c]);
            SetTextColor(dc, c == 0 ? C_TEXT : C_LABEL);
            DrawTextW(dc, s, -1, &cr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
            s = tab ? tab + 1 : NULL;
        }
        return true;
    }
    if (d->CtlType != ODT_BUTTON) {
        return false;
    }
    HWND b = d->hwndItem;
    int kind = (int)(INT_PTR)GetPropW(b, L"kind");
    RECT r = d->rcItem;
    HDC dc = d->hDC;
    FillRect(dc, &r, brush(get_color(b, L"bg", C_BG)));
    bool en = IsWindowEnabled(b), down = (d->itemState & ODS_SELECTED) != 0;
    bool focus = (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT);
    wchar_t t[120];
    GetWindowTextW(b, t, 120);
    SelectObject(dc, (HFONT)SendMessageW(b, WM_GETFONT, 0, 0));
    SetBkMode(dc, TRANSPARENT);
    if (kind == K_TOGGLE) {
        bool on = tg_get(b);
        int th = S(18), tw = S(34), ty = (r.top + r.bottom - th) / 2;
        RECT track = { r.left, ty, r.left + tw, ty + th };
        fill_round(dc, track, th / 2, !en ? C_FIELD_OFF : (on ? C_ON : C_FIELD));
        int k = th - S(6), kx = on ? track.right - S(3) - k : track.left + S(3);
        RECT knob = { kx, ty + S(3), kx + k, ty + S(3) + k };
        fill_round(dc, knob, k / 2, !en ? C_MUTED : (on ? C_CARD : C_LABEL));
        RECT tr = r;
        tr.left += tw + S(10);
        SetTextColor(dc, en ? (focus ? C_ON : C_TEXT) : C_MUTED);
        DrawTextW(dc, t, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        return true;
    }
    if (kind == K_PTT) {                       /* a key: the pill stands on a darker edge and sinks when pressed */
        bool tx = GetPropW(b, L"tx") != NULL;
        COLORREF fill = !en ? C_BTN : (tx ? C_TX : (down ? C_PTT_DOWN : C_PTT));
        COLORREF edge = !en ? C_FIELD : (tx ? C_TX_EDGE : C_PTT_EDGE);
        int depth = S(6), sink = down && en ? S(3) : 0;
        RECT base = r, top = r;
        base.top += depth;
        top.top += sink;
        top.bottom -= depth - sink;
        fill_round(dc, base, (base.bottom - base.top) / 2, edge);
        fill_round(dc, top, (top.bottom - top.top) / 2, fill);
        SetTextColor(dc, !en ? C_MUTED : (tx ? C_TX_TEXT : C_PTT_TEXT));
        DrawTextW(dc, t, -1, &top, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        return true;
    }
    RECT in = r;                               /* a flat key with a thin rim */
    InflateRect(&in, -1, -1);
    fill_round(dc, r, S(7), focus ? C_GREEN_DIM : C_BTN_RIM);
    fill_round(dc, in, S(6), down ? C_BTN_DOWN : C_BTN);
    SetTextColor(dc, en ? C_BTN_TEXT : C_MUTED);
    DrawTextW(dc, t, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    return true;
}

static COLORREF status_color(void);

/* Text colours and backgrounds of statics, edits and lists (they ask their parent with WM_CTLCOLOR*). */
static LRESULT ctl_color(UINT msg, HDC dc, HWND c)
{
    wchar_t cls[16];
    GetClassNameW(c, cls, 16);
    if (msg == WM_CTLCOLORLISTBOX) {
        COLORREF bg = get_color(c, L"bg", C_FIELD);
        if (!GetPropW(c, L"bg")) {
            bg = C_FIELD;                        /* a drop-down's list */
        }
        SetTextColor(dc, get_color(c, L"fg", C_TEXT));
        SetBkColor(dc, bg);
        return (LRESULT)brush(bg);
    }
    if (!_wcsicmp(cls, L"Edit")) {
        HWND owner = GetPropW(c, L"field") ? c : GetParent(c);   /* the edit inside a COM drop-down */
        bool en = IsWindowEnabled(owner);
        COLORREF bg = en ? C_FIELD : C_FIELD_OFF;
        SetTextColor(dc, en ? C_TEXT : C_MUTED);
        SetBkColor(dc, bg);
        return (LRESULT)brush(bg);
    }
    COLORREF bg = get_color(c, L"bg", C_BG), fg = get_color(c, L"fg", C_TEXT);
    if (s_wnd && c == ctl(ID_STATUS)) {
        fg = status_color();
    }
    SetTextColor(dc, IsWindowEnabled(c) ? fg : C_MUTED);
    SetBkColor(dc, bg);
    return (LRESULT)brush(bg);
}

typedef struct {
    RECT cards[8];                           /* logical */
    const wchar_t *titles[8];
    int n;
    bool panel[8];                           /* a black panel with a rim instead of a card */
} card_set_t;

/* Background, cards and the rounded boxes behind the input fields of a window. */
static void paint_surface(HWND h, HDC dc, const card_set_t *cs)
{
    RECT rc;
    GetClientRect(h, &rc);
    FillRect(dc, &rc, brush(C_BG));
    for (int i = 0; cs && i < cs->n; ++i) {
        RECT r = rect_s(cs->cards[i].left, cs->cards[i].top, cs->cards[i].right - cs->cards[i].left,
                        cs->cards[i].bottom - cs->cards[i].top);
        if (cs->panel[i]) {
            RECT in = r;
            InflateRect(&in, -1, -1);
            fill_round(dc, r, S(12), C_RIM);
            fill_round(dc, in, S(11), C_PANEL);
        } else {
            fill_round(dc, r, S(12), C_CARD);
        }
        if (cs->titles[i]) {
            text_at(dc, s_small, C_LABEL, cs->cards[i].left + 16, cs->cards[i].top + 10, 300, 18, cs->titles[i], 0);
        }
    }
    for (HWND c = GetWindow(h, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        if (!GetPropW(c, L"field") || !IsWindowVisible(c)) {
            continue;
        }
        RECT r;
        GetWindowRect(c, &r);
        MapWindowPoints(NULL, h, (POINT *)&r, 2);
        InflateRect(&r, S(9), S(7));
        fill_round(dc, r, S(8), IsWindowEnabled(c) ? C_FIELD : C_FIELD_OFF);
    }
}

/* WM_PAINT through a memory bitmap (no flicker); extra() draws the window's own parts. */
static void paint_buffered(HWND h, const card_set_t *cs, void (*extra)(HDC dc))
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(mem, bmp);
    paint_surface(h, mem, cs);
    if (extra) {
        extra(mem);
    }
    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(h, &ps);
}

/* Messages every themed window handles the same way; true if handled (*res is the result). */
static bool theme_message(HWND h, UINT msg, WPARAM wp, LPARAM lp, LRESULT *res)
{
    switch (msg) {
    case WM_ERASEBKGND:
        *res = 1;
        return true;
    case WM_DRAWITEM:
        *res = draw_item((const DRAWITEMSTRUCT *)lp);
        return true;
    case WM_MEASUREITEM:
        ((MEASUREITEMSTRUCT *)lp)->itemHeight = S(28);
        *res = TRUE;
        return true;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        *res = ctl_color(msg, (HDC)wp, (HWND)lp);
        return true;
    case WM_COMMAND:
        if ((HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == CBN_CLOSEUP) && lp) {
            InvalidateRect((HWND)lp, NULL, FALSE);   /* a drop-down's face after choosing */
        }
        if ((HIWORD(wp) == BN_CLICKED || HIWORD(wp) == BN_DOUBLECLICKED) && lp &&
            (INT_PTR)GetPropW((HWND)lp, L"kind") == K_TOGGLE) {
            tg_set((HWND)lp, !tg_get((HWND)lp));
        }
        return false;                         /* the window still acts on the command */
    }
    return false;
}

static HWND make_window(const wchar_t *cls, WNDPROC proc, const wchar_t *title, DWORD style, int w, int h,
                        HWND owner, int x, int y)
{
    static wchar_t done[4][32];
    bool known = false;
    for (int i = 0; i < 4; ++i) {
        known = known || !wcscmp(done[i], cls);
    }
    if (!known) {
        WNDCLASSW wc = { 0 };
        wc.lpfnWndProc = proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = brush(C_BG);
        wc.lpszClassName = cls;
        wc.hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1));
        RegisterClassW(&wc);
        for (int i = 0; i < 4; ++i) {
            if (!done[i][0]) {
                wcscpy(done[i], cls);
                break;
            }
        }
    }
    RECT r = { 0, 0, S(w), S(h) };
    AdjustWindowRect(&r, style, FALSE);
    HWND wnd = CreateWindowW(cls, title, style | WS_CLIPCHILDREN, x, y, r.right - r.left, r.bottom - r.top, owner, NULL,
                             GetModuleHandleW(NULL), NULL);
    dark_title(wnd);
    return wnd;
}

/* Next to the main window if there is room, else on the other side, else inside the work area. */
static void place_beside(HWND w)
{
    RECT mr, wr, work;
    GetWindowRect(s_wnd, &mr);
    GetWindowRect(w, &wr);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    int x = mr.right + ww <= work.right ? mr.right : (mr.left - ww >= work.left ? mr.left - ww : work.right - ww);
    int y = mr.top + wh <= work.bottom ? mr.top : work.bottom - wh;
    SetWindowPos(w, NULL, x < work.left ? work.left : x, y < work.top ? work.top : y, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* ------------------------------------------------------------------ COM ports */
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

/* The COM field: typed, or picked from a menu of the ports present now (「一覧」). Only the first word (COM15) is used. */
static void port_box(int id, int x, int y, int w)
{
    field(id, x, y, w - 62, 300, false, false);
    button(ID_COMPICK, L"一覧", K_BUTTON, x + w - 54, y + 1, 54, 30);
}

static void pick_port(void)
{
    static wchar_t items[MAX_PORTS][300];
    int n = list_ports(items);
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < n; ++i) {
        AppendMenuW(m, MF_STRING, 1 + i, items[i]);
    }
    if (!n) {
        AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"COM ポートが見つかりません");
    }
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 999, L"なし（空にする）");
    RECT r;
    GetWindowRect(ctl(ID_COMPICK), &r);
    SetForegroundWindow(s_wnd);                  /* a menu of a window that is not in front closes at once */
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, r.left, r.bottom + S(4), 0, s_wnd, NULL);
    DestroyMenu(m);
    if (cmd == 999) {
        SetWindowTextW(ctl(ID_COMPORT), L"");
    } else if (cmd > 0 && cmd <= n) {
        SetWindowTextW(ctl(ID_COMPORT), items[cmd - 1]);
    }
}

/* One COM field serves every mode: in RS-MS3W mode it is our end of the com0com pair (COM21), in the other modes
 * the real radio (COM15; empty in reflector mode = no radio). Each mode's last choice is kept and shown again. */
static wchar_t s_port_rs[300], s_port_radio[300];
static LRESULT s_mode_shown = -1;
/* UR: only RS-MS3W (JARL network, terminal mode) chooses a destination - a repeater ("/JP4YEFA", gate crossing) or a
 * station (its callsign, callsign routing: the network finds the repeater or terminal it last used). Terminal mode has
 * no local (山かけ) QSO, so CQCQCQ does not exist there. Reflector and local mode always send CQCQCQ. */
static wchar_t s_ur_rs[32];
static int s_ur_kind;                          /* 0 = repeater, 1 = station */

static void sync_port_field(void)               /* the field's text -> the variable of the mode it shows */
{
    if (s_mode_shown == 1) {
        GetWindowTextW(ctl(ID_UR), s_ur_rs, 32);
        LRESULT k = SendMessageW(ctl(ID_URKIND), CB_GETCURSEL, 0, 0);
        s_ur_kind = k == 1 ? 1 : 0;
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

static void ini_put_int(const wchar_t *key, int v)
{
    wchar_t b[16];
    swprintf(b, 16, L"%d", v);
    WritePrivateProfileStringW(L"station", key, b, s_ini);
}

static void load_settings(void)
{
    GetPrivateProfileStringW(L"station", L"com_port", L"COM21", s_port_rs, 300, s_ini);
    GetPrivateProfileStringW(L"station", L"radio_port", L"", s_port_radio, 300, s_ini);
    {
        wchar_t w[256];
        GetPrivateProfileStringW(L"station", L"tune", L"", w, 256, s_ini);
        WideCharToMultiByte(CP_ACP, 0, w, -1, s_tune, sizeof(s_tune), NULL, NULL);
    }
    tg_set(ctl(ID_RPLAY), GetPrivateProfileIntW(L"station", L"radio_play", 1, s_ini) != 0);
    tg_set(ctl(ID_RMON), GetPrivateProfileIntW(L"station", L"radio_monitor", 0, s_ini) != 0);
    tg_set(ctl(ID_RNET), GetPrivateProfileIntW(L"station", L"radio_net", 1, s_ini) != 0);
    ini_get(L"reflector", L"XLX745", ID_NAME);
    ini_get(L"host", L"131.129.105.238", ID_HOST);
    ini_get(L"module", L"P", ID_MODULE);
    ini_get(L"mycall", L"", ID_MYCALL);
    ini_get(L"suffix", L"", ID_SUFFIX);
    GetPrivateProfileStringW(L"station", L"ur", L"", s_ur_rs, 32, s_ini);
    if (!_wcsicmp(s_ur_rs, L"CQCQCQ")) {
        s_ur_rs[0] = 0;                        /* (no CQCQCQ in terminal mode) */
    }
    s_ur_kind = GetPrivateProfileIntW(L"station", L"ur_kind", s_ur_rs[0] && s_ur_rs[0] != L'/' ? 1 : 0, s_ini) == 1;
    ini_get(L"message", L"", ID_MSG);
    ini_get(L"tx_gain_db", L"3", ID_TXGAIN);
    ini_get(L"rx_gain_db", L"0", ID_RXGAIN);
    ini_get(L"jitter_ms", L"300", ID_JITTER);
    ini_get(L"encoder_addr", L"192.168.0.100", ID_CODERADDR);
    SendMessageW(ctl(ID_CODER), CB_SETCURSEL, GetPrivateProfileIntW(L"station", L"encoder", 0, s_ini) != 0, 0);
    SendMessageW(ctl(ID_PROTO), CB_SETCURSEL, GetPrivateProfileIntW(L"station", L"protocol", 0, s_ini), 0);
    SendMessageW(ctl(ID_MODE), CB_SETCURSEL, GetPrivateProfileIntW(L"station", L"mode", 0, s_ini), 0);
    SendMessageW(ctl(ID_MIC), CB_SETCURSEL, GetPrivateProfileIntW(L"station", L"mic", -1, s_ini) + 1, 0);
    SendMessageW(ctl(ID_SPK), CB_SETCURSEL, GetPrivateProfileIntW(L"station", L"speaker", -1, s_ini) + 1, 0);
    tg_set(ctl(ID_SAVEWAV), GetPrivateProfileIntW(L"station", L"save_wav", 0, s_ini) != 0);
    tg_set(ctl(ID_TGON), GetPrivateProfileIntW(L"telegram", L"on", 0, s_ini) != 0);
    tg_set(ctl(ID_TGOWN), GetPrivateProfileIntW(L"telegram", L"own_tx", 0, s_ini) != 0);
    tg_set(ctl(ID_TGREMOTE), GetPrivateProfileIntW(L"telegram", L"remote", 0, s_ini) != 0);
    tg_set(ctl(ID_TGNOCONF), GetPrivateProfileIntW(L"telegram", L"no_confirm", 0, s_ini) != 0);
    SendMessageW(ctl(ID_TGFILTER), CB_SETCURSEL, GetPrivateProfileIntW(L"telegram", L"to_me_only", 0, s_ini) != 0, 0);
    {
        wchar_t w[130];
        GetPrivateProfileStringW(L"telegram", L"token", L"", w, 130, s_ini);
        SetWindowTextW(ctl(ID_TGTOKEN), w);
        GetPrivateProfileStringW(L"telegram", L"chat_id", L"", w, 130, s_ini);
        SetWindowTextW(ctl(ID_TGCHAT), w);
    }
}

static void save_settings(void)
{
    sync_port_field();
    WritePrivateProfileStringW(L"station", L"com_port", s_port_rs, s_ini);
    WritePrivateProfileStringW(L"station", L"radio_port", s_port_radio, s_ini);
    ini_put_int(L"radio_play", tg_get(ctl(ID_RPLAY)));
    ini_put_int(L"radio_monitor", tg_get(ctl(ID_RMON)));
    ini_put_int(L"radio_net", tg_get(ctl(ID_RNET)));
    ini_put(L"reflector", ID_NAME);
    ini_put(L"host", ID_HOST);
    ini_put(L"module", ID_MODULE);
    ini_put(L"mycall", ID_MYCALL);
    ini_put(L"suffix", ID_SUFFIX);
    WritePrivateProfileStringW(L"station", L"ur", s_ur_rs, s_ini);   /* (sync_port_field took the field) */
    ini_put_int(L"ur_kind", s_ur_kind);
    ini_put(L"message", ID_MSG);
    ini_put(L"tx_gain_db", ID_TXGAIN);
    ini_put(L"rx_gain_db", ID_RXGAIN);
    ini_put(L"jitter_ms", ID_JITTER);
    ini_put(L"encoder_addr", ID_CODERADDR);
    ini_put_int(L"encoder", SendMessageW(ctl(ID_CODER), CB_GETCURSEL, 0, 0) == 1);
    ini_put_int(L"protocol", (int)SendMessageW(ctl(ID_PROTO), CB_GETCURSEL, 0, 0));
    ini_put_int(L"mode", (int)SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0));
    ini_put_int(L"mic", (int)SendMessageW(ctl(ID_MIC), CB_GETCURSEL, 0, 0) - 1);
    ini_put_int(L"speaker", (int)SendMessageW(ctl(ID_SPK), CB_GETCURSEL, 0, 0) - 1);
    ini_put_int(L"save_wav", tg_get(ctl(ID_SAVEWAV)));
    {
        wchar_t w[130];
        WritePrivateProfileStringW(L"telegram", L"on", tg_get(ctl(ID_TGON)) ? L"1" : L"0", s_ini);
        WritePrivateProfileStringW(L"telegram", L"own_tx", tg_get(ctl(ID_TGOWN)) ? L"1" : L"0", s_ini);
        WritePrivateProfileStringW(L"telegram", L"remote", tg_get(ctl(ID_TGREMOTE)) ? L"1" : L"0", s_ini);
        WritePrivateProfileStringW(L"telegram", L"no_confirm", tg_get(ctl(ID_TGNOCONF)) ? L"1" : L"0", s_ini);
        WritePrivateProfileStringW(L"telegram", L"to_me_only",
                                   SendMessageW(ctl(ID_TGFILTER), CB_GETCURSEL, 0, 0) == 1 ? L"1" : L"0", s_ini);
        GetWindowTextW(ctl(ID_TGTOKEN), w, 130);
        WritePrivateProfileStringW(L"telegram", L"token", w, s_ini);
        GetWindowTextW(ctl(ID_TGCHAT), w, 130);
        WritePrivateProfileStringW(L"telegram", L"chat_id", w, s_ini);
    }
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

/* ------------------------------------------------------------------ log */
static void append_logw(const wchar_t *w)
{
    HWND lb = ctl(ID_LOG);
    if (SendMessageW(lb, LB_GETCOUNT, 0, 0) > 500) {
        SendMessageW(lb, LB_DELETESTRING, 0, 0);
    }
    LRESULT i = SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)w);
    SendMessageW(lb, LB_SETTOPINDEX, i, 0);
    static int widest;                       /* a bar to scroll sideways only once a line is wider than the panel */
    HDC dc = GetDC(lb);
    HGDIOBJ old = SelectObject(dc, (HFONT)SendMessageW(lb, WM_GETFONT, 0, 0));
    SIZE sz = { 0, 0 };
    GetTextExtentPoint32W(dc, w, (int)wcslen(w), &sz);
    SelectObject(dc, old);
    ReleaseDC(lb, dc);
    if (sz.cx + S(12) > widest) {
        widest = sz.cx + S(12);
        SendMessageW(lb, LB_SETHORIZONTALEXTENT, (WPARAM)widest, 0);
    }
}

static void append_log(const char *line)   /* the engine's lines (ANSI) */
{
    wchar_t w[600];
    MultiByteToWideChar(CP_ACP, 0, line, -1, w, 600);
    append_logw(w);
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

/* ------------------------------------------------------------------ main window: layout and summary */
/* Logical layout (96 dpi units), 960 x 600 (fits a 1080-line screen at 150 %):
 *   header  name and version; 設定, 接続 / 切断
 *   left    the display panel (what we are linked to), the connection fields in two cards with their hint line,
 *           the log, the PTT key with the status beside it
 *   right   the station card (callsign, radio, encoder; click = 設定), the level card (meters, under them last
 *           heard and the details of the station), the radio's state */
#define MAIN_W   960
#define MAIN_H   600
static const RECT HERO_R = { 18, 68, 657, 210 };
static const RECT FORM_R = { 18, 224, 325, 384 }, CONN_R = { 339, 224, 657, 384 };
static const RECT LOG_R = { 18, 410, 657, 492 };
static const RECT HEARD_R = { 672, 288, 942, 426 };   /* inside the level card, under the meters */
static const RECT INFO_R = { 672, 68, 942, 172 }, LEVEL_R = { 672, 186, 942, 522 };
/* The LIST button stands right after the word it belongs to: リフレクター (the reflector list) or, with RS-MS3W,
 * UR（宛先） (the JARL repeaters as destinations). */
#define LIST_X       116
#define LIST_Y_REFL  (224 + 12 + 3)
#define LIST_Y_UR    (224 + 12 + 3 + 3 * 36)
static const RECT METER_R = { 688, 224, 926, 276 };
static card_set_t s_main_cards = {
    { { 18, 68, 657, 210 }, { 18, 224, 325, 384 }, { 339, 224, 657, 384 }, { 18, 410, 657, 492 },
      { 672, 68, 942, 172 }, { 672, 186, 942, 522 } },
    { NULL }, 6, { true, false, false, true, false, false } };

typedef struct {
    bool live;                               /* connected: the panel is lit */
    wchar_t label[16], title[80], sub[160];  /* the display panel */
    wchar_t row[3][80];                      /* station card: callsign, radio, encoder */
    wchar_t detail[4][220];                  /* level card: message, radio options, Telegram, tuning */
} summary_t;
static summary_t s_sum;
static int s_mic_pos, s_rx_pos;            /* meters, 0..60 */

/* What the running connection is (set by 接続): the status and title show this, not the fields edited since. */
static struct {
    LRESULT mode;
    char name[16], mod[4], port[16], ur[16], proto[8], host[128];
} s_live;

static void make_summary(summary_t *s)
{
    memset(s, 0, sizeof(*s));
    LRESULT mi = SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0);
    wchar_t name[32], host[128], mod[8], call[16], sfx[8], ur[16], port[300], addr[80], proto[16], msg[32];
    GetWindowTextW(ctl(ID_NAME), name, 32);
    GetWindowTextW(ctl(ID_HOST), host, 128);
    GetWindowTextW(ctl(ID_MODULE), mod, 8);
    GetWindowTextW(ctl(ID_MYCALL), call, 16);
    GetWindowTextW(ctl(ID_SUFFIX), sfx, 8);
    GetWindowTextW(ctl(ID_UR), ur, 16);
    GetWindowTextW(ctl(ID_COMPORT), port, 300);
    GetWindowTextW(ctl(ID_CODERADDR), addr, 80);
    GetWindowTextW(ctl(ID_PROTO), proto, 16);
    GetWindowTextW(ctl(ID_MSG), msg, 32);
    wchar_t *sp = wcschr(port, L' ');
    if (sp) {
        *sp = 0;                                 /* "COM15  USB Serial Port" -> "COM15" */
    }
    s->live = s_connected;
    LRESULT shown = s_connected ? s_live.mode : mi;
    wcscpy(s->label, shown == 1 ? L"RS-MS3W" : (shown == 2 ? L"LOCAL" : L"REFLECTOR"));
    if (s_connected) {                           /* the running connection */
        if (s_live.mode == 1) {
            swprintf(s->title, 80, L"%hs", s_live.ur[0] ? s_live.ur : "CQCQCQ");
            swprintf(s->sub, 160, L"接続中  ·  JARL 網・ターミナルモード  ·  %hs", s_live.port);
        } else if (s_live.mode == 2) {
            swprintf(s->title, 80, L"%hs", s_live.port);
            swprintf(s->sub, 160, L"接続中  ·  ネットなし、無線機とだけ");
        } else {
            swprintf(s->title, 80, L"%hs %hs", s_live.name, s_live.mod);
            swprintf(s->sub, 160, L"接続中  ·  %hs  ·  %hs", s_live.proto, s_live.host);
        }
    } else if (mi == 1) {
        swprintf(s->title, 80, L"%ls", ur[0] ? ur : L"CQCQCQ");
        swprintf(s->sub, 160, L"未接続  ·  JARL 網・ターミナルモード  ·  %ls", port[0] ? port : L"COM なし");
    } else if (mi == 2) {
        swprintf(s->title, 80, L"%ls", port[0] ? port : L"------");
        swprintf(s->sub, 160, L"未接続  ·  ネットなし、無線機とだけ%ls", port[0] ? L"" : L"  ·  無線機なし");
    } else {
        swprintf(s->title, 80, L"%ls %ls", name[0] ? name : L"------", mod);
        swprintf(s->sub, 160, L"未接続  ·  %ls  ·  %ls", proto, host[0] ? host : L"ホスト未設定");
    }
    swprintf(s->row[0], 80, L"%ls%ls%ls", call[0] ? call : L"未設定", sfx[0] ? L" / " : L"", sfx);
    if (mi == 1) {
        swprintf(s->row[1], 80, L"RS-MS3W が相手");
    } else {
        swprintf(s->row[1], 80, L"%ls", port[0] ? port : L"使わない");
    }
    swprintf(s->row[2], 80, L"%ls", SendMessageW(ctl(ID_CODER), CB_GETCURSEL, 0, 0) == 1 ? addr : L"内蔵（この PC）");

    if (msg[0]) {
        swprintf(s->detail[0], 220, L"メッセージ  %ls", msg);
    }
    if (mi == 1) {
        swprintf(s->detail[1], 220, L"無線機  この PC が RS-MS3W の無線機の役");
    } else if (port[0] && mi == 2) {
        swprintf(s->detail[1], 220, L"無線機  送受信とも無線機と");
    } else if (port[0]) {
        bool play = tg_get(ctl(ID_RPLAY)), mon = tg_get(ctl(ID_RMON)), net = tg_get(ctl(ID_RNET));
        swprintf(s->detail[1], 220, L"無線機  %ls%ls%ls%ls", play ? L"受信を鳴らす　" : L"", mon ? L"自分の送信も　" : L"",
                 net ? L"送信をリフレクターへ" : L"", play || mon || net ? L"" : L"つなぐだけ");
    }
    swprintf(s->detail[3], 220, L"調整  %ls%hs", s_tune[0] ? L"既定から変更  " : L"既定のまま", s_tune);   /* (ASCII) */
    if (tg_get(ctl(ID_TGON)) || tg_get(ctl(ID_TGREMOTE))) {
        swprintf(s->detail[2], 220, L"Telegram  %ls%ls",
                 !tg_get(ctl(ID_TGON)) ? L""
                 : SendMessageW(ctl(ID_TGFILTER), CB_GETCURSEL, 0, 0) == 1 ? L"交信を送る（自分あて）　" : L"交信を送る　",
                 tg_get(ctl(ID_TGREMOTE)) ? L"スマホから送信" : L"");
    }
}

/* Small capitals with wide letter spacing: the panel and card headings. */
static void caps_at(HDC dc, COLORREF c, int x, int y, int w, const wchar_t *t)
{
    int old = SetTextCharacterExtra(dc, S(3));
    text_at(dc, s_small, c, x, y, w, 18, t, 0);
    SetTextCharacterExtra(dc, old);
}

/* The display's big line: lit (green with a halo) while connected, dark otherwise. The halo is the text drawn
 * in three darkening rings around its place. */
static void hero_text(HDC dc, bool lit, int x, int y, int w, int h, const wchar_t *t)
{
    static const signed char DIR[12][2] = { { 10, 0 }, { 9, 5 }, { 5, 9 }, { 0, 10 }, { -5, 9 }, { -9, 5 },
                                            { -10, 0 }, { -9, -5 }, { -5, -9 }, { 0, -10 }, { 5, -9 }, { 9, -5 } };
    static const COLORREF RING[3] = { RGB(0x08, 0x1c, 0x10), RGB(0x10, 0x36, 0x1d), RGB(0x1d, 0x5c, 0x32) };
    static const int RADIUS[3] = { 50, 32, 15 };       /* tenths of a logical pixel */
    RECT r = rect_s(x, y, w, h);
    SelectObject(dc, s_hero);
    SetBkMode(dc, TRANSPARENT);
    UINT fmt = DT_NOPREFIX | DT_SINGLELINE | DT_END_ELLIPSIS | DT_VCENTER;
    for (int ring = 0; lit && ring < 3; ++ring) {
        SetTextColor(dc, RING[ring]);
        for (int i = 0; i < 12; ++i) {
            RECT o = r;
            OffsetRect(&o, MulDiv(DIR[i][0] * RADIUS[ring], s_dpi, 9600), MulDiv(DIR[i][1] * RADIUS[ring], s_dpi, 9600));
            DrawTextW(dc, t, -1, &o, fmt);
        }
    }
    SetTextColor(dc, lit ? C_GREEN : C_MUTED);
    DrawTextW(dc, t, -1, &r, fmt);
}

/* A level bar in four segments (the gaps are marks on the scale), lit from the left up to pos (0..60). */
static void meter_bar(HDC dc, int x, int y, int w, int pos, COLORREF lit)
{
    static const int EDGE[5] = { 0, 36, 60, 73, 100 };
    int fill = w * pos / 60;
    for (int i = 0; i < 4; ++i) {
        int a = w * EDGE[i] / 100, b = w * EDGE[i + 1] / 100 - (i < 3 ? 2 : 0);
        fill_round(dc, rect_s(x + a, y, b - a, 6), S(2), C_LINE);
        if (fill > a + 2) {
            fill_round(dc, rect_s(x + a, y, (fill < b ? fill : b) - a, 6), S(2), lit);
        }
    }
}

static void main_extra(HDC dc)
{
    static const wchar_t *const LAB[3] = { L"自局", L"無線機", L"符号化" };
    /* header */
    caps_at(dc, C_LABEL, 18, 29, 70, L"D-STAR");
    text_at(dc, s_val, C_TEXT, 92, 26, 70, 22, L"dstar_pc", DT_VCENTER);
    text_at(dc, s_small, C_MUTED, 160, 29, 400, 18, L"ソフトウェア AMBE   ·   " DSTAR_PC_VERSION_W, 0);

    /* the display */
    caps_at(dc, s_sum.live ? C_GREEN_DIM : C_MUTED, HERO_R.left + 21, HERO_R.top + 18, 300, s_sum.label);
    hero_text(dc, s_sum.live, HERO_R.left + 19, HERO_R.top + 36, HERO_R.right - HERO_R.left - 38, 64, s_sum.title);
    text_at(dc, s_mono, s_sum.live ? C_GREEN_DIM : C_MUTED, HERO_R.left + 21, HERO_R.top + 108,
            HERO_R.right - HERO_R.left - 42, 22, s_sum.sub, DT_VCENTER);

    /* the station */
    for (int i = 0; i < 3; ++i) {
        int y = INFO_R.top + 14 + i * 28;
        text_at(dc, s_font, C_LABEL, INFO_R.left + 16, y, 60, 22, LAB[i], DT_VCENTER);
        text_at(dc, i == 0 ? s_mono : s_font, i == 0 ? C_GREEN : C_TEXT, INFO_R.left + 78, y,
                INFO_R.right - INFO_R.left - 94, 22, s_sum.row[i], DT_VCENTER | DT_RIGHT);
    }

    /* levels, then what else the station is set to */
    caps_at(dc, C_LABEL, LEVEL_R.left + 16, LEVEL_R.top + 14, 120, L"LEVEL");
    const wchar_t *ml[2] = { L"マイク", L"受信" };
    int pos[2] = { s_mic_pos, s_rx_pos };
    for (int i = 0; i < 2; ++i) {
        int y = METER_R.top + 4 + i * 30;
        text_at(dc, s_font, C_LABEL, METER_R.left, y, 52, 20, ml[i], DT_VCENTER);
        meter_bar(dc, METER_R.left + 56, y + 7, METER_R.right - METER_R.left - 56, pos[i], C_GREEN);
    }
    caps_at(dc, C_LABEL, HEARD_R.left + 16, HEARD_R.top, 200, L"LAST HEARD");
    int dy = HEARD_R.bottom + 8;
    for (int i = 0; i < 4; ++i) {
        if (!s_sum.detail[i][0] || dy > LEVEL_R.bottom - 22) {
            continue;
        }
        RECT r = rect_s(LEVEL_R.left + 16, dy, LEVEL_R.right - LEVEL_R.left - 32, LEVEL_R.bottom - 6 - dy);
        SelectObject(dc, s_small);
        SetTextColor(dc, C_MUTED);
        SetBkMode(dc, TRANSPARENT);
        dy += MulDiv(DrawTextW(dc, s_sum.detail[i], -1, &r, DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS), 96, s_dpi) + 4;
    }

    caps_at(dc, C_LABEL, LOG_R.left + 16, LOG_R.top + 8, 200, L"LOG");
}

/* ------------------------------------------------------------------ status */
static COLORREF status_color(void)
{
    engine_status_t st;
    engine_get_status(&st);
    return st.tx ? C_TX_LABEL : (st.rx ? C_RX_LABEL : C_TEXT);
}

/* Mic meter scale: speech only. Below -42 dBFS (breath, keys, the room) stays at 0; -42..-6 dBFS fills the bar. */
#define METER_FLOOR_DB (-42.0f)
#define METER_TOP_DB   (-6.0f)

static int bar_pos(float dbfs)
{
    int v = (int)((dbfs - METER_FLOOR_DB) * 60.0f / (METER_TOP_DB - METER_FLOOR_DB));
    return v < 0 ? 0 : (v > 60 ? 60 : v);
}

static int rx_bar_pos(float dbfs)                 /* receive meter: the earlier scale, -60..0 dBFS */
{
    int v = (int)(dbfs + 60.0f);
    return v < 0 ? 0 : (v > 60 ? 60 : v);
}

static int meter_fall(int shown, int now)        /* rise at once, fall gently (no flicker between syllables) */
{
    return now >= shown ? now : (shown - now > 6 ? shown - 6 : now);
}

static void set_text_if(HWND c, const wchar_t *t)
{
    wchar_t old[300];
    GetWindowTextW(c, old, 300);
    if (wcscmp(old, t) != 0) {
        SetWindowTextW(c, t);
        InvalidateRect(c, NULL, FALSE);
    }
}

static void update_status(void)
{
    engine_status_t st;
    engine_get_status(&st);
    wchar_t s[300];
    if (!engine_running()) {
        swprintf(s, 300, L"未接続");
        if (s_connected) {
            s_connected = false;
        }
    } else if (st.tx) {
        swprintf(s, 300, L"● 送信中  %.1f 秒", st.tx_seconds);
    } else if (st.rx) {
        swprintf(s, 300, L"受信中  %hs", st.rx_call);
    } else if (st.link == LINK_UP) {
        if (s_live.mode == 1) {
            swprintf(s, 300, L"接続中  RS-MS3W（%hs）", s_live.port);
        } else if (s_live.mode == 2) {
            swprintf(s, 300, L"ローカル  無線機とだけ");
        } else {
            swprintf(s, 300, L"接続中  %hs %hs", s_live.name, s_live.mod);
        }
    } else if (st.link == LINK_REFUSED) {
        swprintf(s, 300, L"接続を断られました（コールサインかモジュールを確認）");
    } else {
        swprintf(s, 300, L"接続しています …");
    }
    set_text_if(ctl(ID_STATUS), s);
    set_text_if(ctl(ID_CONNECT), s_connected ? L"切断" : L"接続");

    HWND ptt = ctl(ID_PTT);
    bool tx_shown = GetPropW(ptt, L"tx") != NULL;
    if (tx_shown != st.tx) {
        if (st.tx) {
            SetPropW(ptt, L"tx", (HANDLE)1);
        } else {
            RemovePropW(ptt, L"tx");
        }
        InvalidateRect(ptt, NULL, FALSE);
        InvalidateRect(ctl(ID_STATUS), NULL, FALSE);
    }
    if ((IsWindowEnabled(ptt) != 0) != (st.link == LINK_UP)) {
        EnableWindow(ptt, st.link == LINK_UP);
    }
    set_text_if(ptt, st.tx ? L"送信をやめる（F2）" : L"送信 PTT（F2）");

    int mp = meter_fall(s_mic_pos, st.tx ? bar_pos(st.mic_dbfs) : 0);   /* only what is sent / heard */
    int rp = meter_fall(s_rx_pos, st.rx ? rx_bar_pos(st.rx_dbfs) : 0);
    if (mp != s_mic_pos || rp != s_rx_pos) {
        s_mic_pos = mp;
        s_rx_pos = rp;
        RECT r = rect_s(METER_R.left, METER_R.top, METER_R.right - METER_R.left, METER_R.bottom - METER_R.top);
        InvalidateRect(s_wnd, &r, FALSE);
    }

    if (st.rx) {
        swprintf(s, 300, L"%hs   UR %hs   RPT1 %hs   %hs", st.rx_call, st.rx_ur, st.rx_rpt1, st.rx_msg);
    } else {
        s[0] = 0;
    }
    set_text_if(ctl(ID_RXINFO), s);
    {
        char rport[16];
        rport[0] = 0;
        if (s_connected ? s_live.mode != 1 : SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0) != 1) {
            if (s_connected) {
                snprintf(rport, sizeof(rport), "%s", s_live.port);
            } else {
                get_port(ID_COMPORT, rport, sizeof(rport));
            }
        }
        wchar_t r[200];
        switch (engine_running() ? st.radio : RADIO_NONE) {
        case RADIO_WAITING: swprintf(r, 200, L"無線機（%hs）：応答を待っています（ターミナルモードにし、RS-MS3W は閉じる）", rport); break;
        case RADIO_UP:      swprintf(r, 200, L"無線機（%hs）：接続", rport); break;
        case RADIO_TX:      swprintf(r, 200, L"無線機（%hs）：● 無線機が送信中  %hs  %.1f 秒（本物の AMBE）", rport,
                                     st.radio_call, st.radio_seconds); break;
        default:            swprintf(r, 200, rport[0] ? L"無線機（%hs）：未接続" : L"無線機：使わない", rport); break;
        }
        set_text_if(ctl(ID_RADIOSTAT), r);
    }
    if (st.heard_n != s_heard_shown || (st.heard_n && strcmp(st.heard[0].time, s_heard_top) != 0)) {
        HWND lb = ctl(ID_HEARD);
        SendMessageW(lb, LB_RESETCONTENT, 0, 0);
        for (int i = 0; i < st.heard_n; ++i) {
            const heard_t *h = &st.heard[i];
            swprintf(s, 300, L"%hs %hs %.1f秒   UR %hs  RPT1 %hs", h->time, h->call, h->seconds, h->ur, h->rpt1);
            SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)s);
        }
        SendMessageW(lb, LB_SETHORIZONTALEXTENT, st.heard_n ? S(470) : 0, 0);   /* UR and RPT1 are to the right */
        s_heard_shown = st.heard_n;
        snprintf(s_heard_top, sizeof(s_heard_top), "%s", st.heard_n ? st.heard[0].time : "");
    }
    summary_t sum;
    make_summary(&sum);
    if (memcmp(&sum, &s_sum, sizeof(sum)) != 0) {
        s_sum = sum;
        const RECT *part[3] = { &HERO_R, &INFO_R, &LEVEL_R };
        for (int i = 0; i < 3; ++i) {
            RECT r = rect_s(part[i]->left, part[i]->top, part[i]->right - part[i]->left, part[i]->bottom - part[i]->top);
            InvalidateRect(s_wnd, &r, FALSE);
        }
    }
}

/* ------------------------------------------------------------------ actions */
static void normalize_ur(char *ur);
static void refl_autofill(bool fill);
static void rpt_hint(bool complete);
static bool ur_from_fields(char *out, size_t size);
static void settings_open(void);

static void do_connect(void)
{
    if (s_connected) {
        engine_stop();
        s_connected = false;
        update_status();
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
    snprintf(c.tune, sizeof(c.tune), "%s", s_tune);
    if (SendMessageW(ctl(ID_CODER), CB_GETCURSEL, 0, 0) == 1) {     /* encoding on the ESP32 */
        get_a(ID_CODERADDR, c.vocoder, sizeof(c.vocoder));
        if (!c.vocoder[0]) {
            MessageBoxW(s_wnd, L"符号化を ESP32 にするときは、そのアドレス（例 192.168.0.100、COM5）を入れてください。",
                        L"dstar_pc", MB_OK | MB_ICONINFORMATION);
            settings_open();
            SetFocus(ctl(ID_CODERADDR));
            return;
        }
    }
    c.radio_play_rx = tg_get(ctl(ID_RPLAY));
    c.radio_monitor_tx = tg_get(ctl(ID_RMON));
    c.radio_to_net = tg_get(ctl(ID_RNET));
    if (mi == 1) {
        get_port(ID_COMPORT, c.com_port, sizeof(c.com_port));         /* our end of the com0com pair */
    }
    get_a(ID_SUFFIX, c.suffix, sizeof(c.suffix));
    snprintf(c.ur, sizeof(c.ur), "CQCQCQ");    /* reflector, local */
    if (mi == 1 && !ur_from_fields(c.ur, sizeof(c.ur))) {   /* RS-MS3W: the destination (CQCQCQ otherwise) */
        return;
    }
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
    if (tg_get(ctl(ID_SAVEWAV))) {
        /* recordings\ next to the program */
        wchar_t dir[MAX_PATH];
        wcscpy(dir, s_ini);
        wchar_t *slash = wcsrchr(dir, L'\\');
        wcscpy(slash ? slash + 1 : dir, L"recordings");
        CreateDirectoryW(dir, NULL);
        WideCharToMultiByte(CP_ACP, 0, dir, -1, c.wav_dir, sizeof(c.wav_dir), NULL, NULL);
    }
    if (tg_get(ctl(ID_TGON)) || tg_get(ctl(ID_TGREMOTE))) {
        c.tg_no_send = !tg_get(ctl(ID_TGON));
        c.tg_remote = tg_get(ctl(ID_TGREMOTE));
        c.tg_no_confirm = tg_get(ctl(ID_TGNOCONF));
        get_a(ID_TGTOKEN, c.tg_token, sizeof(c.tg_token));
        get_a(ID_TGCHAT, c.tg_chat, sizeof(c.tg_chat));
        c.tg_to_me_only = SendMessageW(ctl(ID_TGFILTER), CB_GETCURSEL, 0, 0) == 1;
        c.tg_own_tx = tg_get(ctl(ID_TGOWN));
        c.tg_min_ms = (unsigned)GetPrivateProfileIntW(L"telegram", L"min_ms", 1000, s_ini);
        if (!c.tg_token[0] || !c.tg_chat[0]) {
            MessageBoxW(s_wnd, L"Telegram へ送るときは、設定の「Bot トークン」と「チャット ID」を入れてください。",
                        L"dstar_pc", MB_ICONINFORMATION);
            settings_open();
            SetFocus(ctl(!c.tg_token[0] ? ID_TGTOKEN : ID_TGCHAT));
            return;
        }
        if (c.tg_remote && !s_tx_warned) {
            wchar_t warn[600];
            swprintf(warn, 600,
                L"「スマホから送信」が入です。Telegram のチャット（設定のチャット ID、あなただけ）から送ったボイスメッセージを、"
                L"この PC が D-STAR で送信します（%ls）。\n\n"
                L"無線機を使わない送信を、離れた場所から行うことになります。あなたの免許と JARL などの規約で認められていることを"
                L"確かめ、あなたの判断と責任で使ってください。\n\n接続しますか？",
                c.tg_no_confirm ? L"確認なし：届いたらすぐ" : L"スマホの［送信］を押したときだけ");
            int r = MessageBoxW(s_wnd, warn, L"dstar_pc - 送信の前に", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
            if (r != IDYES) {
                return;
            }
            s_tx_warned = true;
        }
    }
    if (!c.refl.mycall[0]) {
        MessageBoxW(s_wnd, L"設定の「自局」にコールサインを入れてください。", L"dstar_pc", MB_ICONINFORMATION);
        settings_open();
        SetFocus(ctl(ID_MYCALL));
        return;
    }
    if (c.mode == MODE_LOCAL && !c.radio_port[0]) {
        MessageBoxW(s_wnd, L"ローカルでは「COM ポート」で、無線機（ID-31）のポートを選んでください（例 COM15  USB Serial Port）。",
                    L"dstar_pc", MB_ICONINFORMATION);
        SetFocus(ctl(ID_COMPORT));
        return;
    }
    if (c.mode == MODE_RSMS3W && !c.com_port[0]) {
        MessageBoxW(s_wnd, L"RS-MS3W では「COM ポート」で、com0com の組の RS-MS3W とは反対側を選んでください（例 COM21）。",
                    L"dstar_pc", MB_ICONINFORMATION);
        SetFocus(ctl(ID_COMPORT));
        return;
    }
    if (c.mode == MODE_REFLECTOR && (!c.host[0] || !c.refl.reflector[0] || !c.refl.module || !c.refl.mycall[0])) {
        MessageBoxW(s_wnd, L"リフレクター、ホスト、モジュール、自局のコールサインを入れてください。", L"dstar_pc",
                    MB_ICONINFORMATION);
        SetFocus(ctl(!c.refl.reflector[0] ? ID_NAME : (!c.host[0] ? ID_HOST : ID_MODULE)));
        return;
    }
    save_settings();
    s_live.mode = mi;
    snprintf(s_live.name, sizeof(s_live.name), "%s", c.refl.reflector);
    snprintf(s_live.mod, sizeof(s_live.mod), "%c", c.refl.module ? c.refl.module : ' ');
    snprintf(s_live.port, sizeof(s_live.port), "%s", mi == 1 ? c.com_port : c.radio_port);
    snprintf(s_live.ur, sizeof(s_live.ur), "%s", c.ur);
    snprintf(s_live.proto, sizeof(s_live.proto), "%s", c.refl.proto == REFL_DCS ? "DCS" : "DExtra");
    snprintf(s_live.host, sizeof(s_live.host), "%s", c.host);
    if (engine_start(&c, engine_log)) {
        s_connected = true;
        update_status();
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
    if (s_mode_shown != mi) {                      /* show this mode's port and UR */
        bool was_loading = s_loading;
        s_loading = true;                          /* (no hints / completion while switching) */
        sync_port_field();
        SetWindowTextW(ctl(ID_COMPORT), rs ? s_port_rs : s_port_radio);
        SetWindowTextW(ctl(ID_UR), rs ? s_ur_rs : L"CQCQCQ");
        SendMessageW(ctl(ID_URKIND), CB_SETCURSEL, rs ? (WPARAM)s_ur_kind : (WPARAM)-1, 0);
        s_mode_shown = mi;
        s_loading = was_loading;
    }
    EnableWindow(ctl(ID_UR), rs);
    EnableWindow(ctl(ID_URKIND), rs);
    SetWindowTextW(ctl(ID_COMHINT), rs ? L"com0com の組の側" : (refl ? L"無線機（空＝なし）" : L"無線機"));
    EnableWindow(ctl(ID_RPLAY), refl);
    EnableWindow(ctl(ID_RMON), refl);
    EnableWindow(ctl(ID_RNET), refl);
    EnableWindow(ctl(ID_CODERADDR), SendMessageW(ctl(ID_CODER), CB_GETCURSEL, 0, 0) == 1);
    /* 一覧: reflectors (Pi-Star) in reflector mode, JARL repeaters as the UR destination in RS-MS3W mode */
    SetWindowPos(ctl(ID_REFLPICK), NULL, S(LIST_X), S(rs ? LIST_Y_UR : LIST_Y_REFL), 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);     /* beside the row it fills in */
    EnableWindow(ctl(ID_REFLPICK), refl || (rs && SendMessageW(ctl(ID_URKIND), CB_GETCURSEL, 0, 0) != 1));
    InvalidateRect(ctl(ID_REFLPICK), NULL, FALSE);
    if (rs) {
        rpt_hint(false);
    } else if (refl) {
        refl_autofill(false);
    } else {
        SetWindowTextW(ctl(ID_REFLHINT), L"");
    }
    InvalidateRect(s_set_wnd, NULL, FALSE);        /* field boxes follow enabled / disabled */
    InvalidateRect(s_wnd, NULL, FALSE);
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
    if (s_live.mode == 1 && SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0) == 1) {
        /* RS-MS3W: the destination now in the fields, from this transmission on (no reconnecting) */
        char ur[16], now[16], was[16];
        if (!ur_from_fields(ur, sizeof(ur))) {
            return;
        }
        snprintf(now, sizeof(now), "%-8.8s", ur);
        snprintf(was, sizeof(was), "%-8.8s", s_live.ur);
        if (strcmp(now, was) != 0) {
            engine_set_ur(ur);
            snprintf(s_live.ur, sizeof(s_live.ur), "%s", ur);
            wchar_t line[200];
            SYSTEMTIME tm;
            GetLocalTime(&tm);
            swprintf(line, 200, L"%02u:%02u:%02u  宛先を変更：UR=%hs（この送信から）", tm.wHour % 24u, tm.wMinute % 60u,
                     tm.wSecond % 60u, ur);
            append_logw(line);
        }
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

/* ------------------------------------------------------------------ encoder tuning window */
/* One row per DV3000 F2 tuning id (main/dv3000_protocol.c handle_control, main/audio_pre.h, main/ambe_codec.h).
 * Defaults are the values VERSION DX starts with - VERSION 2's sound: V2's fixed audio processing and mbelib-neo
 * 2.6.8 unchanged. Changes take effect only with 確定: then the values differing from the defaults are kept in
 * s_tune (dstar_pc.ini "tune", same form as dstar_cli --tune) and, while connected, all values are sent to the
 * encoder at once. */
typedef struct {
    int id;
    bool toggle;
    int def, min, max;
    const wchar_t *name, *hint;
} tune_param_t;

static const tune_param_t TUNE[] = {
    { 0 },  /* heading */
    { 27, false, 16, 0, 40, L"声の大きさをそろえる AGC", L"目標 -dBFS（0＝切）" },
    { 28, false, 24, 0, 40, L"AGC の最大増幅", L"dB" },
    { 7, false, 8, -20, 30, L"AGC が切のときの音量", L"dB" },
    { 29, false, -6, -20, 20, L"低音（250 Hz 以下）", L"dB（0＝なし）" },
    { 30, false, 6, -20, 20, L"中音（1.7 kHz 付近）", L"dB（0＝なし）" },
    { 4, false, 0, 0, 20, L"高音（1.5 kHz 以上）", L"dB（0＝なし）" },
    { 20, true, 1, 0, 1, L"自動イコライザー", L"" },
    { 21, false, 20, 0, 20, L"イコライザーの最大補正", L"dB" },
    { 22, false, 50, 0, 100, L"イコライザーの目標", L"0 自分の声…100 他局" },
    { 0 },
    { 34, true, 1, 0, 1, L"低域カット（150 Hz）", L"" },
    { 33, true, 1, 0, 1, L"雑音抑圧", L"" },
    { 5, true, 1, 0, 1, L"雑音抑圧を周波数方向にならす", L"" },
    { 35, true, 1, 0, 1, L"ノイズゲート", L"" },
    { 8, false, 15, 10, 100, L"ゲートが開く強さ", L"×0.1（20＝+6 dB）" },
    { 10, false, 10, 0, 100, L"ゲートの余韻", L"×20 ms" },
    { -1, false, 0, 0, 0, NULL, NULL },  /* heading of the right column */
    { 32, true, 0, 0, 1, L"言葉の合間をチップと同じにする", L"" },
    { 11, true, 0, 0, 1, L"言葉の合間に無音フレームを送る", L"" },
    { 31, false, 0, 0, 2, L"低すぎるピッチ（69 Hz 未満）", L"1 下限 2 倍" },
    { 40, false, 100, 25, 400, L"有声になりやすさ", L"×0.01" },
    { 41, false, 4, 0, 4, L"有声にできる帯域", L"1 kHz 単位" },
    { 42, false, 0, 0, 90, L"スペクトルを時間方向にならす", L"×0.01（0＝なし）" },
};
#define TUNE_N        ((int)(sizeof(TUNE) / sizeof(TUNE[0])))
#define TUNE_CTL      2000             /* control ids: TUNE_CTL + row */
#define ID_TUNE_RESET 1990
#define TUNE_ROW      34
static const wchar_t *const TUNE_HEADINGS[] = { L"音の大きさ・音色", L"低域・雑音・ゲート", L"符号化器（mbelib-neo 2.6.8 への追加）" };

static HWND s_tune_wnd;
static card_set_t s_tune_cards;

/* s_tune -> one value per row (defaults for the rest) */
static void tune_values(int v[TUNE_N])
{
    for (int i = 0; i < TUNE_N; ++i) {
        v[i] = TUNE[i].def;
    }
    const char *p = s_tune;
    int id, value, used;
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == ';') {
            ++p;
        }
        if (sscanf(p, "%d = %d%n", &id, &value, &used) != 2) {
            break;
        }
        for (int i = 0; i < TUNE_N; ++i) {
            if (TUNE[i].id == id && id > 0) {
                v[i] = value;
            }
        }
        p += used;
    }
}

static void tune_summary(void)
{
    update_status();                           /* the 符号化 card shows the tuning */
}

static void tune_show(const int v[TUNE_N])
{
    for (int i = 0; i < TUNE_N; ++i) {
        HWND c = GetDlgItem(s_tune_wnd, TUNE_CTL + i);
        if (TUNE[i].id <= 0 || !c) {
            continue;
        }
        if (TUNE[i].toggle) {
            tg_set(c, v[i] != 0);
        } else {
            wchar_t b[16];
            swprintf(b, 16, L"%d", v[i]);
            SetWindowTextW(c, b);
        }
    }
}

/* The window's values -> v; false (and the field focused) if one is not a number in its range. */
static bool tune_read(int v[TUNE_N], bool complain)
{
    for (int i = 0; i < TUNE_N; ++i) {
        v[i] = TUNE[i].def;
        HWND c = GetDlgItem(s_tune_wnd, TUNE_CTL + i);
        if (TUNE[i].id <= 0 || !c) {
            continue;
        }
        if (TUNE[i].toggle) {
            v[i] = tg_get(c);
            continue;
        }
        wchar_t b[32], *end;
        GetWindowTextW(c, b, 32);
        long n = wcstol(b, &end, 10);
        while (*end == L' ') {
            ++end;
        }
        if (end == b || *end || n < TUNE[i].min || n > TUNE[i].max) {
            if (complain) {
                wchar_t m[200];
                swprintf(m, 200, L"「%ls」は %d から %d の整数で入れてください。", TUNE[i].name, TUNE[i].min, TUNE[i].max);
                MessageBoxW(s_tune_wnd, m, L"音質の調整", MB_OK | MB_ICONWARNING);
                SetFocus(c);
                SendMessageW(c, EM_SETSEL, 0, -1);
            }
            return false;
        }
        v[i] = (int)n;
    }
    return true;
}

static void tune_confirm(void)
{
    int v[TUNE_N];
    if (!tune_read(v, true)) {
        return;
    }
    char diff[256] = "", all[512] = "";
    for (int i = 0; i < TUNE_N; ++i) {
        if (TUNE[i].id <= 0) {
            continue;
        }
        char one[24];
        snprintf(one, sizeof(one), "%d=%d", TUNE[i].id, v[i]);
        if (v[i] != TUNE[i].def) {
            if (diff[0]) {
                strcat(diff, ",");
            }
            strcat(diff, one);
        }
        if (all[0]) {
            strcat(all, ",");
        }
        strcat(all, one);
    }
    strcpy(s_tune, diff);
    wchar_t w[256];
    MultiByteToWideChar(CP_ACP, 0, s_tune, -1, w, 256);
    WritePrivateProfileStringW(L"station", L"tune", w, s_ini);   /* kept at once, not only when the window closes */
    tune_summary();
    wchar_t line[400];
    SYSTEMTIME st;
    GetLocalTime(&st);
    swprintf(line, 400, L"%02u:%02u:%02u  調整を確定：%ls（%ls）", st.wHour % 24u, st.wMinute % 60u, st.wSecond % 60u,
             s_tune[0] ? w : L"既定のまま", engine_running() ? L"次の送信から使います" : L"次の接続から使います");
    append_logw(line);
    if (engine_running()) {
        engine_set_tune(all);                  /* every value: going back to a default works too */
    }
}

static LRESULT CALLBACK tune_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    LRESULT res;
    if (theme_message(h, msg, wp, lp, &res)) {
        return res;
    }
    switch (msg) {
    case WM_PAINT:
        paint_buffered(h, &s_tune_cards, NULL);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) {
            tune_confirm();
        } else if (LOWORD(wp) == ID_TUNE_RESET) {
            int v[TUNE_N];
            for (int i = 0; i < TUNE_N; ++i) {
                v[i] = TUNE[i].def;
            }
            tune_show(v);                      /* shown only: 確定 applies it */
        } else if (LOWORD(wp) == IDCANCEL) {
            SendMessageW(h, WM_CLOSE, 0, 0);
        }
        return 0;
    case WM_CLOSE: {
        int now[TUNE_N], was[TUNE_N];
        tune_values(was);
        if (!tune_read(now, false) || memcmp(now, was, sizeof(now)) != 0) {
            if (MessageBoxW(h, L"確定していない変更があります。捨てて閉じますか？", L"音質の調整",
                            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
                return 0;
            }
        }
        DestroyWindow(h);
        s_tune_wnd = NULL;
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void tune_open(void)
{
    if (s_tune_wnd) {
        SetForegroundWindow(s_tune_wnd);
        return;
    }
    /* two columns (one would be taller than a 1080-line screen at 150 %); the right one starts at the { -1 } row */
    int col_h[2] = { 0, 0 }, col = 0;
    for (int i = 0; i < TUNE_N; ++i) {
        col += TUNE[i].id < 0;
        col_h[col] += TUNE[i].id > 0 ? TUNE_ROW : 44;
    }
    int bottom = 12 + (col_h[0] > col_h[1] ? col_h[0] : col_h[1]) + 12;
    s_tune_wnd = make_window(L"dstar_pc_tune", tune_proc, L"音質の調整（送信の符号化）",
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, 1000, bottom + 76, s_wnd, CW_USEDEFAULT, 0);
    place_beside(s_tune_wnd);
    s_parent = s_tune_wnd;
    s_tune_cards.n = 0;
    int y = 12, head = 0, cx = 0, card_top = 12;
    for (int i = 0; i <= TUNE_N; ++i) {
        bool new_card = i == TUNE_N || TUNE[i].id <= 0;
        if (new_card && i > 0) {               /* close the card above */
            RECT r = { cx + 12, card_top, cx + 492, y + 6 };
            s_tune_cards.cards[s_tune_cards.n] = r;
            s_tune_cards.titles[s_tune_cards.n++] = TUNE_HEADINGS[head - 1];
            y += 14;
        }
        if (i == TUNE_N) {
            break;
        }
        const tune_param_t *p = &TUNE[i];
        if (p->id <= 0) {
            if (p->id < 0) {
                cx = 500;
                y = 12;
            }
            card_top = y;
            head++;
            y += 32;
            continue;
        }
        s_cur_bg = C_CARD;
        wchar_t def[80];
        if (p->toggle) {
            toggle(TUNE_CTL + i, p->name, cx + 28, y + 2, 270);
            swprintf(def, 80, L"既定 %ls　[%d]", p->def ? L"入" : L"切", p->id);
        } else {
            add(L"STATIC", p->name, SS_LEFT | SS_NOPREFIX, cx + 28, y + 7, 200, 18, -1);
            field(TUNE_CTL + i, cx + 228, y, 60, 5, false, true);
            swprintf(def, 80, L"%ls　既定 %d　[%d]", p->hint, p->def, p->id);
        }
        note(def, cx + 298, y + 8, 186, 18, -1);
        y += TUNE_ROW;
    }
    s_cur_bg = C_BG;
    note(L"確定すると、接続中なら次の送信から（送信中ならその場で）使います。[ ] の数字は dstar_cli --tune の id。",
         16, bottom + 4, 960, 18, -1);
    button(IDOK, L"確定", K_BUTTON, 12, bottom + 30, 130, 36);
    button(ID_TUNE_RESET, L"既定の値を入れる", K_BUTTON, 152, bottom + 30, 170, 36);
    button(IDCANCEL, L"閉じる", K_BUTTON, 858, bottom + 30, 130, 36);
    s_parent = s_wnd;
    int v[TUNE_N];
    tune_values(v);
    tune_show(v);
    ShowWindow(s_tune_wnd, SW_SHOW);
}

/* ------------------------------------------------------------------ reflector list */
/* The Pi-Star host files in hosts\ next to the program (XLXHosts.txt "745;host;..", DExtra_Hosts.txt and
 * DCS_Hosts.txt "XRF080<tab>host"), merged by name. A name typed in the settings fills in its host and protocol;
 * 「LIST」 searches the list; 「一覧を更新」 downloads the three files again from pistar.uk. */
typedef struct {
    char name[16], host[64];
    bool dextra, dcs;
} refl_entry_t;
static refl_entry_t *s_refl;
static int s_refl_n, s_refl_cap;
static const wchar_t *const HOST_FILES[3] = { L"XLXHosts.txt", L"DExtra_Hosts.txt", L"DCS_Hosts.txt" };

static void hosts_path(wchar_t *out, const wchar_t *file)    /* <program dir>\hosts\<file> ("" = the folder) */
{
    wcscpy(out, s_ini);
    wchar_t *slash = wcsrchr(out, L'\\');
    swprintf(slash ? slash + 1 : out, MAX_PATH - 8, L"hosts\\%ls", file);
}

static refl_entry_t *refl_find(const char *name)
{
    for (int i = 0; i < s_refl_n; ++i) {
        if (!_stricmp(s_refl[i].name, name)) {
            return &s_refl[i];
        }
    }
    return NULL;
}

static void refl_add(const char *name, const char *host, bool dextra, bool dcs)
{
    refl_entry_t *e = refl_find(name);
    if (!e) {
        if (s_refl_n == s_refl_cap) {
            s_refl_cap = s_refl_cap ? s_refl_cap * 2 : 1024;
            s_refl = realloc(s_refl, (size_t)s_refl_cap * sizeof(*s_refl));
        }
        e = &s_refl[s_refl_n++];
        memset(e, 0, sizeof(*e));
        snprintf(e->name, sizeof(e->name), "%s", name);
        snprintf(e->host, sizeof(e->host), "%s", host);
    }
    e->dextra = e->dextra || dextra;
    e->dcs = e->dcs || dcs;
}

static int refl_rank(const char *name)          /* XLX first, then XRF, then DCS */
{
    return !strncmp(name, "XLX", 3) ? 0 : (!strncmp(name, "XRF", 3) ? 1 : (!strncmp(name, "DCS", 3) ? 2 : 3));
}

static int refl_cmp(const void *a, const void *b)
{
    const char *x = ((const refl_entry_t *)a)->name, *y = ((const refl_entry_t *)b)->name;
    int r = refl_rank(x) - refl_rank(y);
    return r ? r : strcmp(x, y);
}

static void refl_load(void)
{
    s_refl_n = 0;
    for (int k = 0; k < 3; ++k) {
        wchar_t path[MAX_PATH];
        hosts_path(path, HOST_FILES[k]);
        FILE *f = _wfopen(path, L"r");
        if (!f) {
            continue;
        }
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char *tok = strtok(line, k == 0 ? ";\r\n" : " \t\r\n");
            char *host = tok ? strtok(NULL, k == 0 ? ";\r\n" : " \t\r\n") : NULL;
            if (!tok || !host || tok[0] == '#' || strlen(tok) > 6 || !host[0]) {
                continue;
            }
            char name[16];
            snprintf(name, sizeof(name), k == 0 ? "XLX%s" : "%s", tok);   /* XLXHosts.txt has the number only */
            for (char *c = name; *c; ++c) {
                *c = (char)toupper((unsigned char)*c);
            }
            bool xlx = !strncmp(name, "XLX", 3);
            refl_add(name, host, k == 1 || xlx, k == 2 || xlx);   /* XLX reflectors take DExtra and DCS */
        }
        fclose(f);
    }
    qsort(s_refl, (size_t)s_refl_n, sizeof(*s_refl), refl_cmp);
}

static const wchar_t *refl_protos(const refl_entry_t *e)
{
    return e->dextra && e->dcs ? L"DExtra・DCS" : (e->dcs ? L"DCS" : L"DExtra");
}

/* The reflector name in the settings -> its host and protocol from the list (fill = false: the hint only). */

static void refl_autofill(bool fill)
{
    char name[16];
    get_a(ID_NAME, name, sizeof(name));
    refl_entry_t *e = name[0] ? refl_find(name) : NULL;
    wchar_t hint[200] = L"";
    if (e) {
        if (fill) {
            wchar_t host[64];
            MultiByteToWideChar(CP_ACP, 0, e->host, -1, host, 64);
            SetWindowTextW(ctl(ID_HOST), host);
            LRESULT proto = SendMessageW(ctl(ID_PROTO), CB_GETCURSEL, 0, 0);
            if (proto == 0 && !e->dextra) {
                SendMessageW(ctl(ID_PROTO), CB_SETCURSEL, 1, 0);
            } else if (proto == 1 && !e->dcs) {
                SendMessageW(ctl(ID_PROTO), CB_SETCURSEL, 0, 0);
            }
            InvalidateRect(ctl(ID_PROTO), NULL, FALSE);
        }
        char host[64];
        get_a(ID_HOST, host, sizeof(host));
        if (!fill && host[0] && _stricmp(host, e->host)) {
            swprintf(hint, 200, L"一覧では %hs（%ls）。いまのホストのまま使います", e->host, refl_protos(e));
        } else {
            swprintf(hint, 200, L"一覧より：%hs  %hs（%ls）", e->name, e->host, refl_protos(e));
        }
    } else if (name[0] && !s_refl_n) {
        wcscpy(hint, L"一覧がありません。「LIST」→「一覧を更新」");
    } else if (name[0]) {
        wcscpy(hint, L"一覧にない名前です。ホストを入れてください");
    }
    SetWindowTextW(ctl(ID_REFLHINT), hint);
    InvalidateRect(ctl(ID_REFLHINT), NULL, FALSE);
}

/* 一覧を更新: the three files again from pistar.uk (only when asked), on a thread so the window keeps working.
 * Each file is fetched to <name>.new and replaces the old one only if it looks like a host list. */
static wchar_t s_upd_result[3][160];
static volatile LONG s_updating;

static bool http_get_file(const wchar_t *path, const wchar_t *dst, DWORD *status)
{
    bool ok = false;
    *status = 0;
    HINTERNET s = WinHttpOpen(L"dstar_pc/1.0", 4 /* automatic proxy, Windows 8.1+ */, NULL, NULL, 0);
    if (!s) {
        s = WinHttpOpen(L"dstar_pc/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    }
    HINTERNET c = s ? WinHttpConnect(s, L"www.pistar.uk", INTERNET_DEFAULT_HTTP_PORT, 0) : NULL;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         WINHTTP_FLAG_REFRESH) : NULL;
    if (s) {
        WinHttpSetTimeouts(s, 5000, 5000, 10000, 15000);
    }
    if (r && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(r, NULL)) {
        DWORD size = sizeof(*status);
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            status, &size, WINHTTP_NO_HEADER_INDEX);
        FILE *f = *status == 200 ? _wfopen(dst, L"wb") : NULL;
        if (f) {
            char buf[8192];
            DWORD got;
            ok = true;
            while (WinHttpReadData(r, buf, sizeof(buf), &got) && got > 0) {
                ok = ok && fwrite(buf, 1, got, f) == got;
            }
            fclose(f);
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return ok;
}

static DWORD WINAPI refl_update_thread(LPVOID arg)
{
    (void)arg;
    wchar_t dir[MAX_PATH];
    hosts_path(dir, L"");
    CreateDirectoryW(dir, NULL);
    int ok = 0;
    for (int k = 0; k < 3; ++k) {
        wchar_t path[100], tmp[MAX_PATH], dst[MAX_PATH], name[64];
        swprintf(path, 100, L"/downloads/%ls", HOST_FILES[k]);
        swprintf(name, 64, L"%ls.new", HOST_FILES[k]);
        hosts_path(tmp, name);
        hosts_path(dst, HOST_FILES[k]);
        DWORD status;
        if (!http_get_file(path, tmp, &status)) {
            swprintf(s_upd_result[k], 160, L"一覧の更新：%ls を取れませんでした（%ls %lu）", HOST_FILES[k],
                     status ? L"HTTP" : L"接続できない、err", status ? (unsigned long)status : (unsigned long)GetLastError());
            DeleteFileW(tmp);
            continue;
        }
        FILE *f = _wfopen(tmp, L"rb");
        char head[8] = "";
        size_t n = f ? fread(head, 1, sizeof(head) - 1, f) : 0;
        if (f) {
            fclose(f);
        }
        if (n > 0 && head[0] == '#' && MoveFileExW(tmp, dst, MOVEFILE_REPLACE_EXISTING)) {
            ++ok;
            swprintf(s_upd_result[k], 160, L"一覧の更新：%ls を取りました", HOST_FILES[k]);
        } else {
            swprintf(s_upd_result[k], 160, L"一覧の更新：%ls は一覧ではなかったので、前のものを残しました", HOST_FILES[k]);
            DeleteFileW(tmp);                      /* an error page: keep the old one */
        }
    }
    PostMessageW(s_wnd, WM_APP_HOSTS, (WPARAM)ok, 0);
    return 0;
}

static void refl_update_start(void)
{
    if (InterlockedExchange(&s_updating, 1)) {
        return;                                    /* already running */
    }
    memset(s_upd_result, 0, sizeof(s_upd_result));
    HANDLE th = CreateThread(NULL, 0, refl_update_thread, NULL, 0, NULL);
    if (th) {
        CloseHandle(th);
    } else {
        InterlockedExchange(&s_updating, 0);
    }
}

/* ------------------------------------------------------------------ JARL repeaters (RS-MS3W destinations) */
/* hosts\JARL_Repeaters.txt, made by make_jarl_list.py from JARL's D-STAR repeater list (callsign, module, area,
 * location, voice frequency, network mark). In RS-MS3W mode the destination is UR "/" + callsign + module. */
typedef struct {
    char call[8], mod;
    wchar_t place[64], freq[24];
    bool net;
} rpt_entry_t;
static rpt_entry_t *s_rpt;
static int s_rpt_n, s_rpt_cap;
static wchar_t s_rpt_date[16];

static void rpt_load(void)
{
    s_rpt_n = 0;
    wchar_t path[MAX_PATH];
    hosts_path(path, L"JARL_Repeaters.txt");
    FILE *f = _wfopen(path, L"rb");
    if (!f) {
        return;
    }
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '#') {
            const char *d = strstr(line, "(20");
            if (d) {
                MultiByteToWideChar(CP_UTF8, 0, d + 1, 10, s_rpt_date, 15);
            }
            continue;
        }
        char *col[6] = { 0 };
        int n = 0;
        for (char *s = line; n < 6 && s; ++n) {
            col[n] = s;
            s = strchr(s, '\t');
            if (s) {
                *s++ = 0;
            }
        }
        if (n < 5 || !col[0][0] || !col[1][0]) {
            continue;
        }
        if (s_rpt_n == s_rpt_cap) {
            s_rpt_cap = s_rpt_cap ? s_rpt_cap * 2 : 512;
            s_rpt = realloc(s_rpt, (size_t)s_rpt_cap * sizeof(*s_rpt));
        }
        rpt_entry_t *e = &s_rpt[s_rpt_n++];
        memset(e, 0, sizeof(*e));
        snprintf(e->call, sizeof(e->call), "%.7s", col[0]);
        e->mod = col[1][0];
        MultiByteToWideChar(CP_UTF8, 0, col[3], -1, e->place, 64);
        MultiByteToWideChar(CP_UTF8, 0, col[4], -1, e->freq, 24);
        e->net = n > 5 && col[5][0];
    }
    fclose(f);
}

static const rpt_entry_t *rpt_find(const char *call, char mod)
{
    for (int i = 0; i < s_rpt_n; ++i) {
        if (!_stricmp(s_rpt[i].call, call) && (!mod || s_rpt[i].mod == mod)) {
            return &s_rpt[i];
        }
    }
    return NULL;
}

/* UR text -> repeater callsign and module ("/JP4YEFA", "/JR3VH B", "JP4YEF" -> module 0). */
static void ur_split(const char *ur, char *call, size_t size, char *mod)
{
    char s[16];
    int n = 0;
    for (const char *c = ur; *c && n < 15; ++c) {
        if (*c != '/' && *c != ' ') {
            s[n++] = (char)toupper((unsigned char)*c);
        }
    }
    s[n] = 0;
    *mod = 0;
    if (n >= 2 && strchr("ABCDE", s[n - 1])) {
        char c = s[n - 1];
        s[n - 1] = 0;
        if (rpt_find(s, 0)) {                    /* "JP4YEFA" = JP4YEF + A only if JP4YEF is a repeater */
            *mod = c;
        } else {
            s[n - 1] = c;
        }
    }
    snprintf(call, size, "%s", s);
}

/* RS-MS3W mode: what the UR destination is (complete = on leaving the field, add the module of a one-module repeater). */
static void rpt_hint(bool complete)
{
    char ur[16], call[16], mod;
    get_a(ID_UR, ur, sizeof(ur));
    if (SendMessageW(ctl(ID_URKIND), CB_GETCURSEL, 0, 0) == 1) {      /* a station (callsign routing) */
        char c[16] = "";
        sscanf(ur, "%15s", c);
        wchar_t h[220];
        if (!c[0]) {
            wcscpy(h, L"相手局のコールサイン（例 JG4VMJ）。相手が最後に使ったレピーター・ターミナルへ");
        } else if (c[0] == '/') {
            wcscpy(h, L"個人局は「/」なしでコールサインだけ（レピーター宛てなら種類を「レピーター」に）");
        } else if (!_stricmp(c, "CQCQCQ")) {
            wcscpy(h, L"ターミナルモードに山かけ（CQCQCQ）はありません。CQ はレピーター宛てで");
        } else if (rpt_find(c, 0)) {
            swprintf(h, 220, L"%hs はレピーターです。宛先にするなら種類を「レピーター」に", c);
        } else {
            swprintf(h, 220, L"コールサイン指定呼出：%hs が最後に使ったレピーター・ターミナルへ", c);
        }
        SetWindowTextW(ctl(ID_REFLHINT), h);
        InvalidateRect(ctl(ID_REFLHINT), NULL, FALSE);
        return;
    }
    ur_split(ur, call, sizeof(call), &mod);
    wchar_t hint[220] = L"";
    char mods[8] = "";
    for (int i = 0; call[0] && i < s_rpt_n && strlen(mods) < 6; ++i) {
        if (!_stricmp(s_rpt[i].call, call) && !strchr(mods, s_rpt[i].mod)) {
            size_t k = strlen(mods);
            mods[k] = s_rpt[i].mod;
            mods[k + 1] = 0;
        }
    }
    if (!_stricmp(call, "CQCQCQ")) {
        wcscpy(hint, L"ターミナルモードに山かけ（CQCQCQ）はありません。CQ もレピーター宛て（例 /JP4YEFA）");
    } else if (!call[0]) {
        wcscpy(hint, L"UR（宛先）の「LIST」で JARL のレピーターを選べます（/JP4YEFA の形）");
    } else if (!mods[0]) {
        swprintf(hint, 220, L"JARL の一覧にない宛先です（一覧 %ls 現在）", s_rpt_date);
    } else {
        if (!mod && complete && strlen(mods) == 1) {     /* "JP4YEF" -> "/JP4YEFA" */
            char full[16];
            snprintf(full, sizeof(full), "/%-6.6s%c", call, mods[0]);
            wchar_t w[16];
            MultiByteToWideChar(CP_ACP, 0, full, -1, w, 16);
            SetWindowTextW(ctl(ID_UR), w);
            mod = mods[0];
        }
        const rpt_entry_t *e = mod ? rpt_find(call, mod) : NULL;
        if (e) {
            swprintf(hint, 220, L"一覧より：%hs %c  %ls  %ls%ls", e->call, e->mod, e->place, e->freq,
                     e->net ? L" ◎" : L"");                /* ◎ = connected to the network (JARL's mark) */
        } else if (mod) {
            swprintf(hint, 220, L"%hs に %c はありません（%hs）", call, mod, mods);
        } else {
            swprintf(hint, 220, L"%hs のモジュールを付けてください（%hs）。例 /%hs%c", call, mods, call, mods[0]);
        }
    }
    SetWindowTextW(ctl(ID_REFLHINT), hint);
    InvalidateRect(ctl(ID_REFLHINT), NULL, FALSE);
}

/* RS-MS3W: the UR the fields give -> out (8 characters); false (the reason shown) if it cannot be sent. A repeater
 * destination that is not in JARL's list is asked about once: a station's callsign typed as "/JO4NIKA" makes the
 * network answer "Failed to Connect Network" / [relay unavailable]. */
static char s_ur_accepted[16];

static bool ur_from_fields(char *out, size_t size)
{
    rpt_hint(true);                            /* "JP4YEF" -> "/JP4YEFA" for a one-module repeater */
    char ur[32];
    get_a(ID_UR, ur, sizeof(ur));
    const wchar_t *bad = NULL;
    if (SendMessageW(ctl(ID_URKIND), CB_GETCURSEL, 0, 0) == 1) {     /* a station: its callsign, left-aligned */
        char call[16] = "", id = 0;
        sscanf(ur, "%15s %c", call, &id);
        if (!call[0] || call[0] == '/' || !_stricmp(call, "CQCQCQ") || strlen(call) < 3 || strlen(call) > 7) {
            bad = L"「個人局」では、UR（宛先）に相手局のコールサインを入れてください（例 JG4VMJ）。";
        } else if (id) {
            snprintf(out, size, "%-7.7s%c", call, id);   /* "JG4VMJ B": identifier in the 8th character */
        } else {
            snprintf(out, size, "%.8s", call);
        }
    } else {                                   /* a repeater: "/" + callsign + module in the 8th character */
        normalize_ur(ur);
        if (ur[0] != '/' || strlen(ur) != 8 || ur[7] == ' ') {
            bad = L"「レピーター」では、UR（宛先）を「/JP4YEFA」の形（/ ＋ レピーター ＋ 8 文字目にモジュール）にしてください。"
                  L"UR（宛先）の「LIST」で選べます。\n\nターミナルモードは常にゲート越えで、山かけ（CQCQCQ）はありません。"
                  L"CQ を出すときも、出したいレピーターを宛先にします。";
        } else {
            char call[8];
            snprintf(call, sizeof(call), "%.6s", ur + 1);
            for (int i = (int)strlen(call) - 1; i >= 0 && call[i] == ' '; --i) {
                call[i] = 0;
            }
            if (!rpt_find(call, ur[7]) && _stricmp(ur, s_ur_accepted) != 0) {
                wchar_t q[700];
                swprintf(q, 700, L"宛先「%hs」（%hs の %c）は、JARL の D-STAR レピーター一覧（%ls 現在）にありません。\n\n"
                                 L"「/」で始まる UR は、レピーターへのゲート越えです。%hs が個人局なら、種類を"
                                 L"「個人局（コールサイン指定）」にして「%hs」とだけ入れてください。レピーターでない宛先は、"
                                 L"RS-MS3W が「Failed to Connect Network」になります。\n\nこのままレピーターとして使いますか？",
                         ur, call, ur[7], s_rpt_date, call, call);
                if (MessageBoxW(s_wnd, q, L"dstar_pc - 宛先の確認", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
                    SetFocus(ctl(ID_URKIND));
                    return false;
                }
                snprintf(s_ur_accepted, sizeof(s_ur_accepted), "%s", ur);   /* asked once per destination */
            }
            snprintf(out, size, "%.8s", ur);
        }
    }
    if (bad) {
        MessageBoxW(s_wnd, bad, L"dstar_pc", MB_ICONINFORMATION);
        SetFocus(ctl(ID_UR));
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ reflector picker window */
#define ID_PICKSEARCH 3000
#define ID_PICKLIST   3001
#define ID_PICKINFO   3002
#define ID_PICKUPDATE 3003
static HWND s_pick_wnd;
static int s_pick_kind;                    /* 0 = reflectors (Pi-Star), 1 = JARL repeaters (RS-MS3W destination) */

static void pick_info(void)
{
    wchar_t path[MAX_PATH], s[200];
    hosts_path(path, HOST_FILES[0]);
    WIN32_FILE_ATTRIBUTE_DATA a;
    SYSTEMTIME st = { 0 };
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &a)) {
        FILETIME lt;
        FileTimeToLocalFileTime(&a.ftLastWriteTime, &lt);
        FileTimeToSystemTime(&lt, &st);
    }
    if (s_pick_kind == 1) {
        swprintf(s, 200, L"%d 件（JARL の D-STAR レピーター一覧、%ls 現在）。コールサインか地名で絞り込み、ダブルクリックか「選ぶ」",
                 s_rpt_n, s_rpt_date);
        SetWindowTextW(GetDlgItem(s_pick_wnd, ID_PICKINFO), s);
        return;
    }
    swprintf(s, 200, L"%d 件（Pi-Star の一覧）。名前か番号で絞り込み、ダブルクリックか「選ぶ」", s_refl_n);
    if (st.wYear) {
        swprintf(s, 200, L"%d 件（Pi-Star の一覧、%u/%02u/%02u）。名前か番号で絞り込み、ダブルクリックか「選ぶ」", s_refl_n,
                 st.wYear, st.wMonth, st.wDay);
    }
    SetWindowTextW(GetDlgItem(s_pick_wnd, ID_PICKINFO), s);
}

static void pick_fill(void)
{
    wchar_t q[64];
    char qa[64];
    GetWindowTextW(GetDlgItem(s_pick_wnd, ID_PICKSEARCH), q, 64);
    WideCharToMultiByte(CP_ACP, 0, q, -1, qa, sizeof(qa), NULL, NULL);
    for (char *c = qa; *c; ++c) {
        *c = (char)toupper((unsigned char)*c);
    }
    HWND lb = GetDlgItem(s_pick_wnd, ID_PICKLIST);
    SendMessageW(lb, WM_SETREDRAW, FALSE, 0);
    SendMessageW(lb, LB_RESETCONTENT, 0, 0);
    for (int i = 0; s_pick_kind == 1 && i < s_rpt_n; ++i) {   /* repeaters: callsign or place */
        const rpt_entry_t *e = &s_rpt[i];
        if (q[0] && !strstr(e->call, qa) && !wcsstr(e->place, q)) {
            continue;
        }
        wchar_t row[200];
        swprintf(row, 200, L"%hs %c\t%ls\t%ls%ls", e->call, e->mod, e->place, e->freq, e->net ? L" ◎" : L"");
        LRESULT at = SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)row);
        SendMessageW(lb, LB_SETITEMDATA, at, i);
    }
    for (int i = 0; s_pick_kind == 0 && i < s_refl_n; ++i) {
        const refl_entry_t *e = &s_refl[i];
        if (qa[0] && !strstr(e->name, qa) && !strstr(e->host, qa)) {
            continue;
        }
        wchar_t row[160];
        swprintf(row, 160, L"%hs\t%hs\t%ls", e->name, e->host, refl_protos(e));
        LRESULT at = SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)row);
        SendMessageW(lb, LB_SETITEMDATA, at, i);
    }
    SendMessageW(lb, LB_SETCURSEL, 0, 0);
    SendMessageW(lb, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(lb, NULL, TRUE);
}

static void pick_choose(void)
{
    HWND lb = GetDlgItem(s_pick_wnd, ID_PICKLIST);
    LRESULT sel = SendMessageW(lb, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) {
        return;
    }
    if (s_pick_kind == 1) {                        /* RS-MS3W: UR = "/" + callsign + module in the 8th character */
        const rpt_entry_t *r = &s_rpt[SendMessageW(lb, LB_GETITEMDATA, sel, 0)];
        char full[16];
        snprintf(full, sizeof(full), "/%-6.6s%c", r->call, r->mod);
        wchar_t w[16];
        MultiByteToWideChar(CP_ACP, 0, full, -1, w, 16);
        SetWindowTextW(ctl(ID_UR), w);
        rpt_hint(false);
        SendMessageW(s_pick_wnd, WM_CLOSE, 0, 0);
        SetFocus(ctl(ID_UR));
        return;
    }
    const refl_entry_t *e = &s_refl[SendMessageW(lb, LB_GETITEMDATA, sel, 0)];
    wchar_t name[16];
    MultiByteToWideChar(CP_ACP, 0, e->name, -1, name, 16);
    SendMessageW(ctl(ID_MODE), CB_SETCURSEL, 0, 0);    /* a reflector: reflector mode */
    update_mode_fields();
    SetWindowTextW(ctl(ID_NAME), name);                /* EN_CHANGE fills in host, protocol and the hint */
    refl_autofill(true);
    SendMessageW(s_pick_wnd, WM_CLOSE, 0, 0);
    SetFocus(ctl(ID_MODULE));
    SendMessageW(ctl(ID_MODULE), EM_SETSEL, 0, -1);
}

static LRESULT CALLBACK pick_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    LRESULT res;
    if (theme_message(h, msg, wp, lp, &res)) {
        return res;
    }
    switch (msg) {
    case WM_PAINT:
        paint_buffered(h, NULL, NULL);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == ID_PICKSEARCH && HIWORD(wp) == EN_CHANGE) {
            pick_fill();
        } else if (LOWORD(wp) == IDOK || (LOWORD(wp) == ID_PICKLIST && HIWORD(wp) == LBN_DBLCLK)) {
            pick_choose();
        } else if (LOWORD(wp) == ID_PICKUPDATE) {
            refl_update_start();
            SetWindowTextW(GetDlgItem(h, ID_PICKUPDATE), L"更新中…");
            EnableWindow(GetDlgItem(h, ID_PICKUPDATE), FALSE);
            SetWindowTextW(GetDlgItem(h, ID_PICKINFO), L"pistar.uk から一覧を取っています …");
        } else if (LOWORD(wp) == IDCANCEL) {
            SendMessageW(h, WM_CLOSE, 0, 0);
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        s_pick_wnd = NULL;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void pick_open(int kind)
{
    if (s_pick_wnd && s_pick_kind == kind) {
        SetForegroundWindow(s_pick_wnd);
        return;
    }
    if (s_pick_wnd) {
        DestroyWindow(s_pick_wnd);
        s_pick_wnd = NULL;
    }
    s_pick_kind = kind;
    s_pick_wnd = make_window(L"dstar_pc_pick", pick_proc,
                             kind == 1 ? L"宛先のレピーターを選ぶ（RS-MS3W）" : L"リフレクターを選ぶ",
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, 560, 560, s_wnd, CW_USEDEFAULT, 0);
    RECT sr;
    GetWindowRect(s_wnd, &sr);
    SetWindowPos(s_pick_wnd, NULL, sr.left + S(40), sr.top + S(40), 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    HWND keep = s_parent;
    s_parent = s_pick_wnd;
    s_cur_bg = C_BG;
    label(L"絞り込み", 16, 12, 70);
    field(ID_PICKSEARCH, 90, 12, 454, 20, true, false);
    HWND lb = add(L"LISTBOX", L"", WS_VSCROLL | WS_TABSTOP | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS, 16, 56,
                  528, 386, ID_PICKLIST);
    set_color(lb, L"bg", C_CARD);
    if (kind == 1) {
        SetPropW(lb, L"wide2", (HANDLE)1);         /* a long place in the 2nd column */
    }
    dark_control(lb, L"DarkMode_Explorer");
    note(L"", 16, 452, 528, 36, ID_PICKINFO);
    button(IDOK, L"選ぶ", K_BUTTON, 16, 506, 120, 36);
    button(ID_PICKUPDATE, L"一覧を更新", K_BUTTON, 146, 506, 150, 36);
    button(IDCANCEL, L"閉じる", K_BUTTON, 424, 506, 120, 36);
    s_parent = keep;
    s_cur_bg = C_BG;
    if (kind == 1) {
        ShowWindow(GetDlgItem(s_pick_wnd, ID_PICKUPDATE), SW_HIDE);   /* (made by make_jarl_list.py, not downloaded) */
    }
    char name[16], mod = 0;
    if (kind == 1) {
        char ur[16];
        get_a(ID_UR, ur, sizeof(ur));
        ur_split(ur, name, sizeof(name), &mod);
    } else {
        get_a(ID_NAME, name, sizeof(name));
    }
    pick_fill();
    pick_info();
    for (int i = 0; name[0] && i < SendMessageW(lb, LB_GETCOUNT, 0, 0); ++i) {   /* start at the current one */
        LRESULT k = SendMessageW(lb, LB_GETITEMDATA, i, 0);
        if (kind == 1 ? (!_stricmp(s_rpt[k].call, name) && (!mod || s_rpt[k].mod == mod))
                      : &s_refl[k] == refl_find(name)) {
            SendMessageW(lb, LB_SETCURSEL, i, 0);
            break;
        }
    }
    ShowWindow(s_pick_wnd, SW_SHOW);
    SetFocus(GetDlgItem(s_pick_wnd, ID_PICKSEARCH));
}

/* ------------------------------------------------------------------ settings window */
static card_set_t s_set_cards;

static int card(int x, int y, int h, const wchar_t *title)     /* returns the first row's y */
{
    RECT r = { x, y, x + 480, y + h };
    s_set_cards.cards[s_set_cards.n] = r;
    s_set_cards.titles[s_set_cards.n++] = title;
    s_cur_bg = C_CARD;
    return y + 34;
}

static void handle_command(WPARAM wp, LPARAM lp);

static LRESULT CALLBACK settings_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    LRESULT res;
    if (theme_message(h, msg, wp, lp, &res)) {
        return res;
    }
    switch (msg) {
    case WM_PAINT:
        paint_buffered(h, &s_set_cards, NULL);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == ID_SETCLOSE || LOWORD(wp) == IDCANCEL) {
            SendMessageW(h, WM_CLOSE, 0, 0);
        } else {
            handle_command(wp, lp);
        }
        return 0;
    case WM_CLOSE:
        save_settings();
        ShowWindow(h, SW_HIDE);
        update_status();
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void settings_open(void)
{
    if (!IsWindowVisible(s_set_wnd)) {
        place_beside(s_set_wnd);
        ShowWindow(s_set_wnd, SW_SHOW);
    }
    SetForegroundWindow(s_set_wnd);
}

/* The fields not on the main window (created hidden at start, so connect and save read them whether it is open). */
static void create_settings(void)
{
    s_set_wnd = make_window(L"dstar_pc_settings", settings_proc, L"dstar_pc - 設定",
                            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, 996, 530, s_wnd, CW_USEDEFAULT, 0);
    s_parent = s_set_wnd;
    s_set_cards.n = 0;

    /* left column */
    int y = card(12, 12, 120, L"自局");
    label(L"コールサイン", 28, y, 90);
    field(ID_MYCALL, 122, y, 110, 8, true, false);
    label(L"サフィックス", 250, y, 76);
    field(ID_SUFFIX, 328, y, 70, 4, true, false);
    y += 40;
    label(L"メッセージ", 28, y, 90);
    field(ID_MSG, 122, y, 354, 20, false, false);

    y = card(12, 144, 120, L"符号化");
    label(L"方式", 28, y, 90);
    HWND cd = combo(ID_CODER, 122, y, 220, CBS_DROPDOWNLIST);
    SendMessageW(cd, CB_ADDSTRING, 0, (LPARAM)L"内蔵（この PC）");
    SendMessageW(cd, CB_ADDSTRING, 0, (LPARAM)L"ESP32 など（DV3000）");
    y += 40;
    label(L"アドレス", 28, y, 90);
    field(ID_CODERADDR, 122, y, 170, 60, false, false);
    note(L"IP なら Wi-Fi、COM5 なら USB。調整もそちらへ", 302, y + 1, 176, 32, -1);

    y = card(12, 276, 200, L"Telegram（交信を WAV でスマホへ・スマホから送信）");
    toggle(ID_TGON, L"Telegram へ送る", 28, y + 2, 170);
    label(L"送る交信", 210, y, 70);
    HWND tf = combo(ID_TGFILTER, 284, y, 192, CBS_DROPDOWNLIST);
    SendMessageW(tf, CB_ADDSTRING, 0, (LPARAM)L"受信をすべて");
    SendMessageW(tf, CB_ADDSTRING, 0, (LPARAM)L"自分あて（UR＝自局）だけ");
    SendMessageW(tf, CB_SETCURSEL, 0, 0);
    y += 40;
    label(L"Bot トークン", 28, y, 90);
    HWND tk = field(ID_TGTOKEN, 122, y, 354, 120, false, false);
    SendMessageW(tk, EM_SETPASSWORDCHAR, L'●', 0);
    y += 40;
    label(L"チャット ID", 28, y, 90);
    field(ID_TGCHAT, 122, y, 120, 60, false, false);
    toggle(ID_TGOWN, L"自分の送信も", 252, y + 2, 120);
    button(ID_TGTEST, L"試しに送る", K_BUTTON, 380, y + 1, 96, 30);
    y += 40;
    toggle(ID_TGREMOTE, L"スマホから送信（ボイスメッセージ）", 28, y + 2, 260);
    toggle(ID_TGNOCONF, L"確認なしで送る", 300, y + 2, 176);

    /* right column */
    y = card(504, 12, 200, L"音声");
    label(L"マイク", 520, y, 90);
    HWND m = combo(ID_MIC, 614, y, 354, CBS_DROPDOWNLIST);
    y += 40;
    label(L"スピーカー", 520, y, 90);
    HWND sp = combo(ID_SPK, 614, y, 354, CBS_DROPDOWNLIST);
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
    y += 40;
    label(L"送信の音量 dB", 520, y, 90);
    field(ID_TXGAIN, 614, y, 60, 5, false, true);
    label(L"受信の音量 dB", 690, y, 90);
    field(ID_RXGAIN, 784, y, 60, 5, false, true);
    y += 40;
    label(L"バッファー ms", 520, y, 90);
    field(ID_JITTER, 614, y, 60, 5, false, true);
    toggle(ID_SAVEWAV, L"交信を WAV で保存（recordings）", 690, y + 2, 282);

    y = card(504, 224, 142, L"無線機（リフレクターのとき）");
    toggle(ID_RPLAY, L"受信を無線機で鳴らす", 520, y, 440);
    toggle(ID_RMON, L"自分の送信も無線機へ", 520, y + 34, 440);
    toggle(ID_RNET, L"無線機の送信をリフレクターへ", 520, y + 68, 440);

    s_cur_bg = C_BG;
    note(L"接続のしかた・COM ポート・リフレクター・UR は主画面で。変更は次の「接続」から使います（閉じると保存）。", 16, 488,
         820, 18, -1);
    button(ID_SETCLOSE, L"閉じる", K_BUTTON, 854, 480, 130, 36);
    s_parent = s_wnd;
}

/* ------------------------------------------------------------------ main window */
static void create_main(void)
{
    s_parent = s_wnd;
    s_cur_bg = C_BG;
    button(ID_TUNEBTN, L"調整", K_BUTTON, 703, 18, 73, 36);   /* the encoder tuning window (VERSION 1) */
    button(ID_SETBTN, L"設定", K_BUTTON, 786, 18, 73, 36);
    button(ID_CONNECT, L"接続", K_BUTTON, 869, 18, 73, 36);

    /* left card: where to (the fields of the earlier window, one to a row) */
    s_cur_bg = C_CARD;
    int y = FORM_R.top + 12;
    label(L"リフレクター", 34, y, 80);
    HWND lb = button(ID_REFLPICK, L"LIST", K_BUTTON, LIST_X, LIST_Y_REFL, 36, 26);
    SendMessageW(lb, WM_SETFONT, (WPARAM)s_small, TRUE);
    field(ID_NAME, 156, y, 153, 8, true, false);
    y += 36;
    label(L"モジュール", 34, y, 110);
    field(ID_MODULE, 156, y, 153, 1, true, false);
    y += 36;
    label(L"ホスト", 34, y, 110);
    field(ID_HOST, 156, y, 153, 120, false, false);
    y += 36;
    label(L"UR（宛先）", 34, y, 80);
    field(ID_UR, 156, y, 153, 9, true, false);    /* 9: "/JP4YEF A" is accepted and made "/JP4YEFA" */
    for (int id = ID_NAME; id <= ID_UR; ++id) {
        if (id == ID_NAME || id == ID_MODULE || id == ID_HOST || id == ID_UR) {
            SendMessageW(ctl(id), WM_SETFONT, (WPARAM)s_mono, TRUE);
        }
    }

    /* middle card: how (the kind of connection, the COM port, the protocol, the kind of UR) */
    y = CONN_R.top + 12;
    label(L"接続のしかた", 355, y, 84);
    HWND md = combo(ID_MODE, 441, y, 200, CBS_DROPDOWNLIST);
    SendMessageW(md, CB_ADDSTRING, 0, (LPARAM)L"リフレクター（XRF・XLX・DCS）");
    SendMessageW(md, CB_ADDSTRING, 0, (LPARAM)L"RS-MS3W（JARL 網・ターミナルモード、UR で宛先）");
    SendMessageW(md, CB_ADDSTRING, 0, (LPARAM)L"ローカル（ネットなし。無線機とだけ）");
    SendMessageW(md, CB_SETDROPPEDWIDTH, S(330), 0);
    y += 36;
    label(L"COM ポート", 355, y, 84);
    port_box(ID_COMPORT, 441, y, 200);
    y += 36;
    label(L"方式", 355, y, 84);
    HWND p = combo(ID_PROTO, 441, y, 200, CBS_DROPDOWNLIST);
    SendMessageW(p, CB_ADDSTRING, 0, (LPARAM)L"DExtra");
    SendMessageW(p, CB_ADDSTRING, 0, (LPARAM)L"DCS");
    y += 36;
    label(L"UR の種類", 355, y, 84);
    HWND uk = combo(ID_URKIND, 441, y, 200, CBS_DROPDOWNLIST);
    SendMessageW(uk, CB_ADDSTRING, 0, (LPARAM)L"レピーター（ゲート越え）");
    SendMessageW(uk, CB_ADDSTRING, 0, (LPARAM)L"個人局（コールサイン指定）");
    SetPropW(uk, L"ph", (HANDLE)L"山かけ・リフレクター");

    /* under the two cards: what the fields mean right now */
    s_cur_bg = C_BG;
    note(L"", 22, FORM_R.bottom + 5, 446, 18, ID_REFLHINT);
    HWND ch = add(L"STATIC", L"", SS_RIGHT | SS_NOPREFIX, 474, FORM_R.bottom + 5, 180, 18, ID_COMHINT);
    SendMessageW(ch, WM_SETFONT, (WPARAM)s_small, TRUE);
    set_color(ch, L"fg", C_MUTED);

    /* last heard (green, as on the display; in the level card) and the log (a black panel) */
    s_cur_bg = C_CARD;
    HWND hd = add(L"LISTBOX", L"", WS_VSCROLL | WS_HSCROLL | LBS_NOINTEGRALHEIGHT | LBS_NOSEL, HEARD_R.left + 14,
                  HEARD_R.top + 24, HEARD_R.right - HEARD_R.left - 22, HEARD_R.bottom - HEARD_R.top - 24, ID_HEARD);
    set_color(hd, L"fg", C_GREEN);
    s_cur_bg = C_PANEL;
    HWND lg = add(L"LISTBOX", L"", WS_VSCROLL | WS_HSCROLL | LBS_NOINTEGRALHEIGHT | LBS_NOSEL, LOG_R.left + 14,
                  LOG_R.top + 28, LOG_R.right - LOG_R.left - 22, LOG_R.bottom - LOG_R.top - 34, ID_LOG);
    set_color(lg, L"fg", C_LABEL);
    SendMessageW(hd, WM_SETFONT, (WPARAM)s_mono, TRUE);
    SendMessageW(lg, WM_SETFONT, (WPARAM)s_mono, TRUE);
    dark_control(hd, L"DarkMode_Explorer");
    dark_control(lg, L"DarkMode_Explorer");

    /* the PTT key, the state beside it, the radio's state at the right */
    s_cur_bg = C_BG;
    HWND ptt = button(ID_PTT, L"送信 PTT（F2）", K_PTT, 18, 502, 318, 88);
    SendMessageW(ptt, WM_SETFONT, (WPARAM)s_ptt, TRUE);
    HWND st = add(L"STATIC", L"未接続", SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, 358, 532, 300, 26, ID_STATUS);
    SendMessageW(st, WM_SETFONT, (WPARAM)s_big, TRUE);
    note(L"", 358, 560, 300, 34, ID_RXINFO);
    HWND rs = add(L"STATIC", L"", SS_RIGHT | SS_NOPREFIX, 672, 534, 270, 54, ID_RADIOSTAT);
    SendMessageW(rs, WM_SETFONT, (WPARAM)s_small, TRUE);
    set_color(rs, L"fg", C_MUTED);
}

static void handle_command(WPARAM wp, LPARAM lp)
{
    switch (LOWORD(wp)) {
    case ID_CONNECT:
        do_connect();
        break;
    case ID_SETBTN:
        settings_open();
        break;
    case ID_TUNEBTN:
        tune_open();
        break;
    case ID_TGTEST: {                          /* a text message with the fields as they are now */
        char token[128], chat[64];
        get_a(ID_TGTOKEN, token, sizeof(token));
        get_a(ID_TGCHAT, chat, sizeof(chat));
        engine_log("Telegram: sending a test message ...");
        tg_send_text(token, chat, "dstar_pc: Telegram test (calls will arrive here as WAV files)", engine_log);
        break;
    }
    case ID_PTT:
        toggle_ptt();
        break;
    case ID_REFLPICK:
        pick_open(SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0) == 1 ? 1 : 0);
        break;
    case ID_URKIND:
        if (HIWORD(wp) == CBN_SELCHANGE) {
            s_ur_kind = SendMessageW(ctl(ID_URKIND), CB_GETCURSEL, 0, 0) == 1;
            update_mode_fields();              /* UR（宛先）の「LIST」 is for repeaters */
            SetFocus(ctl(ID_UR));
        }
        break;
    case ID_UR:
        if (SendMessageW(ctl(ID_MODE), CB_GETCURSEL, 0, 0) == 1 && !s_loading &&
            (HIWORD(wp) == EN_CHANGE || HIWORD(wp) == EN_KILLFOCUS)) {
            rpt_hint(HIWORD(wp) == EN_KILLFOCUS);  /* leaving the field completes "JP4YEF" -> "/JP4YEFA" */
        }
        break;
    case ID_NAME:
        if (HIWORD(wp) == EN_CHANGE && !s_loading) {
            refl_autofill(true);               /* a known reflector: its host and protocol */
        }
        break;
    case ID_COMPICK:
        pick_port();                           /* the ports present now (a cable plugged in since is listed) */
        break;
    case ID_MODE:
    case ID_CODER:
        if (HIWORD(wp) == CBN_SELCHANGE) {
            update_mode_fields();
        }
        break;
    }
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    LRESULT res;
    if (theme_message(h, msg, wp, lp, &res)) {
        return res;
    }
    switch (msg) {
    case WM_CREATE:
        s_wnd = h;
        create_main();
        create_settings();
        refl_load();
        rpt_load();
        s_loading = true;
        load_settings();
        s_loading = false;
        refl_autofill(false);
        update_mode_fields();
        update_status();
        SetTimer(h, ID_TIMER, 100, NULL);
        return 0;
    case WM_PAINT:
        paint_buffered(h, &s_main_cards, main_extra);
        return 0;
    case WM_TIMER:
        update_status();
        return 0;
    case WM_APP_LOG:
        append_log((const char *)lp);
        free((void *)lp);
        return 0;
    case WM_APP_HOSTS: {                       /* the list download finished */
        for (int k = 0; k < 3; ++k) {
            if (s_upd_result[k][0]) {
                append_logw(s_upd_result[k]);
            }
        }
        refl_load();
        refl_autofill(false);
        InterlockedExchange(&s_updating, 0);
        HWND owner = s_wnd;
        if (s_pick_wnd) {
            pick_fill();
            pick_info();
            SetWindowTextW(GetDlgItem(s_pick_wnd, ID_PICKUPDATE), L"一覧を更新");
            EnableWindow(GetDlgItem(s_pick_wnd, ID_PICKUPDATE), TRUE);
            owner = s_pick_wnd;
        }
        wchar_t m[200];
        swprintf(m, 200, wp == 3 ? L"一覧を更新しました（%d 件）。" :
                         L"一覧の一部か全部を取れませんでした（取れたファイル %d / 3）。ログに理由があります。"
                         L"インターネットにつながっているか確かめてください。",
                 wp == 3 ? s_refl_n : (int)wp);
        MessageBoxW(owner, m, L"リフレクターの一覧", wp == 3 ? MB_ICONINFORMATION : MB_ICONWARNING);
        return 0;
    }
    case WM_LBUTTONUP: {                       /* the summary card opens the settings */
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        RECT r = rect_s(INFO_R.left, INFO_R.top, INFO_R.right - INFO_R.left, INFO_R.bottom - INFO_R.top);
        if (PtInRect(&r, pt)) {
            settings_open();
        }
        return 0;
    }
    case WM_COMMAND:
        handle_command(wp, lp);
        return 0;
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

static HFONT make_font(const LOGFONTW *base, int px, int weight)
{
    LOGFONTW f = *base;
    f.lfHeight = -S(px);
    f.lfWeight = weight;
    f.lfQuality = CLEARTYPE_QUALITY;
    return CreateFontIndirectW(&f);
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

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    dark_init();
    gdiplus_init();
    NONCLIENTMETRICSW ncm;
    memset(&ncm, 0, sizeof(ncm));
    ncm.cbSize = sizeof(ncm);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    s_font = make_font(&ncm.lfMessageFont, 13, FW_NORMAL);
    s_small = make_font(&ncm.lfMessageFont, 12, FW_NORMAL);
    s_val = make_font(&ncm.lfMessageFont, 15, FW_MEDIUM);
    s_big = make_font(&ncm.lfMessageFont, 17, FW_SEMIBOLD);
    s_ptt = make_font(&ncm.lfMessageFont, 25, FW_BOLD);
    {   /* the display's own face: fixed pitch, the big line bold italic */
        LOGFONTW mono = ncm.lfMessageFont;
        wcscpy(mono.lfFaceName, L"Consolas");
        mono.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
        s_mono = make_font(&mono, 14, FW_NORMAL);
        mono.lfItalic = TRUE;
        s_hero = make_font(&mono, 58, FW_BOLD);
    }

    HWND w = make_window(L"dstar_pc", wndproc, L"dstar_pc " DSTAR_PC_VERSION_W L" - D-STAR（ソフトウェア AMBE）",
                         WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, MAIN_W, MAIN_H, NULL,
                         CW_USEDEFAULT, CW_USEDEFAULT);
    ShowWindow(w, show);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (m.message == WM_KEYDOWN && m.wParam == VK_F2 && !(m.lParam & (1 << 30))) {
            toggle_ptt();                         /* F2 anywhere in the program (key repeat ignored) */
            continue;
        }
        if (s_pick_wnd && IsDialogMessageW(s_pick_wnd, &m)) {   /* Enter = 選ぶ, Esc = 閉じる */
            continue;
        }
        if (s_tune_wnd && IsDialogMessageW(s_tune_wnd, &m)) {   /* Tab, Enter = 確定, Esc = 閉じる */
            continue;
        }
        if (s_set_wnd && IsWindowVisible(s_set_wnd) && IsDialogMessageW(s_set_wnd, &m)) {
            continue;
        }
        if (IsDialogMessageW(s_wnd, &m)) {        /* Tab between the controls */
            continue;
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
