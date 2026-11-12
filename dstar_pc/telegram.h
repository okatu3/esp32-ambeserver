#pragma once
/* Sends recordings of calls to a Telegram chat (a bot made with @BotFather): each call as a WAV document with a
 * caption (who called whom, where, when, how long), so it can be played on a phone. Uploads run on their own
 * thread one after another, so the station never waits for the network; a failed upload is only logged. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*tg_log_fn)(const char *line);

/* pcm: 8 kHz mono 16 bit, taken over (freed after the upload); caption and file name in UTF-8 / ASCII. */
void tg_send_wav(const char *token, const char *chat_id, int16_t *pcm, uint32_t samples, const char *caption,
                 const char *filename, tg_log_fn log);
/* A text message, e.g. the settings window's test; the result is logged. */
void tg_send_text(const char *token, const char *chat_id, const char *text, tg_log_fn log);
/* Waits up to ms for the uploads still queued (dstar_cli before it exits). */
void tg_flush(unsigned ms);

/* ---- shared with tg_remote.c */
typedef struct { char *p; size_t n, cap; bool bad; } tg_buf_t;
void tg_buf_put(tg_buf_t *b, const void *d, size_t n);
void tg_buf_field(tg_buf_t *b, const char *name, const char *value);   /* a multipart form field */
void tg_buf_end(tg_buf_t *b);                                          /* the closing boundary */
bool tg_token_ok(const char *token);
/* One request to the Bot API: GET when body is NULL, else a multipart POST. path is the part after
 * "/bot<token>/" (e.g. "getUpdates?timeout=20"), or after "/file/bot<token>/" when file is true.
 * Returns the reply (malloc'd, 0-terminated, caller frees) or NULL; *status is the HTTP status (0 = no
 * connection). abort_slot (may be NULL): the request handle is kept there while it runs, so another thread
 * can close it (tg_http_abort) to end a long poll at once. */
char *tg_http(const char *token, const char *path, bool file, const tg_buf_t *body, unsigned timeout_ms,
              size_t *len, unsigned long *status, void *volatile *abort_slot);
void tg_http_abort(void *volatile *abort_slot);
void tg_describe(const char *reply, char *out, size_t n);   /* the "description" of an error reply */
bool tg_reply_ok(const char *reply);                         /* "ok": true */
