// json.c - small JSON tokenizer + helpers. Written for this project, GPL-2.0-or-later.
#include "json.h"

#define MAX_DEPTH 32

static int is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

typedef struct {
    const char *js;
    size_t len, pos;
    json_tok_t *t;
    int max, n;
} P;

static int new_tok(P *p, json_type_t ty, int start, int parent)
{
    if (p->n >= p->max) return JSON_ERR_NOMEM;
    json_tok_t *k = &p->t[p->n];
    k->type = ty; k->start = start; k->end = start; k->size = 0; k->parent = parent;
    if (parent >= 0) p->t[parent].size++;
    return p->n++;
}

static void skip_ws(P *p) { while (p->pos < p->len && is_ws(p->js[p->pos])) p->pos++; }

static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_string(P *p, int parent)
{
    size_t s = ++p->pos;                       // after the quote
    while (p->pos < p->len) {
        char c = p->js[p->pos];
        if (c == '"') {
            int i = new_tok(p, JSON_STR, (int)s, parent);
            if (i < 0) return i;
            p->t[i].end = (int)p->pos;
            p->pos++;
            return i;
        }
        if ((unsigned char)c < 0x20) return JSON_ERR_SYNTAX;
        if (c == '\\') {
            if (++p->pos >= p->len) return JSON_ERR_SYNTAX;
            c = p->js[p->pos];
            if (c == 'u') {
                if (p->pos + 4 >= p->len) return JSON_ERR_SYNTAX;
                for (int k = 1; k <= 4; k++) if (hexv(p->js[p->pos + k]) < 0) return JSON_ERR_SYNTAX;
                p->pos += 4;
            } else if (!(c == '"' || c == '\\' || c == '/' || c == 'b' || c == 'f' || c == 'n' || c == 'r' || c == 't'))
                return JSON_ERR_SYNTAX;
        }
        p->pos++;
    }
    return JSON_ERR_SYNTAX;
}

static int match_lit(P *p, const char *lit)
{
    size_t i = 0;
    for (; lit[i]; i++)
        if (p->pos + i >= p->len || p->js[p->pos + i] != lit[i]) return 0;
    return (int)i;
}

static int parse_prim(P *p, int parent)
{
    size_t s = p->pos;
    json_type_t ty;
    int k;
    if ((k = match_lit(p, "true")) || (k = match_lit(p, "false"))) ty = JSON_BOOL, p->pos += k;
    else if ((k = match_lit(p, "null"))) ty = JSON_NULL, p->pos += k;
    else {
        ty = JSON_NUM;
        if (p->pos < p->len && p->js[p->pos] == '-') p->pos++;
        size_t d0 = p->pos;
        while (p->pos < p->len) {
            char c = p->js[p->pos];
            if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') p->pos++;
            else break;
        }
        if (p->pos == d0 || p->js[d0] < '0' || p->js[d0] > '9') return JSON_ERR_SYNTAX;
    }
    int i = new_tok(p, ty, (int)s, parent);
    if (i < 0) return i;
    p->t[i].end = (int)p->pos;
    return i;
}

static int parse_value(P *p, int parent, int depth);

static int parse_container(P *p, int parent, int depth, int obj)
{
    if (depth >= MAX_DEPTH) return JSON_ERR_DEPTH;
    int me = new_tok(p, obj ? JSON_OBJ : JSON_ARR, (int)p->pos, parent);
    if (me < 0) return me;
    p->pos++;
    char close = obj ? '}' : ']';
    skip_ws(p);
    if (p->pos < p->len && p->js[p->pos] == close) { p->pos++; p->t[me].end = (int)p->pos; return me; }
    for (;;) {
        skip_ws(p);
        if (p->pos >= p->len) return JSON_ERR_SYNTAX;
        if (obj) {
            if (p->js[p->pos] != '"') return JSON_ERR_SYNTAX;
            int r = parse_string(p, me);
            if (r < 0) return r;
            skip_ws(p);
            if (p->pos >= p->len || p->js[p->pos] != ':') return JSON_ERR_SYNTAX;
            p->pos++;
            // the value belongs to the object too, but `size` counts keys
            r = parse_value(p, me, depth + 1);
            if (r < 0) return r;
            p->t[me].size--;
        } else {
            int r = parse_value(p, me, depth + 1);
            if (r < 0) return r;
        }
        skip_ws(p);
        if (p->pos >= p->len) return JSON_ERR_SYNTAX;
        char c = p->js[p->pos++];
        if (c == ',') continue;
        if (c == close) { p->t[me].end = (int)p->pos; return me; }
        return JSON_ERR_SYNTAX;
    }
}

