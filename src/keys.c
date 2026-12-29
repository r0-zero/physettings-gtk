/*
 * keys — reads and writes pdwm's key bindings file. See keys.h.
 *
 * Only what a Key initializer holds is understood: comments, string and character
 * literals, and brackets, so commas inside SHCMD("a, b") or {.v = &layouts[0]} do not
 * split an entry. Both layouts are read: the one-entry-per-line file pdwm ships and the
 * single-line file pdwmc -b writes. Entries are written back one per line.
 */
#include "keys.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* --- small helpers ------------------------------------------------------ */

struct buf {
	char *s;
	size_t len, cap;
};

static void
buf_add(struct buf *b, const char *s, size_t n)
{
	if (b->len + n + 1 > b->cap) {
		b->cap = (b->len + n + 1) * 2;
		b->s = realloc(b->s, b->cap);
		if (!b->s)
			abort();
	}
	memcpy(b->s + b->len, s, n);
	b->len += n;
	b->s[b->len] = '\0';
}

static void
buf_puts(struct buf *b, const char *s)
{
	buf_add(b, s, strlen(s));
}

static void
buf_printf(struct buf *b, const char *fmt, ...)
{
	va_list ap;
	char small[256], *big;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(small, sizeof(small), fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n < sizeof(small)) {
		buf_add(b, small, (size_t)n);
		return;
	}
	big = malloc((size_t)n + 1);
	if (!big)
		abort();
	va_start(ap, fmt);
	vsnprintf(big, (size_t)n + 1, fmt, ap);
	va_end(ap);
	buf_add(b, big, (size_t)n);
	free(big);
}

static char *
buf_take(struct buf *b)
{
	char *s = b->s;

	if (!s) {
		s = strdup("");
		if (!s)
			abort();
	}
	b->s = NULL;
	b->len = b->cap = 0;
	return s;
}

static char *
xstrdup(const char *s)
{
	char *p = strdup(s ? s : "");

	if (!p)
		abort();
	return p;
}

static char *
xstrndup(const char *s, size_t n)
{
	char *p = strndup(s, n);

	if (!p)
		abort();
	return p;
}

/* copy of s[0..n) without the white space around it */
static char *
trimmed(const char *s, size_t n)
{
	while (n && isspace((unsigned char)*s)) {
		s++;
		n--;
	}
	while (n && isspace((unsigned char)s[n - 1]))
		n--;
	return xstrndup(s, n);
}

static char *
errorf(const char *fmt, ...)
{
	va_list ap;
	char *s = NULL;

	va_start(ap, fmt);
	if (vasprintf(&s, fmt, ap) < 0)
		s = NULL;
	va_end(ap);
	return s ? s : xstrdup("out of memory");
}

static int
line_of(const char *text, const char *p)
{
	int line = 1;

	for (; text < p; text++)
		if (*text == '\n')
			line++;
	return line;
}

/* whole file as a string, NULL on error (errno set) */
static char *
read_file(const char *path)
{
	FILE *f = fopen(path, "r");
	struct buf b = { 0 };
	char chunk[8192];
	size_t n;

	if (!f)
		return NULL;
	while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
		buf_add(&b, chunk, n);
	if (ferror(f)) {
		int e = errno;

		fclose(f);
		free(b.s);
		errno = e ? e : EIO;
		return NULL;
	}
	fclose(f);
	return buf_take(&b);
}

static int
write_file_atomic(const char *path, const char *text)
{
	size_t lt = strlen(text);
	char *tmp = errorf("%s.tmp", path);
	FILE *f;
	int ok;

	f = fopen(tmp, "w");
	if (!f) {
		int e = errno;

		free(tmp);
		errno = e;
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
		errno = e ? e : EIO;
		return -1;
	}
	free(tmp);
	return 0;
}

/* --- scanning C text ------------------------------------------------------ */

/* p at a quote; returns the character after the closing quote, or NULL if unterminated */
static const char *
skip_literal(const char *p)
{
	char q = *p++;

	while (*p && *p != q && *p != '\n') {
		if (*p == '\\' && p[1])
			p++;
		p++;
	}
	return *p == q ? p + 1 : NULL;
}

