#include "system_font.h"
#include "fs.h"

#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32) || defined(__APPLE__)

// These come with every system, or at least with its language packs. Japanese goes
// first: Chinese uses the same letters, but shapes some of them differently.
#ifdef _WIN32
static const char *const files[] = {
    "YuGothM.ttc", "meiryo.ttc",   "msgothic.ttc", "msyh.ttc",  "msjh.ttc",
    "simsun.ttc",  "malgun.ttf",   "segoeui.ttf",  "seguisym.ttf", "LeelawUI.ttf",
};
#else
static const char *const files[] = {
    "/System/Library/Fonts/\xE3\x83\x92\xE3\x83\xA9\xE3\x82\xAE\xE3\x83\x8E\xE8\xA7\x92"
    "\xE3\x82\xB4\xE3\x82\xB7\xE3\x83\x83\xE3\x82\xAF W4.ttc", // Hiragino Sans
    "/System/Library/Fonts/Hiragino Sans GB.ttc",
    "/System/Library/Fonts/AppleSDGothicNeo.ttc",
    "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
    "/Library/Fonts/Arial Unicode.ttf",
    "/System/Library/Fonts/Apple Symbols.ttf",
};
#endif
enum { FILES = sizeof files / sizeof *files };

bool system_font(uint32_t letter, int attempt, SystemFont *font)
{
    static struct {
        bool tried;
        const unsigned char *data;
    } opened[FILES];
    (void)letter; // the caller looks inside
    for (int i = 0; i < FILES; i++) {
        if (!opened[i].tried) {
            size_t size;
            opened[i].tried = true;
#ifdef _WIN32
            const char *windows = getenv("WINDIR");
            char path[400];
            snprintf(path, sizeof path, "%.300s/Fonts/%s", windows ? windows : "C:/Windows",
                     files[i]);
            opened[i].data = fs_map(path, &size);
#else
            opened[i].data = fs_map(files[i], &size);
#endif
        }
        if (opened[i].data && attempt-- == 0) {
            *font = (SystemFont){opened[i].data, 0};
            return true;
        }
    }
    return false;
}

#else

#include <dlfcn.h>
#include <fontconfig/fontconfig.h>

// Loaded at runtime, because most people never need it.
#define FC_FUNCTIONS(X)                                                                   \
    X(FcInitLoadConfigAndFonts)                                                           \
    X(FcPatternCreate)                                                                    \
    X(FcPatternDestroy)                                                                   \
    X(FcPatternAddCharSet)                                                                \
    X(FcPatternAddString)                                                                 \
    X(FcPatternAddInteger)                                                                \
    X(FcPatternAddBool)                                                                   \
    X(FcPatternGetString)                                                                 \
    X(FcPatternGetInteger)                                                                \
    X(FcPatternGetCharSet)                                                                \
    X(FcCharSetCreate)                                                                    \
    X(FcCharSetAddChar)                                                                   \
    X(FcCharSetHasChar)                                                                   \
    X(FcCharSetDestroy)                                                                   \
    X(FcConfigSubstitute)                                                                 \
    X(FcDefaultSubstitute)                                                                \
    X(FcFontSort)                                                                         \
    X(FcFontSetDestroy)

static struct {
    bool tried;
    FcConfig *config;
#define X(name) __typeof__(name) *name;
    FC_FUNCTIONS(X)
#undef X
} fc;

static bool load(void)
{
    if (fc.tried)
        return fc.config != NULL;
    fc.tried = true;
    void *library = dlopen("libfontconfig.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!library)
        return false;
#define X(name)                                                                           \
    *(void **)&fc.name = dlsym(library, #name);                                           \
    if (!fc.name)                                                                         \
        return false;
    FC_FUNCTIONS(X)
#undef X
    fc.config = fc.FcInitLoadConfigAndFonts();
    return fc.config != NULL;
}

// All fonts, the best for this letter first.
static FcFontSet *sort_fonts(uint32_t letter)
{
    FcPattern *wish = fc.FcPatternCreate();
    FcCharSet *letters = fc.FcCharSetCreate();
    FcFontSet *sorted = NULL;
    if (wish && letters) {
        fc.FcCharSetAddChar(letters, letter);
        fc.FcPatternAddCharSet(wish, FC_CHARSET, letters);
        fc.FcPatternAddString(wish, FC_FAMILY, (const FcChar8 *)"sans-serif");
        // Chinese uses the same letters, but shapes some of them differently.
        fc.FcPatternAddString(wish, FC_LANG, (const FcChar8 *)"ja");
        fc.FcPatternAddInteger(wish, FC_WEIGHT, FC_WEIGHT_MEDIUM);
        fc.FcPatternAddBool(wish, FC_OUTLINE, FcTrue);
        fc.FcConfigSubstitute(fc.config, wish, FcMatchPattern);
        fc.FcDefaultSubstitute(wish);
        FcResult result;
        sorted = fc.FcFontSort(fc.config, wish, FcFalse, NULL, &result);
    }
    if (letters)
        fc.FcCharSetDestroy(letters);
    if (wish)
        fc.FcPatternDestroy(wish);
    return sorted;
}

bool system_font(uint32_t letter, int attempt, SystemFont *font)
{
    static FcFontSet *sorted;
    static int next;
    if (!load())
        return false;
    if (attempt == 0) {
        if (sorted)
            fc.FcFontSetDestroy(sorted);
        sorted = sort_fonts(letter);
        next = 0;
    }
    while (sorted && next < sorted->nfont && attempt < 5) {
        const FcPattern *p = sorted->fonts[next++];
        FcChar8 *path;
        FcCharSet *letters;
        int index;
        size_t size;
        if (fc.FcPatternGetCharSet(p, FC_CHARSET, 0, &letters) != FcResultMatch ||
            !fc.FcCharSetHasChar(letters, letter) ||
            fc.FcPatternGetString(p, FC_FILE, 0, &path) != FcResultMatch ||
            fc.FcPatternGetInteger(p, FC_INDEX, 0, &index) != FcResultMatch)
            continue;
        font->data = fs_map((const char *)path, &size);
        font->index = index & 0xFFFF; // above that, it is about variable fonts
        if (font->data)
            return true;
    }
    return false;
}

#endif
