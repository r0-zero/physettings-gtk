/*
 * appearance — the files behind the Appearance page: the wallpaper link pOS-setbg keeps, the
 * rofi color scheme link, the power menu settings in phyos.conf, and the theme files phyOS
 * ships under $pOS_CONFIG_DIR.
 *
 * phyos.conf is a shell file that phyOS scripts source (pOS-powermenu among them), so it is
 * never rewritten from scratch: only the value of a changed KEY=value line is replaced, and
 * missing keys are added at the end. Comments and every other line stay as they were.
 * This module does not depend on GTK, so it can be tested on its own.
 */
#ifndef APPEARANCE_H
#define APPEARANCE_H

#include <stddef.h>

/* --- phyos.conf ------------------------------------------------------------ */

#define PHYCONF_POWERMENU_TYPE "POWERMENU_TYPE"
#define PHYCONF_POWERMENU_STYLE "POWERMENU_STYLE"
#define PHYCONF_POWERMENU_CONFIRM "POWERMENU_CONFIRM"

struct phyconf {
	char *path;
	char *text;     /* file contents as loaded, last saved, or edited by phyconf_set */
	int exists;     /* the file was on disk when loaded */
};

/* $XDG_CONFIG_HOME/phyos/phyos.conf, malloc'd; NULL when neither XDG_CONFIG_HOME nor HOME is set */
char *phyconf_default_path(void);

/* reads path; a missing file loads as empty. Returns 0, or -1 with errno set */
int phyconf_load(struct phyconf *c, const char *path);

/* uses text without touching the disk; c->path stays NULL */
void phyconf_parse(struct phyconf *c, const char *text);

void phyconf_free(struct phyconf *c);

/*
 * the value of key as the shell would see it (quotes removed; the last assignment wins),
 * malloc'd, or NULL when the file does not set it
 */
char *phyconf_get(const struct phyconf *c, const char *key);

/*
 * sets key in c->text: the value of its last assignment is replaced, or KEY=value is added
 * at the end. The value is written bare when the shell reads it back unchanged, otherwise in
 * single quotes. Returns 0, or -1 with errno EINVAL for a bad key or a value with a newline.
 */
int phyconf_set(struct phyconf *c, const char *key, const char *value);

/*
 * writes c->text to c->path atomically, keeping the old file as phyos.conf.bak and creating
 * the folder when needed. Returns 0 or -1 with errno set.
 */
int phyconf_save(struct phyconf *c);

/* --- theme files ------------------------------------------------------------- */

/* $pOS_CONFIG_DIR, or /usr/share/phyos/config, malloc'd */
char *phyos_config_dir(void);

/* NULL-terminated string lists returned below are freed with this */
void strv_free(char **v);
size_t strv_len(char *const *v);
int strv_index(char *const *v, const char *s);

/* "Default" first, then the type-N folders in cfgdir/rofi/powermenu, in number order */
char **powermenu_types(const char *cfgdir);

/* the style-N themes of a power menu type, in number order; empty for "Default" */
char **powermenu_styles(const char *cfgdir, const char *type);

/* the rofi color schemes in cfgdir/rofi/colors, without .rasi, sorted */
char **rofi_colors(const char *cfgdir);

/* $XDG_CONFIG_HOME/rofi/colors.rasi, the file rofi themes import, malloc'd */
char *rofi_colors_link_path(void);

/* the scheme link points at (cfgdir/rofi/colors/NAME.rasi), malloc'd, or NULL for another file */
char *rofi_color_current(const char *link, const char *cfgdir);

/*
 * points link at cfgdir/rofi/colors/name.rasi, atomically. A plain file in its place is kept
 * as colors.rasi.bak first. Returns 0, or -1 with errno set (ENOENT when the scheme is missing).
 */
int rofi_color_set(const char *link, const char *cfgdir, const char *name);

struct rasi_color {
	char name[32];
	unsigned rgba;  /* 0xRRGGBBAA */
};

/* the "name: #hex;" colors of a rofi colors file, in file order; returns how many (<= max) */
size_t rasi_colors(const char *path, struct rasi_color *out, size_t max);

/* parses #RGB, #RGBA, #RRGGBB or #RRGGBBAA into 0xRRGGBBAA; returns 0 or -1 */
int parse_hex_color(const char *s, size_t len, unsigned *rgba);

/* --- wallpaper ------------------------------------------------------------------ */

/* ${XDG_DATA_HOME:-~/.local/share}/bg, the link pOS-setbg points at the wallpaper, malloc'd */
char *wallpaper_link_path(void);

/* the file link resolves to, malloc'd, or NULL when there is none */
char *wallpaper_current(const char *link);

/* the name ends in .jpg, .jpeg or .png, in any case */
int is_wallpaper_name(const char *name);

/* full paths of the images directly in dir, sorted; empty when dir is missing */
char **wallpaper_list(const char *dir);

#endif