/* p at "/" "*" or "//"; returns the character after the comment, or NULL if unterminated */
static const char *
skip_comment(const char *p)
{
	if (p[1] == '/') {
		const char *nl = strchr(p, '\n');

		return nl ? nl : p + strlen(p);
	}
	p = strstr(p + 2, "*/");
	return p ? p + 2 : NULL;
}

static int
is_comment(const char *p)
{
	return p[0] == '/' && (p[1] == '*' || p[1] == '/');
}

static int
is_ident_char(char c)
{
	return isalnum((unsigned char)c) || c == '_';
}

/* first '{' that opens the initializer of "keys[...] =", or NULL */
static const char *
find_list(const char *text)
{
	const char *p = text;

	while (*p) {
		if (is_comment(p)) {
			p = skip_comment(p);
			if (!p)
				return NULL;
			continue;
		}
		if (*p == '"' || *p == '\'') {
			p = skip_literal(p);
			if (!p)
				return NULL;
			continue;
		}
		if (!strncmp(p, "keys", 4) && (p == text || !is_ident_char(p[-1])) &&
		    !is_ident_char(p[4])) {
			const char *q = p + 4;

			while (isspace((unsigned char)*q))
				q++;
			if (*q == '[') {
				q = strchr(q, ']');
				if (!q)
					return NULL;
				q++;
				while (isspace((unsigned char)*q))
					q++;
				if (*q == '=') {
					q++;
					while (isspace((unsigned char)*q))
						q++;
					if (*q == '{')
						return q;
				}
			}
		}
		p++;
	}
	return NULL;
}

/*
 * p just after an entry's '{'. Splits the fields at top-level commas into out (up to max)
 * and returns the character after the matching '}', or NULL with *why set.
 */
static const char *
split_entry(const char *p, char **out, int max, int *nout, const char **why)
{
	const char *start = p;
	int depth = 0, n = 0;

	for (;;) {
		if (!*p) {
			*why = p;
			return NULL;
		}
		if (is_comment(p)) {
			p = skip_comment(p);
			if (!p) {
				*why = start;
				return NULL;
			}
			continue;
		}
		if (*p == '"' || *p == '\'') {
			const char *q = skip_literal(p);

			if (!q) {
				*why = p;
				return NULL;
			}
			p = q;
			continue;
		}
		if (*p == '(' || *p == '{' || *p == '[') {
			depth++;
		} else if (*p == ')' || *p == ']' || (*p == '}' && depth > 0)) {
			depth--;
		} else if ((*p == ',' && depth == 0) || *p == '}') {
			char *f = trimmed(start, (size_t)(p - start));

			if (*p == '}' && !*f && n > 0) { /* "{ a, b, c, d, }" */
				free(f);
			} else if (n < max) {
				out[n++] = f;
			} else {
				free(f);
				n++;
			}
			if (*p == '}') {
				*nout = n;
				return p + 1;
			}
			start = p + 1;
		}
		p++;
	}
}

/* --- modifiers ------------------------------------------------------------ */

static const struct {
	const char *name;
	unsigned bit;
} mod_names[] = {
	{ "Win", KEY_MOD_WIN },       { "Mod4Mask", KEY_MOD_WIN },
	{ "Control", KEY_MOD_CONTROL }, { "ControlMask", KEY_MOD_CONTROL },
	{ "Alt", KEY_MOD_ALT },       { "Mod1Mask", KEY_MOD_ALT },
	{ "Shift", KEY_MOD_SHIFT },   { "ShiftMask", KEY_MOD_SHIFT },
};

/* the order modifiers are written and shown in */
static const struct {
	const char *name;
	unsigned bit;
} mod_order[] = {
	{ "Win", KEY_MOD_WIN },
	{ "Control", KEY_MOD_CONTROL },
	{ "Alt", KEY_MOD_ALT },
	{ "Shift", KEY_MOD_SHIFT },
};

