#include "json.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    json_t *j;
    const char *s;
    int depth;
} parser_t;

static void ws(parser_t *p)
{
    while (*p->s == ' ' || *p->s == '\t' || *p->s == '\n' || *p->s == '\r') {
        p->s++;
    }
}

static int add(parser_t *p, json_kind_t k)
{
    json_t *j = p->j;
    if (j->count == j->cap) {
        int cap = j->cap ? j->cap * 2 : 256;
        json_node_t *n = realloc(j->n, (size_t)cap * sizeof(*n));
        if (!n) {
            return -1;
        }
        j->n = n;
        j->cap = cap;
    }
    json_node_t *n = &j->n[j->count];
    memset(n, 0, sizeof(*n));
    n->kind = k;
    n->key = n->next = n->child = -1;
    return j->count++;
}

static int value(parser_t *p);

static int string(parser_t *p)
{
    if (*p->s != '"') {
        return -1;
    }
    const char *b = ++p->s;
    while (*p->s && *p->s != '"') {
        if (*p->s == '\\') {
            if (!p->s[1]) {
                return -1;
            }
            p->s++;
        }
        p->s++;
    }
    if (*p->s != '"') {
        return -1;
    }
    int i = add(p, JN_STR);
    if (i < 0) {
        return -1;
    }
    p->j->n[i].p = b;
    p->j->n[i].len = (int)(p->s - b);
    p->s++;
    return i;
}

static int members(parser_t *p, json_kind_t k, char close)
{
    int i = add(p, k);
    if (i < 0 || ++p->depth > 64) {
        return -1;
    }
    p->s++;
    ws(p);
    int last = -1;
    if (*p->s == close) {
        p->s++;
        p->depth--;
        return i;
    }
    for (;;) {
        ws(p);
        int key = -1;
        if (k == JN_OBJ) {
            key = string(p);
            if (key < 0) {
                return -1;
            }
            ws(p);
            if (*p->s++ != ':') {
                return -1;
            }
        }
        int v = value(p);
        if (v < 0) {
            return -1;
        }
        p->j->n[v].key = key;
        if (last < 0) {
            p->j->n[i].child = v;
        } else {
            p->j->n[last].next = v;
        }
        last = v;
        ws(p);
        if (*p->s == ',') {
            p->s++;
            continue;
        }
        if (*p->s == close) {
            p->s++;
            p->depth--;
            return i;
        }
        return -1;
    }
}

static int literal(parser_t *p, json_kind_t k, const char *word)
{
    size_t n = strlen(word);
    if (strncmp(p->s, word, n)) {
        return -1;
    }
    int i = add(p, k);
    if (i >= 0) {
        p->j->n[i].p = p->s;
        p->j->n[i].len = (int)n;
    }
    p->s += n;
    return i;
}

static int value(parser_t *p)
{
    ws(p);
    switch (*p->s) {
    case '{': return members(p, JN_OBJ, '}');
    case '[': return members(p, JN_ARR, ']');
    case '"': return string(p);
    case 't': return literal(p, JN_BOOL, "true");
    case 'f': return literal(p, JN_BOOL, "false");
    case 'n': return literal(p, JN_NULL, "null");
    default: break;
    }
    const char *b = p->s;
    if (*p->s == '-') {
        p->s++;
    }
    while ((*p->s >= '0' && *p->s <= '9') || *p->s == '.' || *p->s == 'e' || *p->s == 'E' || *p->s == '+' ||
           *p->s == '-') {
        p->s++;
    }
    if (p->s == b) {
        return -1;
    }
    int i = add(p, JN_NUM);
    if (i >= 0) {
        p->j->n[i].p = b;
        p->j->n[i].len = (int)(p->s - b);
    }
    return i;
}

bool json_parse(json_t *j, const char *text)
{
    memset(j, 0, sizeof(*j));
    parser_t p = { j, text, 0 };
    if (value(&p) != 0) {
        json_free(j);
        return false;
    }
    return true;
}

void json_free(json_t *j)
{
    free(j->n);
    memset(j, 0, sizeof(*j));
}

static bool key_is(const json_t *j, int key, const char *name)
{
    size_t n = strlen(name);
    return key >= 0 && (size_t)j->n[key].len == n && memcmp(j->n[key].p, name, n) == 0;
}

int json_get(const json_t *j, int obj, const char *key)
{
    if (obj < 0 || obj >= j->count || j->n[obj].kind != JN_OBJ) {
        return -1;
    }
    for (int c = j->n[obj].child; c >= 0; c = j->n[c].next) {
        if (key_is(j, j->n[c].key, key)) {
            return c;
        }
    }
    return -1;
}

int json_path(const json_t *j, int node, const char *path)
{
    char part[64];
    while (node >= 0 && *path) {
        size_t n = strcspn(path, ".");
        if (n >= sizeof(part)) {
            return -1;
        }
        memcpy(part, path, n);
        part[n] = 0;
        node = json_get(j, node, part);
        path += n + (path[n] == '.');
    }
    return node;
}

int json_at(const json_t *j, int arr, int index)
{
    if (arr < 0 || arr >= j->count || j->n[arr].kind != JN_ARR) {
        return -1;
    }
    int c = j->n[arr].child;
    while (c >= 0 && index-- > 0) {
        c = j->n[c].next;
    }
    return c;
}

static int hex4(const char *s)
{
    int v = 0;
    for (int i = 0; i < 4; ++i) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else return -1;
    }
    return v;
}

static size_t utf8(char *o, unsigned cp)
{
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 63)); return 2; }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | ((cp >> 6) & 63)); o[2] = (char)(0x80 | (cp & 63));
        return 3;
    }
    o[0] = (char)(0xF0 | cp >> 18); o[1] = (char)(0x80 | ((cp >> 12) & 63));
    o[2] = (char)(0x80 | ((cp >> 6) & 63)); o[3] = (char)(0x80 | (cp & 63));
    return 4;
}

const char *json_text(const json_t *j, int node, char *out, size_t n)
{
    if (!n) {
        return out;
    }
    out[0] = 0;
    if (node < 0 || node >= j->count || j->n[node].kind == JN_ARR || j->n[node].kind == JN_OBJ) {
        return out;
    }
    const json_node_t *v = &j->n[node];
    size_t o = 0;
    for (int i = 0; i < v->len && o + 5 < n; ++i) {
        char c = v->p[i];
        if (v->kind != JN_STR || c != '\\' || i + 1 >= v->len) {
            out[o++] = c;
            continue;
        }
        c = v->p[++i];
        switch (c) {
        case 'n': out[o++] = '\n'; break;
        case 't': out[o++] = '\t'; break;
        case 'r': out[o++] = '\r'; break;
        case 'b': out[o++] = '\b'; break;
        case 'f': out[o++] = '\f'; break;
        case 'u': {
            int cp = i + 4 < v->len ? hex4(v->p + i + 1) : -1;
            if (cp < 0) {
                break;
            }
            i += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < v->len && v->p[i + 1] == '\\' && v->p[i + 2] == 'u') {
                int lo = hex4(v->p + i + 3);
                if (lo >= 0xDC00 && lo < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    i += 6;
                }
            }
            o += utf8(out + o, (unsigned)cp);
            break;
        }
        default: out[o++] = c; break;   /* \" \\ \/ */
        }
    }
    out[o] = 0;
    return out;
}

long long json_int(const json_t *j, int node, long long def)
{
    char b[32];
    json_text(j, node, b, sizeof(b));
    if (!b[0]) {
        return def;
    }
    char *end;
    long long v = strtoll(b, &end, 10);
    return end == b ? def : v;
}
