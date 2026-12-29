/*
 * picom — reads and edits the compositor settings in picom.conf. See picom.h.
 *
 * The scanner follows just enough libconfig syntax to find top-level settings: "#" and "//"
 * line comments, block comments, double-quoted strings with escapes, and bracket depth.
 */
#include "picom.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const struct {
	const char *name;
	enum picom_type type;
} keys[PICOM_NKEYS] = {
	[PICOM_BACKEND] = { "backend", PICOM_STRING },
	[PICOM_VSYNC] = { "vsync", PICOM_BOOL },
	[PICOM_SHADOW] = { "shadow", PICOM_BOOL },
	[PICOM_SHADOW_RADIUS] = { "shadow-radius", PICOM_INT },
	[PICOM_FADING] = { "fading", PICOM_BOOL },
	[PICOM_ANIMATIONS] = { "animations", PICOM_BOOL },
	[PICOM_STIFFNESS_IN_TAG] = { "animation-stiffness-in-tag", PICOM_FLOAT },
	[PICOM_STIFFNESS_TAG_CHANGE] = { "animation-stiffness-tag-change", PICOM_FLOAT },
	[PICOM_ANIM_OPEN] = { "animation-for-open-window", PICOM_STRING },
	[PICOM_ANIM_UNMAP] = { "animation-for-unmap-window", PICOM_STRING },
	[PICOM_ANIM_PREV_TAG] = { "animation-for-prev-tag", PICOM_STRING },
	[PICOM_ANIM_NEXT_TAG] = { "animation-for-next-tag", PICOM_STRING },
	[PICOM_FADE_NEXT_TAG] = { "enable-fading-next-tag", PICOM_BOOL },
	[PICOM_FADE_PREV_TAG] = { "enable-fading-prev-tag", PICOM_BOOL },
};

static const char *const backends[] = { "glx", "xrender", "xr_glx_hybrid", "egl" };
static const char *const anim_open[] = { "none", "fly-in", "slide-up", "slide-down",
					 "slide-left", "slide-right", "squeeze",
					 "squeeze-bottom", "zoom" };
static const char *const anim_unmap[] = { "none", "slide-out-center", "squeeze",
					  "squeeze-bottom", "zoom" };
static const char *const anim_prev[] = { "none", "minimize", "slide-out-center", "slide-down",
					 "slide-up", "squeeze", "squeeze-bottom", "zoom" };
static const char *const anim_next[] = { "none", "fly-in", "maximize", "slide-in-center",
					 "slide-down", "slide-up", "squeeze", "squeeze-bottom",
					 "zoom" };

#define LEN(a) (sizeof(a) / sizeof((a)[0]))

/* --- small helpers ------------------------------------------------------ */

static char *
xstrndup(const char *s, size_t n)
{
	char *p = malloc(n + 1);

	if (!p)
		abort();
	memcpy(p, s, n);
	p[n] = '\0';
	return p;
}

static char *
xstrdup(const char *s)
{
	return xstrndup(s, strlen(s));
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
		int e = errno ? errno : EIO;

		fclose(f);
		free(buf);
		errno = e;
		return NULL;
	}
	fclose(f);
	buf[len] = '\0';
	return buf;
}

/* writes text to path through path.tmp and rename(), keeping the file's mode */
static int
write_file_atomic(const char *path, const char *text, mode_t mode)
{
	size_t lp = strlen(path);
	char *tmp = malloc(lp + 5);
	FILE *f;
	int ok, e;

	if (!tmp)
		abort();
	sprintf(tmp, "%s.tmp", path);
	f = fopen(tmp, "w");
	if (!f) {
		free(tmp);
		return -1;
	}
	ok = fputs(text, f) >= 0;
	ok = fflush(f) == 0 && ok;
	ok = fsync(fileno(f)) == 0 && ok;
	ok = fclose(f) == 0 && ok;
	if (ok)
		chmod(tmp, mode);
	if (!ok || rename(tmp, path) != 0) {
		e = errno ? errno : EIO;
		unlink(tmp);
		free(tmp);
		errno = e;
		return -1;
	}
	free(tmp);
	return 0;
}

static int
key_char(int c)
{
	return isalnum(c) || c == '-' || c == '_' || c == '*';
}

static long
key_index(const char *s, size_t n)
{
	size_t i;

	for (i = 0; i < PICOM_NKEYS; i++)
		if (strlen(keys[i].name) == n && !strncmp(keys[i].name, s, n))
			return (long)i;
	return -1;
}

/* --- parsing -------------------------------------------------------------- */

/* skips a quoted string starting at s[i] == '"'; returns the index after the closing quote */
static size_t
skip_string(const char *s, size_t i)
{
	for (i++; s[i] && s[i] != '"' && s[i] != '\n'; i++)
		if (s[i] == '\\' && s[i + 1])
			i++;
	return s[i] == '"' ? i + 1 : i;
}

/*
 * reads the value of a setting starting at s[i]; stores its range and normalized text.
 * Returns 0 when it looks like a scalar value.
 */