static void
parse_mods(const char *s, unsigned *mods, char **extra)
{
	struct buf ex = { 0 };
	const char *p = s;

	*mods = 0;
	while (*p) {
		const char *bar = strchr(p, '|');
		size_t n = bar ? (size_t)(bar - p) : strlen(p), i;
		char *w = trimmed(p, n);
		int known = 0;

		for (i = 0; i < sizeof(mod_names) / sizeof(mod_names[0]); i++) {
			if (!strcmp(w, mod_names[i].name)) {
				*mods |= mod_names[i].bit;
				known = 1;
			}
		}
		if (!known && *w && strcmp(w, "0") != 0) {
			if (ex.len)
				buf_puts(&ex, "|");
			buf_puts(&ex, w);
		}
		free(w);
		p += n;
		if (*p == '|')
			p++;
	}
	*extra = ex.len ? buf_take(&ex) : NULL;
}

char *
keys_mods_string(unsigned mods, const char *extra)
{
	struct buf b = { 0 };
	size_t i;

	for (i = 0; i < sizeof(mod_order) / sizeof(mod_order[0]); i++) {
		if (!(mods & mod_order[i].bit))
			continue;
		if (b.len)
			buf_puts(&b, "|");
		buf_puts(&b, mod_order[i].name);
	}
	if (extra && *extra) {
		if (b.len)
			buf_puts(&b, "|");
		buf_puts(&b, extra);
	}
	if (!b.len)
		buf_puts(&b, "0");
	return buf_take(&b);
}

/* --- reading ---------------------------------------------------------------- */

char *
keys_default_path(void)
{
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");

	/* the same place pdwmc's set_dwm_data_dir() picks */
	if (xdg && *xdg)
		return errorf("%s/phyos/pdwm/keys", xdg);
	if (home && *home)
		return errorf("%s/.config/phyos/pdwm/keys", home);
	return NULL;
}

static void
add_comment(char **dst, const char *p, size_t n)
{
	char *c = trimmed(p, n);
	char *joined;

	if (!*dst) {
		*dst = c;
		return;
	}
	joined = errorf("%s\n%s", *dst, c);
	free(*dst);
	free(c);
	*dst = joined;
}

static void
push_bind(struct keys *keys, char **f, char *comment)
{
	struct key_bind *b;

	keys->binds = realloc(keys->binds, (keys->len + 1) * sizeof(*keys->binds));
	if (!keys->binds)
		abort();
	b = &keys->binds[keys->len++];
	memset(b, 0, sizeof(*b));
	parse_mods(f[0], &b->mods, &b->mods_extra);
	free(f[0]);
	b->keysym = f[1];
	b->func = f[2];
	b->arg = f[3];
	b->comment = comment;
}

int
keys_parse(struct keys *keys, const char *text, char **err)
{
	const char *open = find_list(text), *p;
	char *comment = NULL;
	int last_line = -1; /* line where the previous entry ended */

	memset(keys, 0, sizeof(*keys));
	*err = NULL;
	if (!open) {
		*err = xstrdup("there is no \"keys[] = { ... }\" list in it");
		return -1;
	}
	keys->head = xstrndup(text, (size_t)(open - text + 1));
	p = open + 1;
	for (;;) {
		while (isspace((unsigned char)*p))
			p++;
		if (!*p) {
			*err = errorf("line %d: the keys list never closes", line_of(text, p));
			goto fail;
		}
		if (is_comment(p)) {
			const char *end = skip_comment(p);

			if (!end) {
				*err = errorf("line %d: a comment never closes", line_of(text, p));
				goto fail;
			}
			if (keys->len && line_of(text, p) == last_line &&
			    !keys->binds[keys->len - 1].trail)
				add_comment(&keys->binds[keys->len - 1].trail, p,
					    (size_t)(end - p));
			else
				add_comment(&comment, p, (size_t)(end - p));
			p = end;
			continue;
		}
		if (*p == '#') {
			*err = errorf("line %d: preprocessor lines inside the list can only be "
				      "edited by hand", line_of(text, p));
			goto fail;
		}
		if (*p == '}') {
			keys->end_comment = comment;
			comment = NULL;
			keys->tail = xstrdup(p);
			return 0;
		}
		if (*p == '{') {
			char *f[4] = { 0 };
			const char *why = NULL, *end;
			int n = 0, i;

			end = split_entry(p + 1, f, 4, &n, &why);
			if (!end) {
				*err = errorf("line %d: an entry never closes", line_of(text, why));
				goto fail;
			}
			if (n != 4) {
				for (i = 0; i < 4; i++)
					free(f[i]);
				*err = errorf("line %d: an entry has %d fields, pdwm's Key has 4 "
					      "(modifiers, key, function, argument)",
					      line_of(text, p), n);
				goto fail;
			}
			push_bind(keys, f, comment);
			comment = NULL;
			last_line = line_of(text, end);
			p = end;
			while (isspace((unsigned char)*p) && *p != '\n')
				p++;
			if (*p == ',')
				p++;
			continue;
		}
		*err = errorf("line %d: unexpected \"%c\" in the keys list", line_of(text, p), *p);
		goto fail;
	}
fail:
	free(comment);
	keys_free(keys);
	return -1;
}

