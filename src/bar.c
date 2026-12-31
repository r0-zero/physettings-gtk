/*
 * bar — reads and writes the dwmblocks layout. See bar.h.
 *
 * Only the small part of libconfig syntax that dwmblocks files use is understood:
 * comments, "key = value;" with string and integer values, and @include lines.
 */
#include "bar.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAIN_CFG "dwmblocks.cfg"
#define BLOCK_DIR "statusbar"
#define SYSTEM_DIR "/usr/share/phyos/dwmblocks"

/* --- small helpers ------------------------------------------------------ */

static char *
xstrdup(const char *s)
{
	char *p = strdup(s ? s : "");

	if (!p)
		abort();
	return p;
}

static char *
path_join(const char *a, const char *b)
{
	size_t la = strlen(a), lb = strlen(b);
	char *p = malloc(la + lb + 2);

	if (!p)
		abort();
	memcpy(p, a, la);
	p[la] = '/';
	memcpy(p + la + 1, b, lb + 1);
	return p;
}

/* whole file as a string, NULL on error (errno set) */
static char *
read_file(const char *path)
{
	FILE *f = fopen(path, "r");
	char *buf = NULL;
	size_t len = 0, cap = 0, n;

	if (!f)
		return NULL;
	do {
		if (cap - len < 4096) {
			cap = cap ? cap * 2 : 8192;
			buf = realloc(buf, cap);
			if (!buf)
				abort();
		}
		n = fread(buf + len, 1, cap - len - 1, f);
		len += n;
	} while (n > 0);
	if (ferror(f)) {
		int e = errno;

		fclose(f);
		free(buf);
		errno = e;
		return NULL;
	}
	fclose(f);
	buf[len] = '\0';
	return buf;
}

/* writes text to path through path.tmp and rename(), so readers never see half a file */
static int
write_file_atomic(const char *path, const char *text)
{
	size_t lp = strlen(path), lt = strlen(text);
	char *tmp = malloc(lp + 5);
	FILE *f;
	int ok;

	if (!tmp)
		abort();
	memcpy(tmp, path, lp);
	memcpy(tmp + lp, ".tmp", 5);
	f = fopen(tmp, "w");
	if (!f) {
		free(tmp);
		return -1;
	}
	ok = fwrite(text, 1, lt, f) == lt;
	ok = (fflush(f) == 0) && ok;
	ok = (fsync(fileno(f)) == 0) && ok;
	if (fclose(f) != 0)
		ok = 0;
	if (!ok || rename(tmp, path) != 0) {
		int e = errno;

		unlink(tmp);
		free(tmp);
		errno = e;
		return -1;
	}
	free(tmp);
	return 0;
}

/* --- tokenizer ---------------------------------------------------------- */

enum tok { T_END, T_WORD, T_STRING, T_INT, T_PUNCT, T_INCLUDE, T_ERROR };

struct lexer {
	const char *p;
	char *text; /* malloc'd value of the last T_WORD / T_STRING / T_INCLUDE */
	long num;
	char punct;
};

static void
skip_space(struct lexer *lx)
{
	for (;;) {
		while (isspace((unsigned char)*lx->p))
			lx->p++;
		if (*lx->p == '#' || (lx->p[0] == '/' && lx->p[1] == '/')) {
			while (*lx->p && *lx->p != '\n')
				lx->p++;
		} else if (lx->p[0] == '/' && lx->p[1] == '*') {
			const char *e = strstr(lx->p + 2, "*/");

			lx->p = e ? e + 2 : lx->p + strlen(lx->p);
		} else {
			return;
		}
	}
}

/* reads a "..." string at lx->p into lx->text; returns 0 or -1 */
static int
lex_string(struct lexer *lx)
{
	size_t cap = 32, len = 0;
	char *out = malloc(cap);

	if (!out)
		abort();
	lx->p++; /* opening quote */
	while (*lx->p && *lx->p != '"') {
		char c = *lx->p++;

		if (c == '\\') {
			switch (*lx->p) {
			case 'n': c = '\n'; break;
			case 't': c = '\t'; break;
			case 'r': c = '\r'; break;
			case 'f': c = '\f'; break;
			case '\0': free(out); return -1;
			default: c = *lx->p; break;
			}
			lx->p++;
		}
		if (len + 2 > cap) {
			cap *= 2;
			out = realloc(out, cap);
			if (!out)
				abort();
		}
		out[len++] = c;
	}
	if (*lx->p != '"') {
		free(out);
		return -1;
	}
	lx->p++;
	out[len] = '\0';
	free(lx->text);
	lx->text = out;
	return 0;
}