static int
parse_value(const char *s, size_t i, struct picom_value *v, enum picom_type type)
{
	size_t start = i, end;

	if (s[i] == '"') {
		const char *p;
		char *out;
		size_t k = 0;

		end = skip_string(s, i);
		if (end == i + 1 || s[end - 1] != '"')
			return -1;
		out = malloc(end - start);
		if (!out)
			abort();
		for (p = s + start + 1; p < s + end - 1; p++) {
			if (*p == '\\' && p + 1 < s + end - 1)
				p++;
			out[k++] = *p;
		}
		out[k] = '\0';
		v->value = out;
	} else {
		for (end = i; s[end] && (isalnum((unsigned char)s[end]) || s[end] == '.' ||
					 s[end] == '-' || s[end] == '+'); end++)
			;
		if (end == start)
			return -1;
		v->value = xstrndup(s + start, end - start);
		if (type == PICOM_BOOL) {
			char *c;

			for (c = v->value; *c; c++)
				*c = (char)tolower((unsigned char)*c);
		}
	}
	v->start = start;
	v->end = end;
	v->found = 1;
	return 0;
}

void
picom_parse(struct picom *p, const char *text)
{
	const char *s;
	size_t i = 0;
	int depth = 0, line_start = 1;

	memset(p, 0, sizeof(*p));
	p->text = xstrdup(text);
	s = p->text;

	while (s[i]) {
		char c = s[i];

		if (c == '\n') {
			line_start = 1;
			i++;
			continue;
		}
		if (c == ' ' || c == '\t' || c == '\r') {
			i++;
			continue;
		}
		if (c == '#' || (c == '/' && s[i + 1] == '/')) {
			while (s[i] && s[i] != '\n')
				i++;
			continue;
		}
		if (c == '/' && s[i + 1] == '*') {
			const char *close = strstr(s + i + 2, "*/");

			i = close ? (size_t)(close - s) + 2 : strlen(s);
			continue;
		}
		if (c == '"') {
			i = skip_string(s, i);
			line_start = 0;
			continue;
		}
		if (c == '{' || c == '[' || c == '(') {
			depth++;
			i++;
			line_start = 0;
			continue;
		}
		if (c == '}' || c == ']' || c == ')') {
			if (depth > 0)
				depth--;
			i++;
			line_start = 0;
			continue;
		}
		if (c == ';' || c == ',') {
			/* a new statement may start on the same line */
			line_start = depth == 0;
			i++;
			continue;
		}
		if (depth == 0 && line_start && (isalpha((unsigned char)c) || c == '*')) {
			size_t ks = i, j;
			long k;

			while (key_char((unsigned char)s[i]))
				i++;
			k = key_index(s + ks, i - ks);
			for (j = i; s[j] == ' ' || s[j] == '\t'; j++)
				;
			if (s[j] == '=' || s[j] == ':') {
				for (j++; s[j] == ' ' || s[j] == '\t'; j++)
					;
				if (k >= 0 && !p->v[k].found)
					parse_value(s, j, &p->v[k], keys[k].type);
				i = j;
			}
			line_start = 0;
			continue;
		}
		line_start = 0;
		i++;
	}
}

int
picom_load(struct picom *p, const char *path)
{
	char *text = read_file(path);

	if (!text)
		return -1;
	picom_parse(p, text);
	free(text);
	p->path = xstrdup(path);
	return 0;
}

void
picom_free(struct picom *p)
{
	size_t i;

	for (i = 0; i < PICOM_NKEYS; i++)
		free(p->v[i].value);
	free(p->text);
	free(p->path);
	memset(p, 0, sizeof(*p));
}

char *
picom_default_path(void)
{
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	char *base, *dir_path, *flat_path;
	struct stat st;

	if (xdg && *xdg)
		base = xstrdup(xdg);
	else if (home && *home)
		base = path_join(home, ".config");
	else
		return NULL;
	dir_path = path_join(base, "picom/picom.conf");
	flat_path = path_join(base, "picom.conf");
	free(base);
	if (stat(dir_path, &st) != 0 && stat(flat_path, &st) == 0) {
		free(dir_path);
		return flat_path;
	}
	free(flat_path);
	return dir_path;
}

/* --- values ---------------------------------------------------------------- */

const char *
picom_key_name(enum picom_key k)
{
	return k < PICOM_NKEYS ? keys[k].name : NULL;
}

enum picom_type
picom_key_type(enum picom_key k)
{
	return keys[k].type;
}

const char *const *
picom_choices(enum picom_key k, size_t *n)
{
	switch (k) {
	case PICOM_BACKEND:
		*n = LEN(backends);
		return backends;
	case PICOM_ANIM_OPEN:
		*n = LEN(anim_open);
		return anim_open;
	case PICOM_ANIM_UNMAP:
		*n = LEN(anim_unmap);
		return anim_unmap;
	case PICOM_ANIM_PREV_TAG:
		*n = LEN(anim_prev);
		return anim_prev;
	case PICOM_ANIM_NEXT_TAG:
		*n = LEN(anim_next);
		return anim_next;
	default:
		*n = 0;
		return NULL;
	}
}

const char *
picom_get(const struct picom *p, enum picom_key k)
{
	return p->v[k].value;
}