int
keys_load(struct keys *keys, const char *path, char **err)
{
	char *text = read_file(path);

	if (!text) {
		int e = errno;

		memset(keys, 0, sizeof(*keys));
		*err = errorf("%s", strerror(e));
		errno = e;
		return -1;
	}
	if (keys_parse(keys, text, err) != 0) {
		free(text);
		errno = EINVAL;
		return -1;
	}
	free(text);
	keys->path = xstrdup(path);
	return 0;
}

static void
bind_free(struct key_bind *b)
{
	free(b->mods_extra);
	free(b->keysym);
	free(b->func);
	free(b->arg);
	free(b->comment);
	free(b->trail);
}

void
keys_free(struct keys *keys)
{
	size_t i;

	for (i = 0; i < keys->len; i++)
		bind_free(&keys->binds[i]);
	free(keys->binds);
	free(keys->path);
	free(keys->head);
	free(keys->tail);
	free(keys->end_comment);
	memset(keys, 0, sizeof(*keys));
}

/* --- writing ---------------------------------------------------------------- */

static void
put_comment(struct buf *b, const char *c)
{
	const char *p = c;

	while (*p) {
		const char *nl = strchr(p, '\n');
		size_t n = nl ? (size_t)(nl - p) : strlen(p);
		char *line = trimmed(p, n);

		buf_printf(b, "    %s\n", line);
		free(line);
		p += n;
		if (*p)
			p++;
	}
}

char *
keys_format(const struct keys *keys)
{
	struct buf b = { 0 };
	size_t i;

	buf_puts(&b, keys->head ? keys->head : "static const struct Key keys[] = {");
	buf_puts(&b, "\n");
	for (i = 0; i < keys->len; i++) {
		const struct key_bind *k = &keys->binds[i];
		char *mods = keys_mods_string(k->mods, k->mods_extra);
		char *m = errorf("%s,", mods), *s = errorf("%s,", k->keysym),
		     *f = errorf("%s,", k->func);

		if (k->comment)
			put_comment(&b, k->comment);
		buf_printf(&b, "    { %-13s %-22s %-15s %s },", m, s, f, k->arg);
		if (k->trail)
			buf_printf(&b, " %s", k->trail);
		buf_puts(&b, "\n");
		free(mods);
		free(m);
		free(s);
		free(f);
	}
	if (keys->end_comment)
		put_comment(&b, keys->end_comment);
	buf_puts(&b, keys->tail ? keys->tail : "};\n");
	if (b.s[b.len - 1] != '\n')
		buf_puts(&b, "\n");
	return buf_take(&b);
}

int
keys_save_to(const struct keys *keys, const char *path)
{
	char *text = keys_format(keys), *old = read_file(path);
	int r = 0;

	if (old) {
		char *bak = errorf("%s.bak", path);

		r = write_file_atomic(bak, old);
		free(bak);
		free(old);
	}
	if (r == 0)
		r = write_file_atomic(path, text);
	free(text);
	return r;
}

/* --- editing ------------------------------------------------------------------ */

