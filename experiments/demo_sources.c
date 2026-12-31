// Puts one manga with made-up websites into a library, to try out sources,
// languages and tags for as long as there are no extractors:
//
//     demo_sources <library folder>
//     manga-reader <library folder>
//
// The sources go to the usual database, but only for that library folder.
#include "../src/fs.h"
#include "../src/platform.h"
#include "../src/store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TITLE "The Clockmaker's Garden"

void plat_wake(void) {}

enum { MAX_CHAPTERS = 400 };
static SiteChapter chapters[MAX_CHAPTERS];
static int count;

static void add(const char *site, double number, const char *title, const char *team,
                const char *language)
{
    static char urls[2 * MAX_CHAPTERS][80];
    static int used;
    char *url = urls[used++];
    snprintf(url, sizeof urls[0], "https://%s.example/chapter/%d", site, used);
    chapters[count++] = (SiteChapter){url, title, team, language, number, -1};
}

static void write_chapter(const char *library, int number)
{
    enum { W = 300, H = 450, SIZE = 54 + W * H * 3 };
    static const unsigned char colors[][3] = {{120, 70, 40}, {70, 110, 60}, {60, 80, 150}};
    static unsigned char bmp[SIZE];
    char folder[1000], name[1100];
    snprintf(folder, sizeof folder, "%s/%s/Chapter %d", library, TITLE, number);
    fs_make_dirs(folder);
    const uint32_t header[] = {SIZE, 0, 54, 40, W, H, 1 | 24 << 16};
    memcpy(bmp, "BM", 2);
    for (size_t i = 0; i < sizeof header; i++)
        bmp[2 + i] = (unsigned char)(header[i / 4] >> i % 4 * 8);
    for (int page = 0; page < 3; page++) {
        for (int i = 0; i < W * H * 3; i++)
            bmp[54 + i] = (unsigned char)(colors[page][i % 3] + i / (W * 3) / 6);
        snprintf(name, sizeof name, "%s/%d.bmp", folder, page + 1);
        fs_write(name, bmp, SIZE);
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: demo_sources <library folder>\n");
        return EXIT_FAILURE;
    }
    for (int i = 1; i <= 3; i++)
        write_chapter(argv[1], i);
    store_start(argv[1]);

    static const char *const names[] = {"The Broken Spring", "Roots", "A Visitor", "", "Nightfall",
                                        "The Second Key", "", "Rain on Copper"};
    static const char *const tags[] = {"Fantasy", "Mystery", "Slice of Life", "Drama",
                                       "Historical", "Award Winning", "Long Strip"};
    static const SiteTitle titles[] = {{TITLE, "en"}, {"The Watchmaker's Island", "en"},
                                       {"Tokeishi no Shima", "ja"}};
    // One site with many languages and teams...
    for (int i = 1; i <= 24; i++)
        add("harbor", i, names[i % 8], "Lantern Scans", "en");
    for (int i = 10; i <= 20; i++)
        add("harbor", i, names[i % 8], "Copperleaf", "en");
    add("harbor", 7.5, "Interlude", "Lantern Scans", "en");
    add("harbor", -1, "Character Guide", "Lantern Scans", "en");
    for (int i = 1; i <= 31; i++)
        add("harbor", i, "", "Farol", "es");
    for (int i = 1; i <= 12; i++)
        add("harbor", i, "", "Lanterne", "fr");
    store_sync(TITLE, &(SiteManga){"Example Harbor", "https://harbor.example/clockmaker", tags, 7,
                                   chapters, count, titles, 3}, false);
    // ...and one with a single language that is ahead.
    count = 0;
    for (int i = 1; i <= 28; i++)
        add("quick", i, "", i % 2 ? "" : "Quick Team", "en"); // no titles at all
    static const char *const more_tags[] = {"fantasy", "Adventure", "Mystery"};
    store_sync(TITLE, &(SiteManga){"Quick Sample", "https://quick.example/m/88", more_tags, 3,
                                   chapters, count, titles, 1}, false);
    store_stop();
    puts("Added \"" TITLE "\"");
    return EXIT_SUCCESS;
}