int
picom_get_bool(const struct picom *p, enum picom_key k, int fallback)
{
	const char *v = p->v[k].value;

	if (!v)
		return fallback;
	if (!strcmp(v, "true"))
		return 1;
	if (!strcmp(v, "false"))
		return 0;
	return fallback;
}

double
picom_get_number(const struct picom *p, enum picom_key k, double fallback)
{
	const char *v = p->v[k].value;
	char *end;
	double d;

	if (!v)
		return fallback;
	d = strtod(v, &end);
	return end != v && *end == '\0' ? d : fallback;
}

void
picom_set(struct picom *p, enum picom_key k, const char *value)
{
	struct picom_value *v = &p->v[k];

	if (v->value && !strcmp(v->value, value))
		return;
	free(v->value);
	v->value = xstrdup(value);
	v->dirty = 1;
}

void
picom_set_bool(struct picom *p, enum picom_key k, int on)
{
	picom_set(p, k, on ? "true" : "false");
}

void
picom_set_number(struct picom *p, enum picom_key k, double n)
{
	char buf[64];

	if (keys[k].type == PICOM_INT)
		snprintf(buf, sizeof(buf), "%ld", (long)(n < 0 ? n - 0.5 : n + 0.5));
	else
		snprintf(buf, sizeof(buf), "%.1f", n);
	picom_set(p, k, buf);
}

size_t
picom_dirty_count(const struct picom *p)
{
	size_t i, n = 0;

	for (i = 0; i < PICOM_NKEYS; i++)
		n += p->v[i].dirty;
	return n;
}

/* --- writing ---------------------------------------------------------------- */

struct buf {
	char *s;
	size_t len, cap;
};

static void
buf_add(struct buf *b, const char *s, size_t n)
{
	if (b->len + n + 1 > b->cap) {
		while (b->len + n + 1 > b->cap)
			b->cap = b->cap ? b->cap * 2 : 4096;
		b->s = realloc(b->s, b->cap);
		if (!b->s)
			abort();
	}
	memcpy(b->s + b->len, s, n);
	b->len += n;
	b->s[b->len] = '\0';
}

static void
buf_str(struct buf *b, const char *s)
{
	buf_add(b, s, strlen(s));
}

/* the value as it goes in the file */
static void
add_value(struct buf *b, enum picom_key k, const char *value)
{
	const char *c;

	if (keys[k].type != PICOM_STRING) {
		buf_str(b, value);
		return;
	}
	buf_add(b, "\"", 1);
	for (c = value; *c; c++) {
		if (*c == '"' || *c == '\\')
			buf_add(b, "\\", 1);
		buf_add(b, c, 1);
	}
	buf_add(b, "\"", 1);
}

char *
picom_render(const struct picom *p)
{
	struct buf b = { 0 };
	size_t pos = 0, added = 0;
	const char *text = p->text ? p->text : "";

	buf_add(&b, "", 0);
	/* replace values in file order, so the copy walks forward */
	for (;;) {
		long next = -1;
		size_t i;

		for (i = 0; i < PICOM_NKEYS; i++) {
			const struct picom_value *v = &p->v[i];

			if (v->dirty && v->found && v->start >= pos &&
			    (next < 0 || v->start < p->v[next].start))
				next = (long)i;
		}
		if (next < 0)
			break;
		buf_add(&b, text + pos, p->v[next].start - pos);
		add_value(&b, (enum picom_key)next, p->v[next].value);
		pos = p->v[next].end;
	}
	buf_str(&b, text + pos);

	for (size_t i = 0; i < PICOM_NKEYS; i++) {
		const struct picom_value *v = &p->v[i];

		if (!v->dirty || v->found || !v->value)
			continue;
		if (!added) {
			if (b.len && b.s[b.len - 1] != '\n')
				buf_str(&b, "\n");
			buf_str(&b, b.len ? "\n# added by physettings-gtk\n"
					   : "# added by physettings-gtk\n");
			added = 1;
		}
		buf_str(&b, keys[i].name);
		buf_str(&b, " = ");
		add_value(&b, (enum picom_key)i, v->value);
		buf_str(&b, ";\n");
	}
	return b.s;
}

int
picom_save(struct picom *p)
{
	char *text, *bak, *path;
	struct stat st;
	mode_t mode = 0644;
	int e, exists;

	if (!p->path) {
		errno = EINVAL;
		return -1;
	}
	text = picom_render(p);
	exists = stat(p->path, &st) == 0;
	if (exists)
		mode = st.st_mode & 07777;
	if (exists && p->text) {
		bak = malloc(strlen(p->path) + 5);
		if (!bak)
			abort();
		sprintf(bak, "%s.bak", p->path);
		if (write_file_atomic(bak, p->text, mode) != 0) {
			e = errno;
			free(bak);
			free(text);
			errno = e;
			return -1;
		}
		free(bak);
	}
	if (write_file_atomic(p->path, text, mode) != 0) {
		e = errno;
		free(text);
		errno = e;
		return -1;
	}
	path = p->path;
	p->path = NULL;
	picom_free(p);
	picom_parse(p, text);
	p->path = path;
	free(text);
	return 0;
}
