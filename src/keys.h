/*
 * keys — model of pdwm's key bindings file.
 *
 * pdwm reads its bindings from libdwm-conf.so, which pdwmc builds from
 * $XDG_CONFIG_HOME/phyos/pdwm/keys. That file is C: one initializer
 *
 *	static const struct Key keys[] = {
 *		{ Win|Shift, XK_a, spawn, SHCMD("ardai-popup") },
 *		...
 *	};
 *
 * This module reads that list, lets it be edited and writes it back. The text before and
 * after the list is kept as it is, and so are comments inside it. It does not depend on
 * GTK, so it can be tested on its own.
 */
#ifndef KEYS_H
#define KEYS_H

#include <stddef.h>

/* modifier names dwm-conf.c defines (Win is Mod4Mask, Alt is Mod1Mask) */
enum {
	KEY_MOD_WIN = 1 << 0,
	KEY_MOD_CONTROL = 1 << 1,
	KEY_MOD_ALT = 1 << 2,
	KEY_MOD_SHIFT = 1 << 3,
};

enum key_action {
	KEY_ACTION_COMMAND,  /* spawn, SHCMD("cmd") */
	KEY_ACTION_TERMINAL, /* spawn, SHCMD(MAKETERM(TERMINAL, " -e cmd")) */
	KEY_ACTION_FUNCTION, /* any other pdwm function with its argument as written */
};

struct key_bind {
	unsigned mods;   /* KEY_MOD_* */
	char *mods_extra; /* other modifier words, joined with '|', or NULL */
	char *keysym;    /* as written, e.g. "XK_a" */
	char *func;      /* e.g. "spawn" */
	char *arg;       /* as written, e.g. "SHCMD(\"ardai-popup\")" or "{0}" */
	char *comment;   /* comments on the lines above the entry, or NULL */
	char *trail;     /* a comment after the entry on the same line, or NULL */
};

struct keys {
	char *path;
	char *head;      /* text up to and including the list's opening brace */
	char *tail;      /* text from the list's closing brace on */
	char *end_comment; /* comments after the last entry, or NULL */
	struct key_bind *binds;
	size_t len;
};

/* file pdwmc builds from, malloc'd; NULL when neither XDG_CONFIG_HOME nor HOME is set */
char *keys_default_path(void);

/*
 * parses text. Returns 0, or -1 with *err set to a malloc'd message (with its line number)
 * when the file is not a list pdwmc could have written. keys->path is left NULL.
 */
int keys_parse(struct keys *keys, const char *text, char **err);

/* reads and parses path; returns 0 or -1 with *err set (errno is set when it cannot be read) */
int keys_load(struct keys *keys, const char *path, char **err);
void keys_free(struct keys *keys);

/* the file's text with the current bindings, malloc'd */
char *keys_format(const struct keys *keys);

/*
 * writes keys_format() to path atomically, keeping the previous file as path.bak.
 * Returns 0 or -1 with errno set.
 */
int keys_save_to(const struct keys *keys, const char *path);

/* appends an empty binding (no modifier, no key, "Run a command") and returns its index */
size_t keys_add(struct keys *keys);
void keys_remove(struct keys *keys, size_t i);

/* index of the first binding other than skip with the same modifiers and key, or -1 */
long keys_clash(const struct keys *keys, size_t skip);

/* "Win|Shift", "0" when there is none; malloc'd */
char *keys_mods_string(unsigned mods, const char *extra);

/* "Win + Shift + Enter", for showing (Ctrl for Control, ` for grave and so on); malloc'd */
char *keys_shortcut_label(const struct key_bind *b);

/* "XK_Return" -> "Return", "XK_AudioMute" -> "AudioMute"; points into keysym */
const char *keys_key_name(const char *keysym);

/*
 * keysym for an X key name as GDK reports it: "a" -> "XK_a", "XF86AudioMute" ->
 * "XK_AudioMute" (the name dwm-conf.c defines), other XF86 keys -> "XF86XK_Name". malloc'd
 */
char *keys_keysym_for_name(const char *name);

/* which kind of action b is; *cmd gets the command for COMMAND and TERMINAL, malloc'd */
enum key_action keys_action(const struct key_bind *b, char **cmd);

/* makes b run cmd, in a terminal when terminal is set */
void keys_set_command(struct key_bind *b, const char *cmd, int terminal);

/* sets func and arg as written */
void keys_set_function(struct key_bind *b, const char *func, const char *arg);

/* a binding pdwm has built in (it is not in the keys file and cannot be changed here) */
struct key_builtin {
	unsigned mods;
	const char *keysym;
	const char *what;
};

/* the built-in binding with these modifiers and key, or NULL */
const struct key_builtin *keys_builtin_clash(unsigned mods, const char *extra,
					     const char *keysym);

/* every built-in binding, for listing */
const struct key_builtin *keys_builtins(size_t *n);

#endif