static enum tok
lex(struct lexer *lx)
{
	skip_space(lx);
	if (!*lx->p)
		return T_END;
	if (*lx->p == '"')
		return lex_string(lx) == 0 ? T_STRING : T_ERROR;
	if (*lx->p == '@') {
		if (strncmp(lx->p, "@include", 8) != 0)
			return T_ERROR;
		lx->p += 8;
		skip_space(lx);
		if (*lx->p != '"' || lex_string(lx) != 0)
			return T_ERROR;
		return T_INCLUDE;
	}
	if (isdigit((unsigned char)*lx->p) || *lx->p == '-' || *lx->p == '+') {
		char *end;

		errno = 0;
		lx->num = strtol(lx->p, &end, 0);
		if (end == lx->p || errno)
			return T_ERROR;
		lx->p = end;
		if (*lx->p == 'L') /* libconfig 64-bit suffix */
			lx->p++;
		return T_INT;
	}
	if (isalpha((unsigned char)*lx->p) || *lx->p == '_') {
		const char *s = lx->p;

		while (isalnum((unsigned char)*lx->p) || *lx->p == '_' || *lx->p == '-')
			lx->p++;
		free(lx->text);
		lx->text = strndup(s, lx->p - s);
		if (!lx->text)
			abort();
		return T_WORD;
	}
	lx->punct = *lx->p++;
	return T_PUNCT;
}

/* --- block files -------------------------------------------------------- */

int
bar_parse_block(const char *text, char **cmd, int *interval, int *signal)
{
	struct lexer lx = { .p = text };
	int have = 0;
	enum tok t;

	*cmd = NULL;
	while ((t = lex(&lx)) != T_END && t != T_ERROR) {
		char *key;

		if (t != T_WORD)
			continue;
		key = lx.text;
		lx.text = NULL;
		t = lex(&lx);
		if (t != T_PUNCT || (lx.punct != '=' && lx.punct != ':')) {
			free(key);
			continue;
		}
		t = lex(&lx);
		if (!strcmp(key, "cmd") && t == T_STRING) {
			free(*cmd);
			*cmd = lx.text;
			lx.text = NULL;
			have |= 1;
		} else if (!strcmp(key, "interval") && t == T_INT) {
			*interval = (int)lx.num;
			have |= 2;
		} else if (!strcmp(key, "signal") && t == T_INT) {
			*signal = (int)lx.num;
			have |= 4;
		}
		free(key);
	}
	free(lx.text);
	if (have != 7) {
		free(*cmd);
		*cmd = NULL;
		return -1;
	}
	return 0;
}

char *
bar_format_block(const struct bar_block *b)
{
	size_t len = strlen(b->cmd), i, j = 0;
	char *esc = malloc(len * 2 + 1), *out;
	int n;

	if (!esc)
		abort();
	for (i = 0; i < len; i++) {
		char c = b->cmd[i];

		if (c == '"' || c == '\\')
			esc[j++] = '\\';
		else if (c == '\n')
			c = ' ';
		esc[j++] = c;
	}
	esc[j] = '\0';
	n = snprintf(NULL, 0, "{\ncmd = \"%s\";\ninterval = %d;\nsignal = %d;\n}\n",
		     esc, b->interval, b->signal);
	out = malloc(n + 1);
	if (!out)
		abort();
	snprintf(out, n + 1, "{\ncmd = \"%s\";\ninterval = %d;\nsignal = %d;\n}\n",
		 esc, b->interval, b->signal);
	free(esc);
	return out;
}

/* --- loading ------------------------------------------------------------ */

char *
bar_default_dir(void)
{
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	char *base, *dir;

	if (xdg && *xdg)
		base = xstrdup(xdg);
	else if (home && *home)
		base = path_join(home, ".config");
	else
		return NULL;
	dir = path_join(base, "phyos/dwmblocks");
	free(base);
	return dir;
}

static int
cmp_block_name(const void *a, const void *b)
{
	const struct bar_block *x = a, *y = b;

	return strcmp(x->name, y->name);
}

static void
push_block(struct bar *bar, const char *name, char *cmd, int interval, int signal, int system)
{
	struct bar_block *b;

	bar->blocks = realloc(bar->blocks, (bar->len + 1) * sizeof(*bar->blocks));
	if (!bar->blocks)
		abort();
	b = &bar->blocks[bar->len++];
	b->name = xstrdup(name);
	b->cmd = cmd;
	b->interval = interval;
	b->signal = signal;
	b->active = 0;
	b->dirty = 0;
	b->system = system;
}

static long
find_block(const struct bar *bar, const char *name)
{
	size_t i;

	for (i = 0; i < bar->len; i++)
		if (!strcmp(bar->blocks[i].name, name))
			return (long)i;
	return -1;
}

char *
bar_system_dir(void)
{
	const char *env = getenv("PHYOS_DWMBLOCKS_SYSTEM_DIR");

	return xstrdup(env && *env ? env : SYSTEM_DIR);
}