size_t
keys_add(struct keys *keys)
{
	struct key_bind *b;

	keys->binds = realloc(keys->binds, (keys->len + 1) * sizeof(*keys->binds));
	if (!keys->binds)
		abort();
	b = &keys->binds[keys->len];
	memset(b, 0, sizeof(*b));
	b->keysym = xstrdup("");
	b->func = xstrdup("spawn");
	b->arg = xstrdup("SHCMD(\"\")");
	return keys->len++;
}

void
keys_remove(struct keys *keys, size_t i)
{
	if (i >= keys->len)
		return;
	bind_free(&keys->binds[i]);
	memmove(&keys->binds[i], &keys->binds[i + 1],
		(keys->len - i - 1) * sizeof(*keys->binds));
	keys->len--;
}

static int
same_extra(const char *a, const char *b)
{
	return !strcmp(a ? a : "", b ? b : "");
}

long
keys_clash(const struct keys *keys, size_t skip)
{
	const struct key_bind *k = &keys->binds[skip];
	size_t i;

	if (!*k->keysym)
		return -1;
	for (i = 0; i < keys->len; i++) {
		const struct key_bind *o = &keys->binds[i];

		if (i != skip && o->mods == k->mods && same_extra(o->mods_extra, k->mods_extra) &&
		    !strcmp(o->keysym, k->keysym))
			return (long)i;
	}
	return -1;
}

/* --- keys and their names -------------------------------------------------------- */

/* XF86 keys dwm-conf.c gives a short XK_ name */
static const char *const xf86_short[] = {
	"AudioMute",       "AudioRaiseVolume",  "AudioLowerVolume", "AudioPrev",
	"AudioNext",       "AudioPause",        "AudioPlay",        "AudioStop",
	"AudioRewind",     "AudioForward",      "AudioMicMute",     "PowerOff",
	"TouchpadToggle",  "MonBrightnessUp",   "MonBrightnessDown", "KbdBrightnessDown",
	"KbdBrightnessUp",
};

const char *
keys_key_name(const char *keysym)
{
	if (!strncmp(keysym, "XF86XK_", 7))
		return keysym + 7;
	if (!strncmp(keysym, "XK_", 3))
		return keysym + 3;
	return keysym;
}

char *
keys_keysym_for_name(const char *name)
{
	size_t i;

	if (!strncmp(name, "XF86", 4)) {
		for (i = 0; i < sizeof(xf86_short) / sizeof(xf86_short[0]); i++)
			if (!strcmp(name + 4, xf86_short[i]))
				return errorf("XK_%s", name + 4);
		return errorf("XF86XK_%s", name + 4);
	}
	return errorf("XK_%s", name);
}

/* how a few X key names are shown */
static const struct {
	const char *name, *shown;
} key_shown[] = {
	{ "grave", "`" },        { "minus", "-" },      { "equal", "=" },
	{ "comma", "," },        { "period", "." },     { "slash", "/" },
	{ "backslash", "\\" },  { "semicolon", ";" },  { "apostrophe", "'" },
	{ "bracketleft", "[" },  { "bracketright", "]" }, { "Return", "Enter" },
	{ "space", "Space" },    { "Escape", "Esc" },   { "BackSpace", "Backspace" },
	{ "Prior", "Page Up" },  { "Next", "Page Down" },
};

char *
keys_shortcut_label(const struct key_bind *b)
{
	struct buf out = { 0 };
	const char *key = keys_key_name(b->keysym);
	size_t i;

	for (i = 0; i < sizeof(mod_order) / sizeof(mod_order[0]); i++) {
		if (b->mods & mod_order[i].bit) {
			/* written Control in the file, shown Ctrl like on the keyboard */
			buf_puts(&out, mod_order[i].bit == KEY_MOD_CONTROL ? "Ctrl"
									   : mod_order[i].name);
			buf_puts(&out, " + ");
		}
	}
	for (i = 0; i < sizeof(key_shown) / sizeof(key_shown[0]); i++) {
		if (!strcmp(key, key_shown[i].name)) {
			key = key_shown[i].shown;
			break;
		}
	}
	if (b->mods_extra) {
		buf_puts(&out, b->mods_extra);
		buf_puts(&out, " + ");
	}
	if (!*key) {
		buf_puts(&out, "?");
	} else if (!key[1] && islower((unsigned char)*key)) {
		char up[2] = { (char)toupper((unsigned char)*key), 0 };

		buf_puts(&out, up);
	} else {
		buf_puts(&out, key);
	}
	return buf_take(&out);
}

