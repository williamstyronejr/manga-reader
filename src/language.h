// Languages of manga. They are known by codes in lower case, such as "en" or
// "pt-br"; it is up to each extractor to translate what its site uses.
#ifndef LANGUAGE_H
#define LANGUAGE_H

typedef struct {
    const char *code, *name;
} Language;

extern const Language languages[]; // sorted by name
extern const int language_count;

const char *language_name(const char *code); // the code itself if it is unknown

#endif
