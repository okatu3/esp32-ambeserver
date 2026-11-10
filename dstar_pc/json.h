#pragma once
/* A small read-only JSON reader for the Telegram Bot API replies: parses a document into a flat node table;
 * values are looked up by key / index. Numbers are kept as their text (chat ids do not fit a double exactly). */
#include <stdbool.h>
#include <stddef.h>

typedef enum { JN_NULL, JN_BOOL, JN_NUM, JN_STR, JN_ARR, JN_OBJ } json_kind_t;

typedef struct {
    json_kind_t kind;
    const char *p;      /* JN_STR: inside the quotes (still escaped); JN_NUM / JN_BOOL: the literal */
    int len;
    int key;            /* node index of this value's key (a JN_STR) in an object, -1 otherwise */
    int next;           /* next sibling, -1 = last */
    int child;          /* JN_ARR / JN_OBJ: first member, -1 = empty */
} json_node_t;

typedef struct {
    json_node_t *n;
    int count, cap;
} json_t;

bool json_parse(json_t *j, const char *text);         /* the text must outlive j; false = not valid JSON */
void json_free(json_t *j);
int json_get(const json_t *j, int obj, const char *key);       /* -1 = none (or obj is not an object) */
int json_path(const json_t *j, int node, const char *path);    /* "message.chat.id", -1 = none */
int json_at(const json_t *j, int arr, int index);
/* text of a string (unescaped, UTF-8) or the literal of a number / bool; "" when node < 0 */
const char *json_text(const json_t *j, int node, char *out, size_t n);
long long json_int(const json_t *j, int node, long long def);