static int
user_has_file(const struct bar *bar, const char *file)
{
	char *sdir = path_join(bar->dir, BLOCK_DIR), *path = path_join(sdir, file);
	int r = access(path, F_OK) == 0;

	free(path);
	free(sdir);
	return r;
}

/* mkdir -p */
static int
make_dirs(const char *dir)
{
	char *p = xstrdup(dir), *s;
	int r = 0;

	for (s = p + 1; *s && r == 0; s++) {
		if (*s != '/')
			continue;
		*s = '\0';
		if (mkdir(p, 0755) != 0 && errno != EEXIST)
			r = -1;
		*s = '/';
	}
	if (r == 0 && mkdir(p, 0755) != 0 && errno != EEXIST)
		r = -1;
	free(p);
	return r;
}

/* reads every <dir>/statusbar/<name>.cfg whose name is not listed yet */
static int
load_block_files(struct bar *bar, const char *dir, int system)
{
	char *sdir = path_join(dir, BLOCK_DIR);
	DIR *d = opendir(sdir);
	struct dirent *e;

	if (!d) {
		int err = errno;

		free(sdir);
		errno = err;
		return -1;
	}
	while ((e = readdir(d))) {
		size_t n = strlen(e->d_name);
		char *path, *text, *cmd, *name;
		int interval = 0, signal = 0;

		if (n <= 4 || strcmp(e->d_name + n - 4, ".cfg") != 0 || e->d_name[0] == '.')
			continue;
		name = strndup(e->d_name, n - 4);
		if (!name)
			abort();
		if (find_block(bar, name) >= 0 || (system && user_has_file(bar, e->d_name))) {
			/* the user's own file wins over the shipped one, even one that does
			 * not parse: saving must never overwrite it with the shipped text */
			free(name);
			continue;
		}
		path = path_join(sdir, e->d_name);
		text = read_file(path);
		free(path);
		if (!text) {
			free(name);
			continue;
		}
		if (bar_parse_block(text, &cmd, &interval, &signal) == 0)
			push_block(bar, name, cmd, interval, signal, system);
		free(name);
		free(text);
	}
	closedir(d);
	free(sdir);
	return 0;
}

/* name of a block from an include path: "statusbar/pOS-clock.cfg" -> "pOS-clock" */
static char *
include_name(const char *path)
{
	size_t n = strlen(BLOCK_DIR);
	const char *s = path;
	size_t len;

	if (!strncmp(s, BLOCK_DIR, n) && s[n] == '/')
		s += n + 1;
	else
		return NULL;
	if (strchr(s, '/'))
		return NULL;
	len = strlen(s);
	if (len > 4 && !strcmp(s + len - 4, ".cfg"))
		len -= 4;
	return strndup(s, len);
}

/* marks blocks listed in dwmblocks.cfg active and moves them to the front, in order */
static void
load_main_cfg(struct bar *bar)
{
	char *path = path_join(bar->dir, MAIN_CFG), *text = read_file(path);
	struct lexer lx;
	size_t next = 0;
	enum tok t;

	free(path);
	if (!text)
		return;
	lx = (struct lexer){ .p = text };
	while ((t = lex(&lx)) != T_END && t != T_ERROR) {
		char *name;
		long i;

		if (t == T_PUNCT && lx.punct == '{')
			bar->has_inline = 1;
		if (t != T_INCLUDE)
			continue;
		name = include_name(lx.text);
		i = name ? find_block(bar, name) : -1;
		if (i < 0 || bar->blocks[i].active) {
			if (i < 0) {
				bar->missing = realloc(bar->missing,
						       (bar->nmissing + 1) * sizeof(char *));
				if (!bar->missing)
					abort();
				bar->missing[bar->nmissing++] = xstrdup(lx.text);
			}
			free(name);
			continue;
		}
		bar->blocks[i].active = 1;
		bar_move(bar, (size_t)i, next++);
		free(name);
	}
	free(lx.text);
	free(text);
}

int
bar_load(struct bar *bar, const char *dir)
{
	int user, e;

	memset(bar, 0, sizeof(*bar));
	bar->dir = xstrdup(dir);
	bar->sysdir = bar_system_dir();
	user = load_block_files(bar, bar->dir, 0);
	e = errno;
	if (load_block_files(bar, bar->sysdir, 1) != 0 && user != 0) {
		bar_free(bar);
		errno = e;
		return -1;
	}
	qsort(bar->blocks, bar->len, sizeof(*bar->blocks), cmp_block_name);
	load_main_cfg(bar);
	return 0;
}

