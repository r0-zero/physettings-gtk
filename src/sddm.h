/*
 * sddm — the files behind the Login screen tab: the SDDM themes that are installed, the theme
 * SDDM's configuration picks, and whether SDDM is the display manager at all.
 *
 * An SDDM theme is a folder holding metadata.desktop, under /usr/share/sddm/themes (or the
 * ThemeDir= SDDM is told about). The theme in use is Current= in the [Theme] section. SDDM
 * reads /usr/lib/sddm/sddm.conf.d/ first, then /etc/sddm.conf.d/, then /etc/sddm.conf, each
 * folder in name order, and the last value read wins. An empty Current= means SDDM's built-in
 * theme.
 *
 * Nothing here writes to /etc: the tab changes the theme through a root command (see
 * sddm_apply_script). This module does not depend on GTK, so it can be tested on its own.
 */
#ifndef SDDM_H
#define SDDM_H

#include <stddef.h>

#define SDDM_CONF "/etc/sddm.conf"
#define SDDM_CONF_DIR "/etc/sddm.conf.d"
#define SDDM_SYS_CONF_DIR "/usr/lib/sddm/sddm.conf.d"
#define SDDM_THEMES "/usr/share/sddm/themes"
#define SDDM_DM_LINK "/etc/systemd/system/display-manager.service"

struct sddm_theme {
	char *id;          /* folder name, what Current= takes */
	char *name;        /* Name= of metadata.desktop, or id */
	char *description; /* Description=, or NULL */
	char *dir;         /* the theme folder, without any test root */
	char *preview;     /* the Screenshot= image when the file is there, or NULL */
	char *background;  /* background= of the theme's config file when it is there, or NULL */
	int qt6;           /* QtVersion=6: drawn by sddm-greeter-qt6, else by sddm-greeter */
};

struct sddm_themes {
	struct sddm_theme *v;
	size_t n;
};

/*
 * the value of key in [section] of an INI text (the format of sddm.conf and
 * metadata.desktop), malloc'd, or NULL. Spaces around the value are dropped, lines starting
 * with # or ; skipped, and the last assignment wins.
 */
char *sddm_ini_get(const char *text, const char *section, const char *key);

/*
 * the value of key in [section] after SDDM has read all its files: sys_dir/ *.conf, then
 * conf_dir/ *.conf, then conf, the later value winning. Any of them may be NULL or missing.
 * When source is not NULL it gets the file the value came from (malloc'd, NULL when none set
 * it). Returns NULL when no file sets the key.
 */
char *sddm_config_get(const char *sys_dir, const char *conf_dir, const char *conf,
		      const char *section, const char *key, char **source);

/*
 * adds the themes in dir to t. dir is where they are read from; sys_dir is the same folder
 * without the test root, used for each theme's dir. A folder already in t by id is skipped.
 * An unreadable dir adds nothing. The list is sorted by name.
 */
void sddm_themes_add(struct sddm_themes *t, const char *dir, const char *sys_dir);
void sddm_themes_free(struct sddm_themes *t);

/* the index of the theme with this id, or -1 */
int sddm_themes_find(const struct sddm_themes *t, const char *id);

/* 1 when id is a theme name the root script may take: letters, digits and "._+-", not
 * starting with "." or "-", at most 128 characters. The empty id (SDDM's own theme) is ok. */
int sddm_id_ok(const char *id);

/*
 * 1 when the display-manager.service link points at sddm.service, 0 when it points at
 * another display manager, -1 when there is no link (no display manager is enabled). When
 * other is not NULL and the link names another unit, it gets that unit's name, malloc'd.
 */
int sddm_is_display_manager(const char *link, char **other);

/*
 * the shell script the tab runs as root, with the theme id as $1 ("" for SDDM's own theme)
 * and, for tests only, the file to change as $2 (SDDM_CONF when unset). It sets Current= in
 * [Theme] of that file in place: the first Current= line there is changed, one is added
 * under [Theme] when the section has none, and a [Theme] section is added at the end when
 * the file has none. Comments and other lines stay; the old file is kept as .bak. A missing
 * file is created. Static, not to be freed.
 */
const char *sddm_apply_script(void);

#endif
