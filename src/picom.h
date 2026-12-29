/*
 * picom — the compositor settings in picom.conf that the Compositor page edits.
 *
 * picom.conf is a libconfig file the user also edits by hand, so it is never rewritten from
 * scratch: only the value of each changed setting is replaced in place, and settings that are
 * missing are added at the end. Comments, rules and every other setting stay as they were.
 * Only top-level settings are looked at; anything inside { }, [ ] or ( ) is left alone.
 * This module does not depend on GTK, so it can be tested on its own.
 */
#ifndef PICOM_H
#define PICOM_H

#include <stddef.h>

enum picom_key {
	PICOM_BACKEND,
	PICOM_VSYNC,
	PICOM_SHADOW,
	PICOM_SHADOW_RADIUS,
	PICOM_FADING,
	PICOM_ANIMATIONS,
	PICOM_STIFFNESS_IN_TAG,
	PICOM_STIFFNESS_TAG_CHANGE,
	PICOM_ANIM_OPEN,
	PICOM_ANIM_UNMAP,
	PICOM_ANIM_PREV_TAG,
	PICOM_ANIM_NEXT_TAG,
	PICOM_FADE_NEXT_TAG,
	PICOM_FADE_PREV_TAG,
	PICOM_NKEYS
};

enum picom_type {
	PICOM_BOOL,     /* true / false */
	PICOM_INT,      /* written without a decimal point */
	PICOM_FLOAT,    /* written with one, so libconfig reads it as a float */
	PICOM_STRING,   /* written in double quotes */
};

struct picom_value {
	char *value;    /* normalized text: "true", "12", "12.0", unquoted string; NULL = unset */
	size_t start;   /* byte range of the value in text, valid when found */
	size_t end;
	int found;      /* the setting is in the file */
	int dirty;      /* changed since load */
};

struct picom {
	char *path;
	char *text;     /* file contents as loaded or last saved */
	struct picom_value v[PICOM_NKEYS];
};

/*
 * the file picom reads: $XDG_CONFIG_HOME/picom/picom.conf, or $XDG_CONFIG_HOME/picom.conf when
 * only that one exists. malloc'd; NULL when neither XDG_CONFIG_HOME nor HOME is set.
 */
char *picom_default_path(void);

/* reads and parses path; returns 0, or -1 with errno set */
int picom_load(struct picom *p, const char *path);

/* parses text without touching the disk; p->path stays NULL */
void picom_parse(struct picom *p, const char *text);

void picom_free(struct picom *p);

const char *picom_key_name(enum picom_key k);
enum picom_type picom_key_type(enum picom_key k);

/* values picom's animation and backend settings accept, or NULL with *n = 0 for other keys */
const char *const *picom_choices(enum picom_key k, size_t *n);

/* value as normalized text, or NULL when the file does not set it */
const char *picom_get(const struct picom *p, enum picom_key k);
int picom_get_bool(const struct picom *p, enum picom_key k, int fallback);
double picom_get_number(const struct picom *p, enum picom_key k, double fallback);

/* sets a value; marks it dirty only when it differs from what is there */
void picom_set(struct picom *p, enum picom_key k, const char *value);
void picom_set_bool(struct picom *p, enum picom_key k, int on);
void picom_set_number(struct picom *p, enum picom_key k, double n);

/* number of settings changed since load or the last save */
size_t picom_dirty_count(const struct picom *p);

/* the file's text with every dirty value applied, malloc'd */
char *picom_render(const struct picom *p);

/*
 * writes the rendered text to p->path atomically, keeping the old file as picom.conf.bak,
 * then reparses it. Returns 0 or -1 with errno set.
 */
int picom_save(struct picom *p);

#endif
