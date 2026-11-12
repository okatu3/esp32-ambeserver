#pragma once
/* Telegram -> D-STAR: while connected, the bot is polled (getUpdates); a voice message or WAV from the
 * configured chat only is decoded to 8 kHz, and - after [送信] on the phone, unless confirm is false -
 * handed to the engine, which transmits it when the channel is free. Progress is shown on the phone. */
#include <stdbool.h>
#include "telegram.h"

void tg_remote_start(const char *token, const char *chat_id, bool confirm, tg_log_fn log);
void tg_remote_stop(void);
