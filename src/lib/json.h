// json.h - small JSON tokenizer + helpers (no allocation). GPL-2.0-or-later.
//
// json_parse() fills a flat token array (like jsmn): each token covers
// js[start..end). Objects/arrays have `size` = number of direct children
// (an object's children alternate key, value). Navigation helpers below.
//
//   json_tok_t t[256];
//   int n = json_parse(text, len, t, 256);        // < 0 on error
//   int v = json_obj_get(text, t, n, 0, "title"); // value token, -1 if absent
//   char title[64]; json_str(text, &t[v], title, sizeof title);
#ifndef LIB_JSON_H
#define LIB_JSON_H

#include <stddef.h>
#include <stdint.h>

typedef enum { JSON_NONE = 0, JSON_OBJ, JSON_ARR, JSON_STR, JSON_NUM, JSON_BOOL, JSON_NULL } json_type_t;

typedef struct {
    json_type_t type;
    int start, end;      // byte range in the text (strings: without quotes)
    int size;            // children (objects: number of keys)
    int parent;
} json_tok_t;

#define JSON_ERR_NOMEM  -1   // more tokens needed
#define JSON_ERR_SYNTAX -2
#define JSON_ERR_DEPTH  -3

// Parse js[0..len). Returns the number of tokens used (token 0 = root).
int json_parse(const char *js, size_t len, json_tok_t *t, int max);

// Index of the token after the subtree starting at i.
int json_next(const json_tok_t *t, int n, int i);
// Value token of key in object obj, or -1.
int json_obj_get(const char *js, const json_tok_t *t, int n, int obj, const char *key);
// Token of element idx of array arr, or -1.
int json_arr_get(const json_tok_t *t, int n, int arr, int idx);

// Copy string (unescaped, \uXXXX -> UTF-8) into out (always NUL-terminated,
// truncated to outsz-1 on a UTF-8 boundary). Returns the full unescaped
// length, or -1 if the token isn't a string.
int json_str(const char *js, const json_tok_t *tok, char *out, size_t outsz);
// 1 if string token equals s exactly (after unescaping).
int json_streq(const char *js, const json_tok_t *tok, const char *s);
// Integer value (JSON_NUM without fraction). 0 = ok, -1 otherwise.
int json_int(const char *js, const json_tok_t *tok, int64_t *out);
int json_bool(const char *js, const json_tok_t *tok, int *out);

// Convenience: look up key in obj and copy/convert; return -1 if missing or
// the wrong type (out untouched for ints, "" for strings).
int json_get_str(const char *js, const json_tok_t *t, int n, int obj, const char *key, char *out, size_t outsz);
int json_get_int(const char *js, const json_tok_t *t, int n, int obj, const char *key, int64_t *out);

// Write s as a JSON string literal (with quotes) into out. Returns the length
// it needs (like snprintf); output always NUL-terminated if outsz > 0.
size_t json_escape(char *out, size_t outsz, const char *s);

#endif
