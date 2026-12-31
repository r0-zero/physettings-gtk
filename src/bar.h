/*
 * bar — model of the pdwm status bar (the dwmblocks built into pdwm).
 *
 * dwmblocks reads $XDG_CONFIG_HOME/phyos/dwmblocks/dwmblocks.cfg, a libconfig list of
 * @include lines, one per active block. Every block lives in its own file under
 * statusbar/<name>.cfg with cmd, interval and signal. phyOS also ships default block files
 * in /usr/share/phyos/dwmblocks/statusbar; a block found only there is listed too, and its
 * file is copied to the user's folder when it is turned on or changed, since dwmblocks reads
 * only that folder. A user file with the same name wins. This module reads and writes that
 * layout and does not depend on GTK, so it can be tested on its own.
 */
#ifndef BAR_H
#define BAR_H

#include <stddef.h>

/* dwmblocks copies cmd into a char[50] buffer, so longer commands are cut or overflow */
#define BAR_CMD_MAX 49
#define BAR_SIGNAL_MAX 30
#define BAR_INTERVAL_MAX 86400

struct bar_block {
	char *name;     /* file name without .cfg, e.g. "pOS-clock" */
	char *cmd;
	int interval;   /* seconds, 0 = only on signal */
	int signal;     /* SIGRTMIN + signal refreshes the block, 0 = none */
	int active;     /* listed in dwmblocks.cfg */
	int dirty;      /* cmd, interval or signal changed since load */
	int system;     /* the file is only in the system folder, not in the user's yet */
};

struct bar {
	char *dir;              /* .../phyos/dwmblocks */
	char *sysdir;           /* /usr/share/phyos/dwmblocks: default block files */
	struct bar_block *blocks; /* active blocks first, in bar order, then the rest */
	size_t len;
	int has_inline;         /* dwmblocks.cfg holds blocks that are not @include lines */
	char **missing;         /* @include lines that point at files that do not exist */
	size_t nmissing;
};

/* directory dwmblocks reads from, malloc'd; NULL when neither XDG_CONFIG_HOME nor HOME is set */
char *bar_default_dir(void);

/* folder with the block files phyOS ships, malloc'd: $PHYOS_DWMBLOCKS_SYSTEM_DIR or
 * /usr/share/phyos/dwmblocks */
char *bar_system_dir(void);

/* loads dir and the system folder; returns 0, or -1 with errno set when neither statusbar
 * folder can be read */
int bar_load(struct bar *bar, const char *dir);
void bar_free(struct bar *bar);

/* moves block from index from to index to, keeping the others in order */
void bar_move(struct bar *bar, size_t from, size_t to);

/* number of active blocks; they are always at the front of bar->blocks */
size_t bar_active_count(const struct bar *bar);

/*
 * turns block i on or off. A block turned on goes to the end of the bar; a block turned off
 * joins the inactive ones in name order. Returns the block's new index.
 */
size_t bar_set_active(struct bar *bar, size_t i, int on);

/* index of the first active block other than skip that uses signal sig, or -1 */
long bar_signal_clash(const struct bar *bar, size_t skip, int sig);

/*
 * writes every dirty block file, copies active blocks that are only in the system folder to
 * the user's, and writes a new dwmblocks.cfg listing the active blocks in order.
 * The old dwmblocks.cfg is kept as dwmblocks.cfg.bak. Files are replaced atomically.
 * Returns 0 or -1 with errno set.
 */
int bar_save(struct bar *bar);

/* parses one block file's text; returns 0 when cmd, interval and signal were all found */
int bar_parse_block(const char *text, char **cmd, int *interval, int *signal);

/* formats a block file's text, malloc'd */
char *bar_format_block(const struct bar_block *b);

#endif