/* --- actions ------------------------------------------------------------------- */

enum tok { T_END, T_IDENT, T_STR, T_PUNCT, T_BAD };

struct lexer {
	const char *p;
	char ident[64];
	struct buf str;
	char punct;
};

/* reads one token; adjacent string literals are joined like the compiler does */
static enum tok
lex(struct lexer *lx)
{
	while (isspace((unsigned char)*lx->p))
		lx->p++;
	if (!*lx->p)
		return T_END;
	if (is_ident_char(*lx->p)) {
		size_t n = 0;

		while (is_ident_char(*lx->p)) {
			if (n + 1 < sizeof(lx->ident))
				lx->ident[n++] = *lx->p;
			lx->p++;
		}
		lx->ident[n] = '\0';
		return T_IDENT;
	}
	if (*lx->p == '"') {
		free(lx->str.s);
		memset(&lx->str, 0, sizeof(lx->str));
		buf_puts(&lx->str, "");
		while (*lx->p == '"') {
			lx->p++;
			while (*lx->p && *lx->p != '"') {
				char c = *lx->p++;

				if (c == '\\') {
					switch (*lx->p) {
					case 'n': c = '\n'; break;
					case 't': c = '\t'; break;
					case '\0': return T_BAD;
					default: c = *lx->p; break;
					}
					lx->p++;
				}
				buf_add(&lx->str, &c, 1);
			}
			if (*lx->p != '"')
				return T_BAD;
			lx->p++;
			while (isspace((unsigned char)*lx->p))
				lx->p++;
		}
		return T_STR;
	}
	lx->punct = *lx->p++;
	return T_PUNCT;
}

static int
expect_ident(struct lexer *lx, const char *name)
{
	return lex(lx) == T_IDENT && !strcmp(lx->ident, name);
}

static int
expect_punct(struct lexer *lx, char c)
{
	return lex(lx) == T_PUNCT && lx->punct == c;
}

enum key_action
keys_action(const struct key_bind *b, char **cmd)
{
	struct lexer lx = { .p = b->arg };
	enum key_action kind = KEY_ACTION_FUNCTION;
	enum tok t;

	*cmd = NULL;
	if (strcmp(b->func, "spawn") != 0)
		return kind;
	if (!expect_ident(&lx, "SHCMD") || !expect_punct(&lx, '('))
		goto out;
	t = lex(&lx);
	if (t == T_STR) {
		if (expect_punct(&lx, ')') && lex(&lx) == T_END) {
			*cmd = buf_take(&lx.str);
			kind = KEY_ACTION_COMMAND;
		}
	} else if (t == T_IDENT && !strcmp(lx.ident, "MAKETERM")) {
		const char *s;

		if (!expect_punct(&lx, '(') || !expect_ident(&lx, "TERMINAL") ||
		    !expect_punct(&lx, ',') || lex(&lx) != T_STR)
			goto out;
		s = lx.str.s;
		while (*s == ' ')
			s++;
		if (strncmp(s, "-e ", 3) != 0)
			goto out;
		s += 3;
		while (*s == ' ')
			s++;
		if (expect_punct(&lx, ')') && expect_punct(&lx, ')') && lex(&lx) == T_END) {
			*cmd = xstrdup(s);
			kind = KEY_ACTION_TERMINAL;
		}
	}
out:
	free(lx.str.s);
	return kind;
}

