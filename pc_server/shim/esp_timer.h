#pragma once
/* PC build: esp_timer_get_time() (microseconds since start) on the Windows performance counter. */
#include <stdint.h>
int64_t esp_timer_get_time(void);
