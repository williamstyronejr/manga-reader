#include "json.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { BLOCK = 256, MAX_DEPTH = 64 };

struct JsonBlock {
    struct JsonBlock *next;
    int used;
    Json items[BLOCK];
};

typedef struct {
    char *s;
    JsonDoc *doc;
} Parser;

static Json *new_item(JsonDoc *doc)
{
    if (!doc->blocks || doc->blocks->used == BLOCK) {
        struct JsonBlock *block = malloc(sizeof *block);
        if (!block)
            return NULL;
        block->next = doc->blocks;
        block->used = 0;
        doc->blocks = block;
    }
    Json *item = &doc->blocks->items[doc->blocks->used++];
    *item = (Json){0};
    return item;
}

static void skip_space(Parser *p)
{
    while (*p->s == ' ' || *p->s == '\n' || *p->s == '\r' || *p->s == '\t')
        p->s++;
}

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

// Four hexadecimal digits, or -1.
static int32_t read_hex(const char *s)
{
    int32_t value = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        int digit = is_digit(c)              ? c - '0'
                    : c >= 'a' && c <= 'f' ? c - 'a' + 10
                    : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                           : -1;
        if (digit < 0)
            return -1;
        value = value * 16 + digit;
    }
    return value;
}

static char *write_utf8(char *to, uint32_t c)
{
    if (c < 0x80) {
        *to++ = (char)c;
    } else if (c < 0x800) {
        *to++ = (char)(0xC0 | c >> 6);
        *to++ = (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        *to++ = (char)(0xE0 | c >> 12);
        *to++ = (char)(0x80 | (c >> 6 & 0x3F));
        *to++ = (char)(0x80 | (c & 0x3F));
    } else {
        *to++ = (char)(0xF0 | c >> 18);
        *to++ = (char)(0x80 | (c >> 12 & 0x3F));
        *to++ = (char)(0x80 | (c >> 6 & 0x3F));
        *to++ = (char)(0x80 | (c & 0x3F));
    }
    return to;
}

// Decodes in place: the result is never longer. NULL if it is not a string.
static const char *read_text(Parser *p)
{
    if (*p->s != '"')
        return NULL;
    char *start = ++p->s, *to = start;
    while (*p->s != '"') {
        char c = *p->s++;
        if (!c)
            return NULL;
        if (c != '\\') {
            *to++ = c;
            continue;
        }
        c = *p->s++;
        switch (c) {
        case '"':
        case '\\':
        case '/': *to++ = c; break;
        case 'b': *to++ = '\b'; break;
        case 'f': *to++ = '\f'; break;
        case 'n': *to++ = '\n'; break;
        case 'r': *to++ = '\r'; break;
        case 't': *to++ = '\t'; break;
        case 'u': {
            int32_t code = read_hex(p->s);
            if (code < 0)
                return NULL;
            p->s += 4;
            // Two of these can make up one letter.
            if (code >= 0xD800 && code < 0xDC00 && p->s[0] == '\\' && p->s[1] == 'u') {
                int32_t low = read_hex(p->s + 2);
                if (low >= 0xDC00 && low < 0xE000) {
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                    p->s += 6;
                }
            }
            if (code == 0 || (code >= 0xD800 && code < 0xE000))
                code = 0xFFFD; // half a letter, or something that would end the string
            to = write_utf8(to, (uint32_t)code);
            break;
        }
        default: return NULL;
        }
    }
    p->s++;
    *to = 0;
    return start;
}

static Json *read_value(Parser *p, int depth);

static bool read_items(Parser *p, Json *parent, char end, int depth)
{
    p->s++;
    skip_space(p);
    if (*p->s == end) {
        p->s++;
        return true;
    }
    for (Json **link = &parent->first;; link = &(*link)->next) {
        const char *name = NULL;
        if (end == '}') {
            skip_space(p);
            name = read_text(p);
            if (!name)
                return false;
            skip_space(p);
            if (*p->s++ != ':')
                return false;
        }
        *link = read_value(p, depth + 1);
        if (!*link)
            return false;
        (*link)->name = name;
        char c = *p->s;
        if (c != ',' && c != end)
            return false;
        // Also ends a number, whose text is used where it is.
        *p->s++ = 0;
        if (c == end)
            return true;
    }
}

static bool read_word(Parser *p, Json *item, const char *word, JsonType type)
{
    size_t length = strlen(word);
    if (strncmp(p->s, word, length) != 0)
        return false;
    p->s += length;
    item->type = type;
    return true;
}

static bool read_number(Parser *p, Json *item)
{
    item->type = JSON_NUMBER;
    item->text = p->s;
    if (*p->s == '-')
        p->s++;
    if (!is_digit(*p->s))
        return false;
    while (is_digit(*p->s) || *p->s == '.' || *p->s == 'e' || *p->s == 'E' || *p->s == '+' ||
           *p->s == '-')
        p->s++;
    return true;
}

// Ends at the sign after the value.
static Json *read_value(Parser *p, int depth)
{
    Json *item = depth < MAX_DEPTH ? new_item(p->doc) : NULL;
    if (!item)
        return NULL;
    skip_space(p);
    bool ok;
    switch (*p->s) {
    case '{':
        item->type = JSON_OBJECT;
        ok = read_items(p, item, '}', depth);
        break;
    case '[':
        item->type = JSON_ARRAY;
        ok = read_items(p, item, ']', depth);
        break;
    case '"':
        item->type = JSON_TEXT;
        item->text = read_text(p);
        ok = item->text != NULL;
        break;
    case 't': ok = read_word(p, item, "true", JSON_TRUE); break;
    case 'f': ok = read_word(p, item, "false", JSON_FALSE); break;
    case 'n': ok = read_word(p, item, "null", JSON_NULL); break;
    default: ok = read_number(p, item);
    }
    if (!ok)
        return NULL; // and look no further: this may be past the end
    char *end = p->s;
    skip_space(p);
    if (item->type == JSON_NUMBER && p->s != end)
        *end = 0; // there was a space right after it
    return item;
}

JsonDoc json_parse(char *text)
{
    JsonDoc doc = {0};
    Parser parser = {text, &doc};
    const Json *root = read_value(&parser, 0);
    if (root && *parser.s == 0)
        doc.root = root;
    return doc;
}

void json_free(JsonDoc *doc)
{
    while (doc->blocks) {
        struct JsonBlock *next = doc->blocks->next;
        free(doc->blocks);
        doc->blocks = next;
    }
    doc->root = NULL;
}

const Json *json_get(const Json *object, const char *name)
{
    if (!object || object->type != JSON_OBJECT)
        return NULL;
    for (const Json *item = object->first; item; item = item->next)
        if (strcmp(item->name, name) == 0)
            return item;
    return NULL;
}

const char *json_text(const Json *json)
{
    return json && json->type == JSON_TEXT ? json->text : "";
}

double json_number(const Json *json)
{
    return json && json->type == JSON_NUMBER ? strtod(json->text, NULL) : 0;
}

bool json_true(const Json *json)
{
    return json && json->type == JSON_TRUE;
}