static int parse_value(P *p, int parent, int depth)
{
    skip_ws(p);
    if (p->pos >= p->len) return JSON_ERR_SYNTAX;
    char c = p->js[p->pos];
    if (c == '{') return parse_container(p, parent, depth, 1);
    if (c == '[') return parse_container(p, parent, depth, 0);
    if (c == '"') return parse_string(p, parent);
    return parse_prim(p, parent);
}

int json_parse(const char *js, size_t len, json_tok_t *t, int max)
{
    P p = { js, len, 0, t, max, 0 };
    // allow a UTF-8 BOM
    if (len >= 3 && (unsigned char)js[0] == 0xEF && (unsigned char)js[1] == 0xBB && (unsigned char)js[2] == 0xBF) p.pos = 3;
    int r = parse_value(&p, -1, 0);
    if (r < 0) return r;
    skip_ws(&p);
    if (p.pos != p.len && !(p.pos + 1 == p.len && js[p.pos] == 0)) return JSON_ERR_SYNTAX;
    return p.n;
}

int json_next(const json_tok_t *t, int n, int i)
{
    int end = t[i].end;
    int j = i + 1;
    if (t[i].type != JSON_OBJ && t[i].type != JSON_ARR) return j;
    while (j < n && t[j].start < end) j++;
    return j;
}

static int str_eq_raw(const char *js, const json_tok_t *k, const char *s)
{
    // fast path for keys without escapes
    int len = k->end - k->start;
    for (int i = 0; i < len; i++) {
        if (js[k->start + i] == '\\') return json_streq(js, k, s);
        if (!s[i] || s[i] != js[k->start + i]) return 0;
    }
    return s[len] == 0;
}

int json_obj_get(const char *js, const json_tok_t *t, int n, int obj, const char *key)
{
    if (obj < 0 || obj >= n || t[obj].type != JSON_OBJ) return -1;
    int i = obj + 1;
    for (int k = 0; k < t[obj].size && i < n; k++) {
        int v = i + 1;
        if (v >= n) return -1;
        if (t[i].type == JSON_STR && str_eq_raw(js, &t[i], key)) return v;
        i = json_next(t, n, v);
    }
    return -1;
}

int json_arr_get(const json_tok_t *t, int n, int arr, int idx)
{
    if (arr < 0 || arr >= n || t[arr].type != JSON_ARR || idx < 0 || idx >= t[arr].size) return -1;
    int i = arr + 1;
    for (int k = 0; k < idx; k++) i = json_next(t, n, i);
    return i < n ? i : -1;
}

static int put_utf8(char *o, uint32_t cp)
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

static uint32_t hex4(const char *s)
{
    return (uint32_t)(hexv(s[0]) << 12 | hexv(s[1]) << 8 | hexv(s[2]) << 4 | hexv(s[3]));
}

