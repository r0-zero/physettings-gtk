/*
 * plymouth — the files behind the Boot splash page: the themes plymouth has installed, the
 * theme plymouthd.conf picks, and the boot setup that decides whether the splash shows.
 *
 * Plymouth keeps one folder per theme in /usr/share/plymouth/themes; a folder is a theme when
 * it holds NAME/NAME.plymouth, which is also the rule plymouth-set-default-theme uses. The
 * theme in use is Theme= in the [Daemon] section of /etc/plymouth/plymouthd.conf, or of
 * /usr/share/plymouth/plymouthd.defaults when the first does not set it. The splash is copied
 * into the initramfs, so a new theme shows only after the initramfs is rebuilt.
 *
 * Nothing here writes to /etc: the page changes the theme through a root command (see
 * ply_apply_script). This module does not depend on GTK, so it can be tested on its own.
 */
#ifndef PLYMOUTH_H
#define PLYMOUTH_H

#include <stddef.h>

#define PLY_THEMES_DIR "/usr/share/plymouth/themes"
#define PLY_CONF "/etc/plymouth/plymouthd.conf"
#define PLY_DEFAULTS "/usr/share/plymouth/plymouthd.defaults"
#define PLY_MKINITCPIO_CONF "/etc/mkinitcpio.conf"
#define PLY_MKINITCPIO_CONF_D "/etc/mkinitcpio.conf.d"
#define PLY_BOOT_DIR "/boot"

struct ply_theme {
	char *id;          /* folder name, what plymouth-set-default-theme takes */
	char *name;        /* Name= of [Plymouth Theme], or id when it has none */
	char *description; /* Description=, or NULL */
	char *module;      /* ModuleName= (script, two-step, text, details, ...), or NULL */
	char *preview;     /* an image that shows the whole splash (preview.png), or NULL */
	char *background;  /* the theme's background image, or NULL */
	char *logo;        /* the theme's logo or watermark image, or NULL */
};

struct ply_themes {
	struct ply_theme *v;
	size_t n;
};

/*
 * the value of key in [section] of an ini style file (plymouth's own format), malloc'd, or
 * NULL. Whitespace around the value is dropped; the last line that sets it wins.
 */
char *ply_ini_get(const char *text, const char *section, const char *key);

/* reads a whole file, malloc'd and NUL terminated, or NULL with errno set */
char *ply_read_file(const char *path);

/* the themes in dir, sorted by id; an unreadable dir gives an empty list */
void ply_themes_load(struct ply_themes *t, const char *dir);
void ply_themes_free(struct ply_themes *t);

/* the index of the theme with this id, or -1 */
int ply_themes_find(const struct ply_themes *t, const char *id);

/*
 * the theme plymouthd uses: Theme= from conf, else from defaults, malloc'd, or NULL when
 * neither sets one. Either path may be NULL.
 */
char *ply_current_theme(const char *conf, const char *defaults);

/* 1 when id is a safe theme folder name (letters, digits, '.', '_', '+', '-', not ".." ) */
int ply_id_ok(const char *id);

/*
 * whether the plymouth hook is in HOOKS of mkinitcpio.conf or one of the .conf drop-ins in
 * conf_d (a later file wins, as mkinitcpio sources them in that order): 1 yes, 0 no, -1 when HOOKS
 * could not be read at all. conf_d may be NULL.
 */
int ply_hook_enabled(const char *conf, const char *conf_d);

/*
 * 1 when the kernel command line (the text of /proc/cmdline) asks plymouth for the splash:
 * splash, rhgb or plymouth.force-splash. Without one plymouth shows its details screen.
 */
int ply_cmdline_has_splash(const char *cmdline);

/*
 * 1 when the theme setting is newer than every initramfs-*.img in boot_dir, so the splash
 * at the next boot is still the old one; 0 when an image is as new or newer; -1 when either
 * side could not be read.
 */
int ply_rebuild_pending(const char *conf, const char *boot_dir);

/*
 * the shell script the page runs as root, with the theme id as $1: it sets the theme and
 * rebuilds every initramfs preset. Static, not to be freed.
 */
const char *ply_apply_script(void);

#endif
