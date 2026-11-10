#include "tg_remote.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "audio_file.h"
#include "engine.h"
#include "json.h"

#define MAX_SEND_S      60        /* longest recording we transmit */
#define CONFIRM_MS      120000    /* an unanswered question expires after 2 min */
#define STALE_S         120       /* messages older than this (sent while we were off) are ignored */
#define MAX_FILE        (20u << 20)

static HANDLE s_th;
static volatile LONG s_quit;
static void *volatile s_slot;
static char s_token[128], s_chat[64];
static bool s_confirm;
static tg_log_fn s_log;
static unsigned s_next_id;

static struct {                   /* waiting for [送信] / [やめる] */
    bool on;
    unsigned id;
    int16_t *pcm;
    uint32_t n;
    long long msg;
    DWORD since;
} P;

static struct {                   /* handed to the engine */
    bool on;
    unsigned id;
    long long msg;
    remote_state_t last;
    float seconds;
    char target[96];
} H;

static void logf_(const char *fmt, ...)
{
    if (!s_log) {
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
    s_log(line);
}

/* ------------------------------------------------------------------ Bot API calls */
static char *call(const char *path, tg_buf_t *body, unsigned timeout_ms, unsigned long *status)
{
    unsigned long st;
    char *r = tg_http(s_token, path, false, body, timeout_ms, NULL, status ? status : &st, &s_slot);
    if (body) {
        free(body->p);
        memset(body, 0, sizeof(*body));
    }
    return r;
}

static long long send_text(const char *text, const char *markup)
{
    tg_buf_t b = { 0 };
    tg_buf_field(&b, "chat_id", s_chat);
    tg_buf_field(&b, "text", text);
    if (markup) {
        tg_buf_field(&b, "reply_markup", markup);
    }
    tg_buf_end(&b);
    unsigned long st;
    char *r = call("sendMessage", &b, 20000, &st);
    long long id = 0;
    json_t j;
    if (r && json_parse(&j, r)) {
        id = json_int(&j, json_path(&j, 0, "result.message_id"), 0);
        json_free(&j);
    }
    if (!id) {
        char d[160];
        tg_describe(r, d, sizeof(d));
        logf_("[W] Telegram: message not sent (HTTP %lu%s%s)", st, d[0] ? ": " : "", d);
    }
    free(r);
    return id;
}

static void edit_text(long long msg, const char *text)
{
    if (!msg) {
        send_text(text, NULL);
        return;
    }
    char id[24];
    snprintf(id, sizeof(id), "%lld", msg);
    tg_buf_t b = { 0 };
    tg_buf_field(&b, "chat_id", s_chat);
    tg_buf_field(&b, "message_id", id);
    tg_buf_field(&b, "text", text);      /* (no reply_markup: the buttons go away) */
    tg_buf_end(&b);
    free(call("editMessageText", &b, 20000, NULL));
}

static void answer_cb(const char *cb_id, const char *text)
{
    tg_buf_t b = { 0 };
    tg_buf_field(&b, "callback_query_id", cb_id);
    tg_buf_field(&b, "text", text);
    tg_buf_end(&b);
    free(call("answerCallbackQuery", &b, 20000, NULL));
}

/* ------------------------------------------------------------------ texts shown on the phone */
static const char *why_ja(const char *why)
{
    if (!strncmp(why, "cancelled", 9)) return "取り消しました";
    if (!strncmp(why, "disconnected", 12)) return "dstar_pc が切断されました";
    if (!strncmp(why, "not connected", 13)) return "3 分間、つながっていませんでした";
    if (!strncmp(why, "the channel was busy", 20)) return "3 分間、ずっと交信中でした";
    if (!strncmp(why, "stopped", 7)) return "途中で止まりました（送信時間の上限か、つながりが切れた）";
    return why;
}

static void status_text(char *out, size_t n)
{
    char target[96];
    engine_target(target, sizeof(target));
    const char *what = "待ち受け中";
    if (P.on) {
        what = "確認待ちの録音があります";
    } else if (H.on && H.last == REM_SENDING) {
        what = "送信中";
    } else if (H.on) {
        what = "送信の順番待ち（チャンネルが空くのを待っています）";
    }
    snprintf(out, n, "dstar_pc：%s\n送信先：%s\n確認：%s", what, target, s_confirm ? "あり" : "なし");
}

/* ------------------------------------------------------------------ handing a recording to the engine */
static void hand(unsigned id, int16_t *pcm, uint32_t n, long long msg)
{
    char text[300];
    engine_target(H.target, sizeof(H.target));
    float secs = n / 8000.0f;
    logf_("Telegram: a %.1f s recording is handed over (sent when the channel is free)", secs);
    if (!engine_remote_tx(pcm, n, id)) {       /* (pcm is freed either way) */
        snprintf(text, sizeof(text), "送れません：dstar_pc が接続していないか、前の送信がまだ終わっていません。");
        edit_text(msg, text);
        return;
    }
    H.on = true;
    H.id = id;
    H.last = REM_WAITING;
    H.seconds = secs;
    snprintf(text, sizeof(text), "送信の順番待ち：%.1f 秒\n送信先：%s\n（受信中なら、終わってから送ります）", H.seconds,
             H.target);
    if (msg) {
        edit_text(msg, text);
        H.msg = msg;
    } else {
        H.msg = send_text(text, NULL);
    }
}

static void watch_engine(void)
{
    if (!H.on) {
        return;
    }
    unsigned id;
    float sec;
    char why[120], text[300];
    remote_state_t st = engine_remote_state(&id, &sec, why, sizeof(why));
    if (id != H.id || st == H.last) {
        return;
    }
    H.last = st;
    switch (st) {
    case REM_SENDING:
        snprintf(text, sizeof(text), "送信中…（%.1f 秒）\n送信先：%s", H.seconds, H.target);
        edit_text(H.msg, text);
        break;
    case REM_DONE:
        snprintf(text, sizeof(text), "送信しました：%.1f 秒\n送信先：%s", sec, H.target);
        edit_text(H.msg, text);
        H.on = false;
        break;
    case REM_FAILED:
        snprintf(text, sizeof(text), "送れませんでした：%s", why_ja(why));
        edit_text(H.msg, text);
        logf_("[W] Telegram: the recording was not transmitted (%s)", why);
        H.on = false;
        break;
    default:
        break;
    }
}

static void drop_pending(const char *text)
{
    if (P.on) {
        edit_text(P.msg, text);
        free(P.pcm);
        memset(&P, 0, sizeof(P));
    }
}

/* ------------------------------------------------------------------ updates */
static bool safe_id(const char *s)   /* file ids and paths go into the URL */
{
    if (!s[0]) {
        return false;
    }
    for (; *s; ++s) {
        if (!((*s >= '0' && *s <= '9') || (*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || *s == '_' ||
              *s == '-' || *s == '/' || *s == '.')) {
            return false;
        }
    }
    return true;
}

static uint8_t *download(const char *file_id, size_t *len, char *err, size_t errn)
{
    char path[400], fpath[300];
    if (!safe_id(file_id)) {
        snprintf(err, errn, "ファイルの番号が読めません");
        return NULL;
    }
    snprintf(path, sizeof(path), "getFile?file_id=%s", file_id);
    char *r = call(path, NULL, 20000, NULL);
    json_t j;
    fpath[0] = 0;
    if (r && json_parse(&j, r)) {
        json_text(&j, json_path(&j, 0, "result.file_path"), fpath, sizeof(fpath));
        json_free(&j);
    }
    free(r);
    if (!safe_id(fpath)) {
        snprintf(err, errn, "ファイルを取れませんでした（20 MB を超えるファイルは取れません）");
        return NULL;
    }
    unsigned long st;
    char *data = tg_http(s_token, fpath, true, NULL, 60000, len, &st, &s_slot);
    if (!data || st != 200) {
        free(data);
        snprintf(err, errn, "ファイルを取れませんでした（HTTP %lu）", st);
        return NULL;
    }
    return (uint8_t *)data;
}

static const char HELP[] =
    "dstar_pc の Telegram 送信です。\n"
    "・ボイスメッセージ（マイクのボタン）か WAV ファイルを送ると、確認のあと D-STAR で送信します（60 秒まで）。\n"
    "・/status いまの状態と送信先\n"
    "・/cancel 確認待ち・順番待ちの送信を取り消す\n"
    "文字のメッセージは、まだ送信できません。";

static void on_message(const json_t *j, int m)
{
    char chat[64], text[600];
    json_text(j, json_path(j, m, "chat.id"), chat, sizeof(chat));
    if (strcmp(chat, s_chat) != 0) {
        logf_("[W] Telegram: ignored a message from another chat (%s)", chat);
        return;
    }
    long long date = json_int(j, json_get(j, m, "date"), 0);
    if (date && (long long)time(NULL) - date > STALE_S) {
        logf_("Telegram: ignored a message sent %lld s ago (before connecting)", (long long)time(NULL) - date);
        return;
    }
    char file_id[300] = "", kind[16] = "", mime[64] = "", name[128] = "";
    long long size = 0;
    int v = json_get(j, m, "voice");
    int d = json_get(j, m, "document");
    int a = json_get(j, m, "audio");
    int f = v >= 0 ? v : (d >= 0 ? d : a);
    if (f >= 0) {
        json_text(j, json_get(j, f, "file_id"), file_id, sizeof(file_id));
        json_text(j, json_get(j, f, "mime_type"), mime, sizeof(mime));
        json_text(j, json_get(j, f, "file_name"), name, sizeof(name));
        size = json_int(j, json_get(j, f, "file_size"), 0);
        snprintf(kind, sizeof(kind), "%s", v >= 0 ? "voice" : (d >= 0 ? "document" : "audio"));
    }
    if (f < 0) {
        char t[200];
        json_text(j, json_get(j, m, "text"), t, sizeof(t));
        if (!strncmp(t, "/status", 7)) {
            status_text(text, sizeof(text));
            send_text(text, NULL);
        } else if (!strncmp(t, "/cancel", 7)) {
            bool any = P.on || H.on;
            drop_pending("取り消しました（送っていません）");
            if (H.on && H.last == REM_WAITING) {
                engine_remote_cancel();
            }
            if (!any) {
                send_text("取り消すものはありません。", NULL);
            }
        } else if (!strncmp(t, "/start", 6) || !strncmp(t, "/help", 5)) {
            send_text(HELP, NULL);
        } else {
            send_text("文字のメッセージは、まだ D-STAR で送れません。ボイスメッセージ（マイクのボタン）か WAV を送ってください。",
                      NULL);
        }
        return;
    }
    bool is_wav = strstr(mime, "wav") || (strlen(name) > 4 && !_stricmp(name + strlen(name) - 4, ".wav"));
    bool is_ogg = strstr(mime, "ogg") || strstr(mime, "opus") ||
                  (strlen(name) > 4 && (!_stricmp(name + strlen(name) - 4, ".ogg") ||
                                        !_stricmp(name + strlen(name) - 4, ".oga"))) ||
                  (strlen(name) > 5 && !_stricmp(name + strlen(name) - 5, ".opus"));
    if (v < 0 && !is_wav && !is_ogg) {
        snprintf(text, sizeof(text), "この形式（%s）は送れません。ボイスメッセージか WAV を送ってください。",
                 mime[0] ? mime : (name[0] ? name : "?"));
        send_text(text, NULL);
        return;
    }
    if (size > (long long)MAX_FILE) {
        send_text("ファイルが大きすぎます（20 MB まで）。", NULL);
        return;
    }
    if (H.on) {
        send_text("前の送信がまだ終わっていません。終わってから送ってください（/cancel で取り消し）。", NULL);
        return;
    }
    logf_("Telegram: %s received, downloading", kind);
    char err[200];
    size_t len = 0;
    uint8_t *data = download(file_id, &len, err, sizeof(err));
    uint32_t n = 0;
    int16_t *pcm = NULL;
    if (data) {
        char e2[160];
        pcm = audio_file_decode(data, len, &n, e2, sizeof(e2));
        free(data);
        if (!pcm) {
            snprintf(err, sizeof(err), "音声を読めませんでした（%s）", e2);
        }
    }
    if (!pcm) {
        send_text(err, NULL);
        logf_("[W] Telegram: %s", err);
        return;
    }
    float secs = n / 8000.0f;
    if (secs > MAX_SEND_S || secs < 0.5f) {
        free(pcm);
        snprintf(text, sizeof(text), secs < 0.5f ? "短すぎます（%.1f 秒）。" : "長すぎます（%.0f 秒）。60 秒までにしてください。",
                 secs);
        send_text(text, NULL);
        return;
    }
    float g = audio_normalize(pcm, n);
    logf_("Telegram: %.1f s of audio, level adjusted %+.1f dB", secs, g);
    unsigned id = ++s_next_id;
    char target[96];
    engine_target(target, sizeof(target));
    if (!s_confirm) {
        hand(id, pcm, n, 0);
        return;
    }
    drop_pending("新しい録音に置き換えました（これは送っていません）");
    char markup[200];
    snprintf(markup, sizeof(markup),
             "{\"inline_keyboard\":[[{\"text\":\"送信\",\"callback_data\":\"tx:%u\"},"
             "{\"text\":\"やめる\",\"callback_data\":\"no:%u\"}]]}", id, id);
    snprintf(text, sizeof(text), "受け取りました：%.1f 秒\n送信先：%s\nD-STAR で送信しますか？（2 分で取り消し）", secs, target);
    long long msg = send_text(text, markup);
    if (!msg) {
        free(pcm);
        return;
    }
    P.on = true;
    P.id = id;
    P.pcm = pcm;
    P.n = n;
    P.msg = msg;
    P.since = GetTickCount();
}

static void on_callback(const json_t *j, int c)
{
    char cb_id[80], data[40], chat[64];
    json_text(j, json_get(j, c, "id"), cb_id, sizeof(cb_id));
    json_text(j, json_get(j, c, "data"), data, sizeof(data));
    json_text(j, json_path(j, c, "message.chat.id"), chat, sizeof(chat));
    if (strcmp(chat, s_chat) != 0) {
        answer_cb(cb_id, "この操作はできません");
        return;
    }
    unsigned id = (unsigned)strtoul(data + (strlen(data) > 3 ? 3 : 0), NULL, 10);
    if (!P.on || P.id != id) {
        answer_cb(cb_id, "この録音は、もう有効ではありません");
        return;
    }
    if (!strncmp(data, "tx:", 3)) {
        answer_cb(cb_id, "送信します");
        long long msg = P.msg;
        int16_t *pcm = P.pcm;
        uint32_t n = P.n;
        memset(&P, 0, sizeof(P));
        logf_("Telegram: [送信] pressed");
        hand(id, pcm, n, msg);
    } else {
        answer_cb(cb_id, "やめました");
        drop_pending("やめました（送っていません）");
        logf_("Telegram: [やめる] pressed");
    }
}

/* ------------------------------------------------------------------ the polling thread */
static void nap(unsigned ms)
{
    for (unsigned t = 0; t < ms && !s_quit; t += 100) {
        Sleep(100);
    }
}

static DWORD WINAPI poll_thread(LPVOID arg)
{
    (void)arg;
    long long offset = 0;
    bool warned = false;
    /* updates from before we connected are skipped: nothing old is ever transmitted */
    unsigned long st;
    char *r = call("getUpdates?offset=-1&timeout=0", NULL, 20000, &st);
    json_t j;
    if (r && json_parse(&j, r)) {
        int u = json_at(&j, json_get(&j, 0, "result"), 0);
        if (u >= 0) {
            offset = json_int(&j, json_get(&j, u, "update_id"), 0) + 1;
        }
        json_free(&j);
    }
    if (st != 200 && !s_quit) {
        char d[160];
        tg_describe(r, d, sizeof(d));
        logf_("[W] Telegram bot: HTTP %lu%s%s", st, d[0] ? ": " : "", d);
    }
    free(r);
    if (!s_quit) {
        char target[96], text[300];
        engine_target(target, sizeof(target));
        snprintf(text, sizeof(text),
                 "dstar_pc：接続しました（%s）。ボイスメッセージか WAV を送ると、%sD-STAR で送信します。/help で使い方。",
                 target, s_confirm ? "確認のあと " : "すぐに ");
        send_text(text, NULL);
        logf_("Telegram: voice messages from chat %s will be transmitted (%s)", s_chat,
              s_confirm ? "after [送信] on the phone" : "without asking");
    }
    while (!s_quit) {
        int wait_s = P.on || H.on ? 1 : 20;   /* short polls while something is under way */
        char path[200];
        snprintf(path, sizeof(path),
                 "getUpdates?offset=%lld&timeout=%d&allowed_updates=%%5B%%22message%%22%%2C%%22callback_query%%22%%5D",
                 offset, wait_s);
        r = call(path, NULL, (unsigned)(wait_s + 15) * 1000, &st);
        if (s_quit) {
            free(r);
            break;
        }
        if (st != 200 || !r || !json_parse(&j, r)) {
            if (!warned) {
                char d[160];
                tg_describe(r, d, sizeof(d));
                logf_("[W] Telegram bot: %s%lu%s%s (retrying)", st ? "HTTP " : "no connection, ", st, d[0] ? ": " : "", d);
                warned = true;
            }
            free(r);
            nap(5000);
            continue;
        }
        warned = false;
        int res = json_get(&j, 0, "result");
        for (int u = json_at(&j, res, 0); u >= 0 && !s_quit; u = j.n[u].next) {
            offset = json_int(&j, json_get(&j, u, "update_id"), offset - 1) + 1;
            int m = json_get(&j, u, "message");
            int c = json_get(&j, u, "callback_query");
            if (m >= 0) {
                on_message(&j, m);
            } else if (c >= 0) {
                on_callback(&j, c);
            }
        }
        json_free(&j);
        free(r);
        if (P.on && GetTickCount() - P.since > CONFIRM_MS) {
            drop_pending("時間切れ（2 分）：送っていません");
            logf_("Telegram: the question expired, nothing transmitted");
        }
        watch_engine();
    }
    return 0;
}

void tg_remote_start(const char *token, const char *chat_id, bool confirm, tg_log_fn log)
{
    tg_remote_stop();
    if (!tg_token_ok(token) || !chat_id[0]) {
        return;
    }
    snprintf(s_token, sizeof(s_token), "%s", token);
    snprintf(s_chat, sizeof(s_chat), "%s", chat_id);
    s_confirm = confirm;
    s_log = log;
    memset(&P, 0, sizeof(P));
    memset(&H, 0, sizeof(H));
    InterlockedExchange(&s_quit, 0);
    s_th = CreateThread(NULL, 0, poll_thread, NULL, 0, NULL);
}

void tg_remote_stop(void)
{
    if (!s_th) {
        return;
    }
    InterlockedExchange(&s_quit, 1);
    tg_http_abort(&s_slot);                     /* ends a long poll at once */
    if (WaitForSingleObject(s_th, 5000) != WAIT_OBJECT_0) {
        tg_http_abort(&s_slot);
        WaitForSingleObject(s_th, 5000);
    }
    CloseHandle(s_th);
    s_th = NULL;
    if (P.on) {
        free(P.pcm);
        memset(&P, 0, sizeof(P));
    }
    /* (through the upload queue, so stopping does not wait for it) */
    tg_send_text(s_token, s_chat, "dstar_pc：切断しました（Telegram からの送信は受け付けません）", NULL);
}