int json_str(const char *js, const json_tok_t *tok, char *out, size_t outsz)
{
    if (tok->type != JSON_STR) { if (outsz) out[0] = 0; return -1; }
    int total = 0;
    size_t o = 0;
    int truncated = 0;
    for (int i = tok->start; i < tok->end; i++) {
        char tmp[4];
        int k = 1;
        char c = js[i];
        if (c == '\\') {
            c = js[++i];
            switch (c) {
            case 'b': tmp[0] = '\b'; break;
            case 'f': tmp[0] = '\f'; break;
            case 'n': tmp[0] = '\n'; break;
            case 'r': tmp[0] = '\r'; break;
            case 't': tmp[0] = '\t'; break;
            case 'u': {
                uint32_t cp = hex4(js + i + 1);
                i += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < tok->end && js[i + 1] == '\\' && js[i + 2] == 'u') {
                    uint32_t lo = hex4(js + i + 3);
                    if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); i += 6; }
                }
                k = put_utf8(tmp, cp);
                break;
            }
            default: tmp[0] = c; break;
            }
        } else tmp[0] = c;
        total += k;
        if (!truncated && outsz && o + (size_t)k < outsz) {
            for (int j = 0; j < k; j++) out[o++] = tmp[j];
        } else truncated = 1;
    }
    if (outsz) {
        // don't leave half a UTF-8 sequence at a truncation point
        if (truncated) {
            size_t e = o;
            while (e > 0 && ((unsigned char)out[e - 1] & 0xC0) == 0x80) e--;
            if (e > 0 && ((unsigned char)out[e - 1] & 0xC0) == 0xC0) o = e - 1;
        }
        out[o] = 0;
    }
    return total;
}

int json_streq(const char *js, const json_tok_t *tok, const char *s)
{
    char buf[256];
    size_t sl = 0;
    while (s[sl]) sl++;
    if (sl >= sizeof buf) return 0;
    int n = json_str(js, tok, buf, sizeof buf);
    if (n < 0 || (size_t)n != sl) return 0;
    for (size_t i = 0; i < sl; i++) if (buf[i] != s[i]) return 0;
    return 1;
}

int json_int(const char *js, const json_tok_t *tok, int64_t *out)
{
    if (tok->type != JSON_NUM) return -1;
    int i = tok->start;
    int neg = 0;
    if (js[i] == '-') { neg = 1; i++; }
    int64_t v = 0;
    for (; i < tok->end; i++) {
        char c = js[i];
        if (c < '0' || c > '9') return -1;          // fractions / exponents: not an int
        if (v > (INT64_MAX - (c - '0')) / 10) return -1;
        v = v * 10 + (c - '0');
    }
    *out = neg ? -v : v;
    return 0;
}

int json_bool(const char *js, const json_tok_t *tok, int *out)
{
    if (tok->type != JSON_BOOL) return -1;
    *out = js[tok->start] == 't';
    return 0;
}

int json_get_str(const char *js, const json_tok_t *t, int n, int obj, const char *key, char *out, size_t outsz)
{
    int v = json_obj_get(js, t, n, obj, key);
    if (v < 0 || t[v].type != JSON_STR) { if (outsz) out[0] = 0; return -1; }
    json_str(js, &t[v], out, outsz);
    return 0;
}

int json_get_int(const char *js, const json_tok_t *t, int n, int obj, const char *key, int64_t *out)
{
    int v = json_obj_get(js, t, n, obj, key);
    if (v < 0) return -1;
    return json_int(js, &t[v], out);
}

size_t json_escape(char *out, size_t outsz, const char *s)
{
    static const char hx[] = "0123456789abcdef";
    size_t o = 0;
#define PUT(ch) do { if (o + 1 < outsz) out[o] = (ch); o++; } while (0)
    PUT('"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { PUT('\\'); PUT((char)c); }
        else if (c == '\n') { PUT('\\'); PUT('n'); }
        else if (c == '\r') { PUT('\\'); PUT('r'); }
        else if (c == '\t') { PUT('\\'); PUT('t'); }
        else if (c < 0x20) { PUT('\\'); PUT('u'); PUT('0'); PUT('0'); PUT(hx[c >> 4]); PUT(hx[c & 15]); }
        else PUT((char)c);
    }
    PUT('"');
#undef PUT
    if (outsz) out[o < outsz ? o : outsz - 1] = 0;
    return o;
}
