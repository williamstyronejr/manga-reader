// Finds fonts of this system for the letters given as numbers, such as 9032 3042, and
// draws the letters as text. Fails if there is none for one of them.
#include "../src/system_font.h"

#include <stdio.h>
#include <stdlib.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <stb_truetype.h>

static bool show(uint32_t letter)
{
    SystemFont file;
    stbtt_fontinfo font;
    for (int i = 0; system_font(letter, i, &file); i++) {
        int start = stbtt_GetFontOffsetForIndex(file.data, file.index);
        if (start < 0 || !stbtt_InitFont(&font, file.data, start) ||
            !stbtt_FindGlyphIndex(&font, (int)letter))
            continue;
        int w = 0, h = 0, x, y;
        unsigned char *pixels = stbtt_GetCodepointBitmap(
            &font, 0, stbtt_ScaleForMappingEmToPixels(&font, 24), (int)letter, &w, &h, &x, &y);
        printf("U+%04X: attempt %d, font %d in the file, %dx%d\n", (unsigned)letter, i,
               file.index, w, h);
        for (int row = 0; pixels && row < h; row += 2, puts(""))
            for (int column = 0; column < w; column++)
                putchar(" .:*#"[pixels[row * w + column] / 52]);
        stbtt_FreeBitmap(pixels, NULL);
        return w > 0 && h > 0;
    }
    printf("U+%04X: no font\n", (unsigned)letter);
    return false;
}

int main(int argc, char **argv)
{
    bool ok = true;
    for (int i = 1; i < argc; i++)
        ok = show((uint32_t)strtoul(argv[i], NULL, 16)) && ok;
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
