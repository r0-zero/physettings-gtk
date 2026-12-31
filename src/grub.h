/*
 * grub — the files behind the Boot menu tab: the GRUB themes that are installed, the theme
 * /etc/default/grub picks, and the settings that decide whether a theme shows at all.
 *
 * A GRUB theme is a folder holding theme.txt. phyOS's theme packages install them to
 * /boot/grub/themes/NAME, Arch's grub package puts its own under /usr/share/grub/themes. The
 * theme in use is GRUB_THEME= in /etc/default/grub, the full path of a theme.txt. GRUB reads
 * it from grub.cfg, so a new theme shows only after grub-mkconfig has written grub.cfg again.
 *
 * Nothing here writes to /etc: the tab changes the theme through a root command (see
 * grub_apply_script). This module does not depend on GTK, so it can be tested on its own.
 */
#ifndef GRUB_H
#define GRUB_H

#include <stddef.h>

#define GRUB_DEFAULTS "/etc/default/grub"
#define GRUB_CFG "/boot/grub/grub.cfg"
#define GRUB_THEMES_BOOT "/boot/grub/themes"
#define GRUB_THEMES_SHARE "/usr/share/grub/themes"

struct grub_theme {
	char *id;          /* folder name */
	char *name;        /* id with a capital first letter, for the list */
	char *path;        /* the theme.txt path GRUB_THEME takes, without any test root */
	char *preview;     /* preview.png or screenshot.png in the folder, or NULL */
	char *background;  /* desktop-image of theme.txt when the file is there, or NULL */
};

struct grub_themes {
	struct grub_theme *v;
	size_t n;
};

/* reads a whole file, malloc'd and NUL terminated, or NULL with errno set */
char *grub_read_file(const char *path);

/*
 * the value of a shell assignment KEY=value in text (the format of /etc/default/grub),
 * malloc'd, or NULL. Quotes around the value are dropped, commented lines skipped, and the
 * last assignment wins.
 */
char *grub_defaults_get(const char *text, const char *key);

/* the value of a top level "key: value" line of a theme.txt, quotes dropped, or NULL */
char *grub_theme_get(const char *text, const char *key);

/*
 * adds the themes in dir to t. dir is where they are read from; sys_dir is the same folder
 * without the test root, used for each theme's path. A folder already in t by id is skipped,
 * so load /boot first. An unreadable dir adds nothing. The list is sorted by id.
 */
void grub_themes_add(struct grub_themes *t, const char *dir, const char *sys_dir);
void grub_themes_free(struct grub_themes *t);

/* the index of the theme whose path is path (repeated slashes ignored), or -1 */
int grub_themes_find(const struct grub_themes *t, const char *path);

/* GRUB_THEME= from the defaults file, malloc'd, or NULL when it sets none */
char *grub_current_theme(const char *defaults);

/* 1 when path is a theme.txt path the root script may take: absolute, only letters, digits
 * and "/._+-", no "..", ending in /theme.txt */
int grub_path_ok(const char *path);

/*
 * what in the defaults text keeps a theme from showing, as a short sentence, or NULL when
 * nothing does: a console only GRUB_TERMINAL_OUTPUT (or GRUB_TERMINAL), or a hidden menu.
 * Static, not to be freed.
 */
const char *grub_theme_blocker(const char *text);

/*
 * 1 when the defaults file is newer than grub.cfg, so the next boot still shows the old
 * menu; 0 when grub.cfg is as new or newer; -1 when either could not be read.
 */
int grub_mkconfig_pending(const char *defaults, const char *cfg);

/*
 * the shell script the tab runs as root, with the theme.txt path as $1, or an empty $1 for
 * GRUB's plain menu: it sets GRUB_THEME in /etc/default/grub (or comments it out) and writes
 * grub.cfg again. Static, not to be freed.
 */
const char *grub_apply_script(void);

/* the root script that only writes grub.cfg again */
const char *grub_mkconfig_script(void);

#endif