/* cmd as the inside of a C string literal */
static char *
c_escape(const char *cmd)
{
	struct buf b = { 0 };
	const char *p;

	buf_puts(&b, "");
	for (p = cmd; *p; p++) {
		switch (*p) {
		case '"': buf_puts(&b, "\\\""); break;
		case '\\': buf_puts(&b, "\\\\"); break;
		case '\n': buf_puts(&b, "\\n"); break;
		case '\t': buf_puts(&b, "\\t"); break;
		default: buf_add(&b, p, 1); break;
		}
	}
	return buf_take(&b);
}

void
keys_set_command(struct key_bind *b, const char *cmd, int terminal)
{
	char *esc = c_escape(cmd);

	free(b->func);
	free(b->arg);
	b->func = xstrdup("spawn");
	if (terminal)
		b->arg = errorf("SHCMD(MAKETERM(TERMINAL, \" -e %s\"))", esc);
	else
		b->arg = errorf("SHCMD(\"%s\")", esc);
	free(esc);
}

void
keys_set_function(struct key_bind *b, const char *func, const char *arg)
{
	char *f = xstrdup(func), *a = xstrdup(arg && *arg ? arg : "{0}");

	free(b->func);
	free(b->arg);
	b->func = f;
	b->arg = a;
}

/* --- pdwm's built-in bindings ------------------------------------------------------ */

/* pdwm.c's defkeys: STACKKEYS(Mod4Mask, focus), STACKKEYS(Mod4Mask|ShiftMask, push) and
 * TAGKEYS for 1 to 9 */
#define TAG_KINDS 5
static struct key_builtin builtins[6 + 9 * TAG_KINDS];
static char tag_what[9][TAG_KINDS][40];
static size_t nbuiltins;

static const char *const digit_keysyms[9] = {
	"XK_1", "XK_2", "XK_3", "XK_4", "XK_5", "XK_6", "XK_7", "XK_8", "XK_9",
};

static void
init_builtins(void)
{
	static const struct {
		unsigned mods;
		const char *fmt;
	} tag_kinds[TAG_KINDS] = {
		{ KEY_MOD_WIN, "Go to tag %d" },
		{ KEY_MOD_WIN | KEY_MOD_CONTROL, "Show tag %d too" },
		{ KEY_MOD_WIN | KEY_MOD_SHIFT, "Move window to tag %d" },
		{ KEY_MOD_WIN | KEY_MOD_CONTROL | KEY_MOD_SHIFT, "Add window to tag %d" },
		{ KEY_MOD_WIN | KEY_MOD_ALT, "Swap with tag %d" },
	};
	static const struct key_builtin stack[6] = {
		{ KEY_MOD_WIN, "XK_j", "Focus the next window" },
		{ KEY_MOD_WIN, "XK_k", "Focus the master window" },
		{ KEY_MOD_WIN, "XK_v", "Focus the master window" },
		{ KEY_MOD_WIN | KEY_MOD_SHIFT, "XK_j", "Move the window down the stack" },
		{ KEY_MOD_WIN | KEY_MOD_SHIFT, "XK_k", "Make the window master" },
		{ KEY_MOD_WIN | KEY_MOD_SHIFT, "XK_v", "Make the window master" },
	};
	int t, k;

	if (nbuiltins)
		return;
	memcpy(builtins, stack, sizeof(stack));
	nbuiltins = 6;
	for (k = 0; k < TAG_KINDS; k++) {
		for (t = 0; t < 9; t++) {
			snprintf(tag_what[t][k], sizeof(tag_what[t][k]), tag_kinds[k].fmt, t + 1);
			builtins[nbuiltins].mods = tag_kinds[k].mods;
			builtins[nbuiltins].keysym = digit_keysyms[t];
			builtins[nbuiltins].what = tag_what[t][k];
			nbuiltins++;
		}
	}
}

const struct key_builtin *
keys_builtins(size_t *n)
{
	init_builtins();
	*n = nbuiltins;
	return builtins;
}

const struct key_builtin *
keys_builtin_clash(unsigned mods, const char *extra, const char *keysym)
{
	size_t i;

	if (extra && *extra)
		return NULL;
	init_builtins();
	for (i = 0; i < nbuiltins; i++)
		if (builtins[i].mods == mods && !strcmp(builtins[i].keysym, keysym))
			return &builtins[i];
	return NULL;
}
