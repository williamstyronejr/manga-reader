// Chapters that have come out and that the user does not have: a panel in the corner of the
// window tells about them until it is closed, also after the program was started again. The
// library marks their manga until each has been opened. Main thread only.
#ifndef NEWS_H
#define NEWS_H

#include <stdbool.h>

#include "draw.h"

void news_load(void); // asks the database, whenever it may have others
void news_stop(void);
bool news_update(void); // takes in the answer; returns whether there was one

int news_count(const char *manga); // how many chapters
bool news_waiting(void);           // is there anything the user has not been told?
void news_told(void);              // closes the panel
void news_seen(const char *manga); // the user looks at it now
// What the panel is about, unless it was downloaded before. Returns how many chapters.
int news_download(void);
// Tells the user outside of the window about what has come since the last call. Without
// `aloud`, it is only taken note of.
void news_announce(bool aloud);

// The place of the panel in the window; without a width there is none.
Quad news_panel(const DrawList *list);
typedef enum { NEWS_NOTHING, NEWS_OPEN, NEWS_CLOSE, NEWS_DOWNLOAD } NewsAction;
// Returns what the user wants. For NEWS_OPEN, `manga` is which one.
NewsAction news_draw(DrawList *list, const char **manga);

#endif
