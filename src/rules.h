/*
 * rules — model of pdwm's window rules file.
 *
 * pdwm reads its rules from libdwm-conf.so, which pdwmc builds from
 * $XDG_CONFIG_HOME/phyos/pdwm/rules (or /etc/xdg/pdwm/rules when there is none there).
 * That file is C: one initializer
 *
 *	static struct Rule rules[] = {
 *		{ NULL, "pavucontrol", NULL, 0, 1, 0, 1, 1, 1, -1 },
 *		...
 *	};
 *
 * with pdwm's struct Rule fields: class, instance, title, tags, isfloating, isterminal,
 * iscentered, noswallow, managedsize, monitor. pdwm applies every rule whose class, instance
 * and title are substrings of the window's (NULL matches anything), in order, so a later rule
 * wins. This module reads the list, lets it be edited and writes it back. The text before and
 * after the list is kept, and so are comments inside it. It does not depend on GTK.
 */
#ifndef RULES_H
#define RULES_H

#include <stddef.h>

enum rule_match { RULE_CLASS, RULE_INSTANCE, RULE_TITLE, RULE_NMATCH };

enum rule_flag {
	RULE_FLOATING,    /* isfloating */
	RULE_TERMINAL,    /* isterminal: it can swallow the windows it starts */
	RULE_CENTERED,    /* iscentered */
	RULE_NOSWALLOW,   /* noswallow: a terminal never swallows it */
	RULE_MANAGEDSIZE, /* managedsize: opens at half the monitor's width and height */
	RULE_NFLAGS
};

struct win_rule {
	/* what the window's class, instance and title must contain; NULL matches any */
	char *match[RULE_NMATCH];
	/* a field written as something other than a string or NULL (say TERMCLASS), kept as
	 * written; match[] is NULL for it then. NULL for a plain field */
	char *match_raw[RULE_NMATCH];
	char *tags;    /* as written: "0", "1 << 8", "SPTAG(0)" */
	int flags[RULE_NFLAGS];
	int monitor;   /* -1 for the monitor the window opens on */
	char *comment; /* comments on the lines above the entry, or NULL */
	char *trail;   /* a comment after the entry on the same line, or NULL */
};

struct rules {
	char *path;
	char *head;        /* text up to and including the list's opening brace */
	char *tail;        /* text from the list's closing brace on */
	char *end_comment; /* comments after the last entry, or NULL */
	struct win_rule *rules;
	size_t len;
};

/* file pdwmc builds from, malloc'd; NULL when neither XDG_CONFIG_HOME nor HOME is set */
char *rules_default_path(void);

/* the rules phyOS ships, which the build uses when the file above is missing */
#define RULES_SYSTEM_PATH "/etc/xdg/pdwm/rules"

/*
 * parses text. Returns 0, or -1 with *err set to a malloc'd message (with its line number)
 * when the file is not a list pdwmc could have written. rules->path is left NULL.
 */
int rules_parse(struct rules *rules, const char *text, char **err);

/* reads and parses path; returns 0 or -1 with *err set (errno is set when it cannot be read) */
int rules_load(struct rules *rules, const char *path, char **err);
void rules_free(struct rules *rules);

/* the file's text with the current rules, malloc'd */
char *rules_format(const struct rules *rules);

/* appends a rule that matches nothing yet and changes nothing, returns its index */
size_t rules_add(struct rules *rules);
void rules_remove(struct rules *rules, size_t i);
/* moves rule i one place up (dir < 0) or down; returns its new index */
size_t rules_move(struct rules *rules, size_t i, int dir);

/* sets match field m to value (copied), NULL or "" for any; drops a raw field */
void rules_set_match(struct win_rule *r, enum rule_match m, const char *value);

/*
 * the tag mask tags stands for: "0", "256", "0x100", "1 << 8", "(1 << 2) | (1 << 3)".
 * -1 when it is anything else (SPTAG(0), a macro), which is then kept as written
 */
long rules_tag_mask(const char *tags);

/* tags text for mask: "0", "1 << 3", "1 << 0 | 1 << 3"; malloc'd */
char *rules_tags_string(unsigned long mask);

/* 1 when the rule has no class, instance or title, so it applies to every window */
int rules_matches_every_window(const struct win_rule *r);

/* index of the first rule other than skip that matches the same class, instance and title,
 * or -1 */
long rules_same_match(const struct rules *rules, size_t skip);

/* "Firefox", "class Firefox, title “Picture-in-Picture”", "Every window"; malloc'd */
char *rules_match_label(const struct win_rule *r);

/*
 * reads what `xprop WM_CLASS _NET_WM_NAME WM_NAME` printed for one window: instance and class
 * from WM_CLASS, the title from _NET_WM_NAME or else WM_NAME. Each out value is malloc'd or
 * NULL. Returns 0 when WM_CLASS was there, -1 otherwise.
 */
int rules_parse_xprop(const char *out, char **class, char **instance, char **title);

#endif
