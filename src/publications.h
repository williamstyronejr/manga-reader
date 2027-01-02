// Which manga in the library are completed where they come from, on hiatus and so on, and of
// which the user has everything. Main thread only.
#ifndef PUBLICATIONS_H
#define PUBLICATIONS_H

#include "store.h"

void publications_load(void); // asks the database, whenever it or the disk may have others
void publications_stop(void);
void publications_update(void); // takes in the answer; call it before the rest in every frame

// NULL if no source knows. Valid until the next update.
const StoredPublication *publications_find(const char *manga);

#endif
