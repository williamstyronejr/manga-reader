#include "publications.h"
#include "settings.h"

#include <stdio.h>
#include <string.h>

static struct {
    StoredPublications all;
    char language[16]; // that the last question was about; "": there was none yet
} p;

void publications_load(void)
{
    snprintf(p.language, sizeof p.language, "%s", settings_get()->language);
    store_load_publications(p.language);
}

void publications_stop(void)
{
    store_free_publications(&p.all);
    p.language[0] = 0;
}

void publications_update(void)
{
    // In another language there are other chapters to have.
    if (p.language[0] && strcmp(p.language, settings_get()->language) != 0)
        publications_load();
    StoredPublications all;
    if (!store_take_publications(&all))
        return;
    store_free_publications(&p.all);
    p.all = all;
}

const StoredPublication *publications_find(const char *manga)
{
    int low = 0, high = p.all.count;
    while (low < high) {
        int middle = (low + high) / 2;
        if (strcmp(p.all.items[middle].manga, manga) < 0)
            low = middle + 1;
        else
            high = middle;
    }
    return low < p.all.count && strcmp(p.all.items[low].manga, manga) == 0 ? &p.all.items[low]
                                                                            : NULL;
}
