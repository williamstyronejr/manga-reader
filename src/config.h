// The files that say how the app looks. The app only reads them: they belong to the user, or
// to whoever changes them for the user. In the config folder there are
//
//   config        one "name = value" per line, for what should be different
//   themes/NAME   the same, to choose from; some themes are built in
//
// What the config file has goes first, then the theme, then what is usual. They are read
// again as soon as they change. Main thread only.
#ifndef CONFIG_H
#define CONFIG_H

#include <stdbool.h>
#include <stdio.h>

#include "fs.h"
#include "theme.h"

void config_start(void); // sets the theme, and watches the files from then on
void config_stop(void);
void config_update(void); // before a frame: takes changes to the files
void config_reload(void); // after the theme in the settings has changed

const char *config_theme(void);  // the one that is used
bool config_picks_theme(void);   // the config file does, so the settings do not matter
bool config_themes(FsList *list); // the names of all. Free it with fs_list_free
Theme config_preview(const char *name); // what the app would look like with this one

// What is wrong with the files, or NULL after the last one.
const char *config_error(int index);

// A config file with all options, explained and commented out; malloc'ed.
char *config_template(void);
// Reads the files and writes what is wrong with them, and which text is hard to read.
// Returns whether there are no errors.
bool config_check(FILE *out);
// What --screenshot can show, for the explanation.
extern const char config_screens[];

#endif
