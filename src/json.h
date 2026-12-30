// Reads JSON. Everything can be asked of a NULL or of the wrong type, so that a
// long way down needs only one check at the end.
#ifndef JSON_H
#define JSON_H

#include <stdbool.h>
#include <stddef.h>

typedef enum { JSON_NULL, JSON_FALSE, JSON_TRUE, JSON_NUMBER, JSON_TEXT, JSON_ARRAY,
               JSON_OBJECT } JsonType;

typedef struct Json {
    JsonType type;
    const char *name;    // inside an object
    const char *text;    // of texts and numbers
    struct Json *first;  // of arrays and objects
    struct Json *next;   // in the same array or object
} Json;

typedef struct {
    const Json *root; // NULL if the text was not valid
    struct JsonBlock *blocks;
} JsonDoc;

// Changes the text, which must end with a 0 and outlive the result.
JsonDoc json_parse(char *text);
void json_free(JsonDoc *doc);

const Json *json_get(const Json *object, const char *name);
const char *json_text(const Json *json); // "" if it is not a text
double json_number(const Json *json);    // 0 if it is not a number
bool json_true(const Json *json);

#endif
