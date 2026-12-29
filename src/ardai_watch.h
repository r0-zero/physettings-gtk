/*
 * ardai_watch — the service watchdog settings in ardai's ardai.conf, for the Automation page.
 *
 * ardaid (r0-zero/ardai) reads these keys when it starts:
 *
 *   watch_unit=ardai-llm.service auto   restart at once when it fails
 *   watch_unit=picom                    ".service" is added; ask before restarting
 *   watch_interval=60                   seconds between looks, at least 5
 *   watch_max_restarts=3                automatic restarts per hour
 *
 * At most 16 units are watched, and the watchdog does not run while none is listed.
 * A unit that is turned off here stays in the file as a comment, "# watch_unit=NAME [auto]",
 * which ardaid skips; turning it on again removes the "# ".
 *
 * ardai.conf holds ardai's other settings too and ardaid writes to it as well (the model
 * picker), so the file is edited line by line: lines this page does not own are copied as
 * they are, unchanged units keep their line (with any comment after it), and new units go
 * after the last watch line, or at the end of the file. Values are read exactly the way
 * ardaid reads them, so a line it would ignore is left alone and counted in bad_lines.
 * This module does not depend on GTK, so it can be tested on its own.
 */
#ifndef ARDAI_WATCH_H
#define ARDAI_WATCH_H

#include <stddef.h>

#define ARDAI_WATCH_MAX 16
#define ARDAI_WATCH_INTERVAL_DEFAULT 60
#define ARDAI_WATCH_INTERVAL_MIN 5
#define ARDAI_WATCH_RESTARTS_DEFAULT 3

struct ardai_watch_unit {
	char name[128];   /* with its suffix: picom.service */
	int auto_restart; /* restart without asking */
	int enabled;      /* 0: kept as a "# watch_unit=" comment */
	int line;         /* line it came from, -1 for a unit added here */
	int orig_auto;    /* as that line had them */
	int orig_enabled;
};

struct ardai_watch {
	char *path;
	char *text;       /* file as loaded or last saved, "" when it did not exist */
	int interval;     /* what ardaid uses */
	int max_restarts;
	int orig_interval; /* as loaded */
	int orig_max;
	int interval_line; /* line ardaid takes the value from, -1 when not set */
	int max_line;
	int n;
	struct ardai_watch_unit units[ARDAI_WATCH_MAX];
	int bad_lines;    /* watch_ lines ardaid ignores (bad name, too many, ...) */
};

/* $XDG_CONFIG_HOME/phyos/ardai/ardai.conf (~/.config when unset), malloc'd; NULL with no HOME */
char *ardai_conf_default_path(void);

/*
 * the local_model= names in ardai.conf text (the models a job's model= may name besides
 * opus, sonnet, haiku and default), read like ardaid: "NAME http(s)://URL". Copies at most
 * max names of up to 63 bytes; returns how many.
 */
int ardai_conf_local_models(const char *text, char (*names)[64], int max);

/* 1 when name is a unit name ardaid accepts: letters, digits and @._-: , not starting with - */
int ardai_watch_valid_name(const char *name);

/* name as ardaid stores it ("picom" becomes "picom.service") into out; 0, or -1 when invalid */
int ardai_watch_normalize(const char *name, char *out, size_t n);

/* parses text without touching the disk; w->path stays NULL */
void ardai_watch_parse(struct ardai_watch *w, const char *text);

/* reads and parses path; 0, or -1 with errno set (ENOENT: no ardai.conf yet) */
int ardai_watch_load(struct ardai_watch *w, const char *path);

void ardai_watch_free(struct ardai_watch *w);

/* number of units turned on: the watchdog runs when this is above 0 */
int ardai_watch_enabled_count(const struct ardai_watch *w);

/*
 * adds a unit (turned on); returns its index, -1 for a bad name, -2 when the list is full,
 * -3 when the unit is already listed
 */
int ardai_watch_add(struct ardai_watch *w, const char *name, int auto_restart);
void ardai_watch_remove(struct ardai_watch *w, int i);
void ardai_watch_set_enabled(struct ardai_watch *w, int i, int on);
void ardai_watch_set_auto(struct ardai_watch *w, int i, int on);
/* values below the minimum are raised to it */
void ardai_watch_set_interval(struct ardai_watch *w, int seconds);
void ardai_watch_set_max_restarts(struct ardai_watch *w, int n);

/* the file's text with every change applied, malloc'd */
char *ardai_watch_render(const struct ardai_watch *w);

/* 1 when the rendered text differs from what was loaded */
int ardai_watch_has_changes(const struct ardai_watch *w);

/*
 * writes the rendered text to w->path atomically (creating the folder and file when needed,
 * keeping the file's mode), then reparses it. 0, or -1 with errno set.
 */
int ardai_watch_save(struct ardai_watch *w);

#endif
