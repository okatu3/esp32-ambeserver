#pragma once
/* PC build: ESP-IDF logging mapped to stderr (the protocol stream is UDP, never the console). */
#include <stdio.h>
#define ESP_LOG_LINE_(lvl, tag, ...) do { fprintf(stderr, "[" lvl "] %s: ", tag); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#define ESP_LOGI(tag, ...) ESP_LOG_LINE_("I", tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) ESP_LOG_LINE_("W", tag, __VA_ARGS__)
#define ESP_LOGE(tag, ...) ESP_LOG_LINE_("E", tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) do {} while (0)