void
bar_free(struct bar *bar)
{
	size_t i;

	for (i = 0; i < bar->len; i++) {
		free(bar->blocks[i].name);
		free(bar->blocks[i].cmd);
	}
	for (i = 0; i < bar->nmissing; i++)
		free(bar->missing[i]);
	free(bar->blocks);
	free(bar->missing);
	free(bar->dir);
	free(bar->sysdir);
	memset(bar, 0, sizeof(*bar));
}

/* --- editing ------------------------------------------------------------ */

void
bar_move(struct bar *bar, size_t from, size_t to)
{
	struct bar_block tmp;

	if (from >= bar->len || to >= bar->len || from == to)
		return;
	tmp = bar->blocks[from];
	if (from < to)
		memmove(&bar->blocks[from], &bar->blocks[from + 1],
			(to - from) * sizeof(tmp));
	else
		memmove(&bar->blocks[to + 1], &bar->blocks[to], (from - to) * sizeof(tmp));
	bar->blocks[to] = tmp;
}

size_t
bar_active_count(const struct bar *bar)
{
	size_t n = 0;

	while (n < bar->len && bar->blocks[n].active)
		n++;
	return n;
}

size_t
bar_set_active(struct bar *bar, size_t i, int on)
{
	size_t n = bar_active_count(bar), to;

	if (i >= bar->len || !bar->blocks[i].active == !on)
		return i;
	if (on) {
		bar->blocks[i].active = 1;
		bar_move(bar, i, n);
		return n;
	}
	bar->blocks[i].active = 0;
	/* after the move the active part is one shorter: n - 1 blocks */
	bar_move(bar, i, n - 1);
	for (to = n - 1; to + 1 < bar->len; to++) {
		if (strcmp(bar->blocks[to].name, bar->blocks[to + 1].name) <= 0)
			break;
		bar_move(bar, to, to + 1);
	}
	return to;
}

long
bar_signal_clash(const struct bar *bar, size_t skip, int sig)
{
	size_t i;

	if (sig <= 0)
		return -1;
	for (i = 0; i < bar->len; i++)
		if (i != skip && bar->blocks[i].active && bar->blocks[i].signal == sig)
			return (long)i;
	return -1;
}

/* --- saving ------------------------------------------------------------- */

static char *
format_main_cfg(const struct bar *bar)
{
	size_t cap = 64, len, i;
	char *out = malloc(cap);
	int first = 1;

	if (!out)
		abort();
	len = (size_t)sprintf(out, "blocks = (\n");
	for (i = 0; i < bar->len; i++) {
		const struct bar_block *b = &bar->blocks[i];
		size_t need = strlen(b->name) + 40;

		if (!b->active)
			continue;
		if (len + need > cap) {
			cap = (len + need) * 2;
			out = realloc(out, cap);
			if (!out)
				abort();
		}
		len += (size_t)sprintf(out + len, "%s@include \"" BLOCK_DIR "/%s.cfg\"",
				       first ? "" : ",\n", b->name);
		first = 0;
	}
	if (len + 8 > cap) {
		out = realloc(out, len + 8);
		if (!out)
			abort();
	}
	sprintf(out + len, "%s);\n", first ? "" : "\n");
	return out;
}

int
bar_save(struct bar *bar)
{
	char *sdir = path_join(bar->dir, BLOCK_DIR);
	char *main_path = path_join(bar->dir, MAIN_CFG), *old, *text;
	size_t i;
	int ret = -1;

	/* a fresh home may have no folder yet when every block comes from the system one */
	if (make_dirs(sdir) != 0)
		goto out;
	for (i = 0; i < bar->len; i++) {
		struct bar_block *b = &bar->blocks[i];
		char *file, *path;
		int r;

		/* dwmblocks reads only the user's folder: copy shipped blocks that are on */
		if (!b->dirty && !(b->active && b->system))
			continue;
		file = malloc(strlen(b->name) + 5);
		if (!file)
			abort();
		sprintf(file, "%s.cfg", b->name);
		path = path_join(sdir, file);
		text = bar_format_block(b);
		r = write_file_atomic(path, text);
		free(text);
		free(path);
		free(file);
		if (r != 0)
			goto out;
		b->dirty = 0;
		b->system = 0;
	}

	old = read_file(main_path);
	if (old) {
		char *bak = malloc(strlen(main_path) + 5);
		int r;

		if (!bak)
			abort();
		sprintf(bak, "%s.bak", main_path);
		r = write_file_atomic(bak, old);
		free(bak);
		free(old);
		if (r != 0)
			goto out;
	}
	text = format_main_cfg(bar);
	ret = write_file_atomic(main_path, text);
	free(text);
	if (ret == 0) {
		for (i = 0; i < bar->nmissing; i++)
			free(bar->missing[i]);
		free(bar->missing);
		bar->missing = NULL;
		bar->nmissing = 0;
		bar->has_inline = 0;
	}
out:
	free(sdir);
	free(main_path);
	return ret;
}
