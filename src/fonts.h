/*
 * fonts — the files behind the Fonts page.
 *
 * The default fonts are a fontconfig file physettings owns,
 * $XDG_CONFIG_HOME/fontconfig/conf.d/50-physettings-fonts.conf. Fontconfig reads the user's
 * conf.d (through 50-user.conf) before /etc/fonts/local.conf (51-local.conf) and the
 * distribution's generic lists (60-*.conf), and every rule here binds strongly, so a font
 * chosen here comes first for its generic family. /etc is never touched: with no rule left the
 * file is removed and the system defaults apply again.
 *
 * GTK apps take their interface font from gtk-font-name in gtk-3.0/settings.ini and
 * gtk-4.0/settings.ini. Only that key in the [Settings] group is changed; every other line
 * stays as it was.
 *
 * This module does not depend on GTK or fontconfig, so it can be tested on its own.
 */
#ifndef FONTS_H
#define FONTS_H

enum font_role {
	FONT_SANS,
	FONT_SERIF,
	FONT_MONO,
	FONT_EMOJI,
	FONT_NROLES
};

/* the generic family a role stands for: "sans-serif", "serif", "monospace", "emoji" */
const char *font_role_generic(enum font_role r);

/* the default fonts physettings sets; NULL means the system default */
struct fontconf {
	char *family[FONT_NROLES];
};

/* $XDG_CONFIG_HOME/fontconfig/conf.d/50-physettings-fonts.conf, malloc'd; NULL without HOME */
char *fontconf_default_path(void);

/* reads the rules out of a file written by fontconf_render; unknown parts are ignored */
void fontconf_parse(struct fontconf *c, const char *text);

/* reads path; a missing file loads as all system defaults. 0, or -1 with errno set */
int fontconf_load(struct fontconf *c, const char *path);

/* the fontconfig file for c, malloc'd, or NULL when every role is the system default */
char *fontconf_render(const struct fontconf *c);

/*
 * writes the file for c atomically, creating the folders above it, or removes it when every
 * role is the system default. 0, or -1 with errno set.
 */
int fontconf_save(const struct fontconf *c, const char *path);

/* sets one role (copies family; NULL or "" for the system default) */
void fontconf_set(struct fontconf *c, enum font_role r, const char *family);

/* both have the same families for every role */
int fontconf_equal(const struct fontconf *a, const struct fontconf *b);

void fontconf_copy(struct fontconf *dst, const struct fontconf *src);
void fontconf_free(struct fontconf *c);

/* --- GTK settings.ini ---------------------------------------------------- */

/* $XDG_CONFIG_HOME/<gtkdir>/settings.ini, e.g. gtkdir "gtk-4.0", malloc'd; NULL without HOME */
char *gtkini_path(const char *gtkdir);

/* the value of key in the [Settings] group, malloc'd, or NULL when it is not set */
char *gtkini_get(const char *text, const char *key);

/*
 * text with key set to value in [Settings], malloc'd: the key's line is replaced in place, or
 * added at the end of the group, or a [Settings] group is added at the end. text may be NULL.
 */
char *gtkini_set(const char *text, const char *key, const char *value);

/* the same for any [group] of a key file (pdwmbar.conf's [bar], for one) */
char *ini_get(const char *text, const char *group, const char *key);
char *ini_set(const char *text, const char *group, const char *key, const char *value);

/*
 * splits a Pango font description such as "Sans 10" or "Metropolis Black, 11" into its
 * family part (malloc'd, may be "") and size; *size is 0 when there is none
 */
void fontdesc_split(const char *desc, char **family, double *size);

/*
 * "family, size" as a Pango font description, malloc'd. The comma ends the family list, so a
 * family whose name ends in a style word ("Metropolis Black") is not read as a weight.
 */
char *fontdesc_format(const char *family, double size);

/* the family is one of the generic sans names ("Sans", "sans-serif"), in any case */
int fontdesc_is_generic_sans(const char *family);

#endif
