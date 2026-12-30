/*
 * appearance — phyos.conf, rofi color schemes, power menu themes and the wallpaper link.
 * See appearance.h.
 *
 * phyos.conf is read the way a POSIX shell reads simple assignments: KEY=value with an
 * optional "export ", a value that is bare, 'single quoted' or "double quoted", and "#"
 * comments. Lines that are anything else (if blocks, commands) are left alone.
 */
#include "appearance.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define LEN(a) (sizeof(a) / sizeof((a)[0]))

/* --- small helpers ------------------------------------------------------ */

static void *
xmalloc(size_t n)
{
	void *p = malloc(n ? n : 1);

	if (!p)
		abort();
	return p;
}

static char *
xstrndup(const char *s, size_t n)
{
	char *p = xmalloc(n + 1);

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
	char *p = xmalloc(la + lb + 2);

	memcpy(p, a, la);
	p[la] = '/';
	memcpy(p + la + 1, b, lb + 1);
	return p;
}

static char *
xdg_dir(const char *env, const char *fallback)
{
	const char *xdg = getenv(env), *home = getenv("HOME");

	if (xdg && *xdg)
		return xstrdup(xdg);
	if (home && *home)
		return path_join(home, fallback);
	return NULL;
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
	char *tmp = xmalloc(strlen(path) + 5);
	FILE *f;
	int ok, e;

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

/* mkdir -p for the folder that holds path */
static int
make_parent(const char *path)
{
	char *dir = xstrdup(path), *p;
	int ret = 0;

	p = strrchr(dir, '/');
	if (!p || p == dir) {
		free(dir);
		return 0;
	}
	*p = '\0';
	for (p = dir + 1; ; p++) {
		if (*p == '/' || *p == '\0') {
			char c = *p;

			*p = '\0';
			if (mkdir(dir, 0755) != 0 && errno != EEXIST) {
				ret = -1;
				break;
			}
			*p = c;
			if (c == '\0')
				break;
		}
	}
	free(dir);
	return ret;
}

/* --- phyos.conf ---------------------------------------------------------- */

struct assign {
	size_t vstart, vend;    /* byte range of the value as written, quotes included */
	char *value;            /* the value as the shell reads it */
};

static int
key_start(int c)
{
	return isalpha(c) || c == '_';
}

static int
key_char(int c)
{
	return isalnum(c) || c == '_';
}

static int
valid_key(const char *key)
{
	const char *p;

	if (!key || !key_start((unsigned char)*key))
		return 0;
	for (p = key + 1; *p; p++)
		if (!key_char((unsigned char)*p))
			return 0;
	return 1;
}

/*
 * reads the value that starts at s (inside one line ending at end); sets *vend past it and
 * returns it unquoted. Quoted parts and bare parts may follow each other, as in the shell.
 */
static char *
read_value(const char *s, const char *end, const char **vend)
{
	char *out = xmalloc((size_t)(end - s) + 1);
	size_t n = 0;
	const char *p = s;

	while (p < end && !isspace((unsigned char)*p) && *p != ';') {
		if (*p == '\'') {
			for (p++; p < end && *p != '\''; p++)
				out[n++] = *p;
			if (p < end)
				p++;
		} else if (*p == '"') {
			for (p++; p < end && *p != '"'; p++) {
				if (*p == '\\' && p + 1 < end && strchr("\"\\$`", p[1]))
					p++;
				out[n++] = *p;
			}
			if (p < end)
				p++;
		} else if (*p == '\\' && p + 1 < end) {
			out[n++] = p[1];
			p += 2;
		} else {
			out[n++] = *p++;
		}
	}
	out[n] = '\0';
	*vend = p;
	return out;
}

/* finds the last assignment of key in text; returns 1 and fills *a, or 0 */
static int
find_assign(const char *text, const char *key, struct assign *a)
{
	const char *line = text, *eol, *p, *k, *vend;
	size_t klen = strlen(key);
	int found = 0;

	while (*line) {
		eol = strchr(line, '\n');
		if (!eol)
			eol = line + strlen(line);
		p = line;
		while (p < eol && (*p == ' ' || *p == '\t'))
			p++;
		if ((size_t)(eol - p) > 7 && !strncmp(p, "export", 6) &&
		    isblank((unsigned char)p[6])) {
			p += 7;
			while (p < eol && isblank((unsigned char)*p))
				p++;
		}
		k = p;
		if (p < eol && key_start((unsigned char)*p)) {
			while (p < eol && key_char((unsigned char)*p))
				p++;
			if (p < eol && *p == '=' && (size_t)(p - k) == klen &&
			    !strncmp(k, key, klen)) {
				char *v = read_value(p + 1, eol, &vend);

				if (found)
					free(a->value);
				a->vstart = (size_t)(p + 1 - text);
				a->vend = (size_t)(vend - text);
				a->value = v;
				found = 1;
			}
		}
		line = *eol ? eol + 1 : eol;
	}
	return found;
}

/* true when the shell reads s back unchanged without quotes */
static int
plain_word(const char *s)
{
	const char *p;

	if (!*s)
		return 0;
	for (p = s; *p; p++)
		if (!isalnum((unsigned char)*p) && !strchr("_-./:,+@%", *p))
			return 0;
	return 1;
}

static char *
shell_quote(const char *s)
{
	size_t n = 2, i = 0;
	const char *p;
	char *out;

	if (plain_word(s))
		return xstrdup(s);
	for (p = s; *p; p++)
		n += *p == '\'' ? 4 : 1;
	out = xmalloc(n + 1);
	out[i++] = '\'';
	for (p = s; *p; p++) {
		if (*p == '\'') {
			memcpy(out + i, "'\\''", 4);
			i += 4;
		} else {
			out[i++] = *p;
		}
	}
	out[i++] = '\'';
	out[i] = '\0';
	return out;
}

char *
phyconf_default_path(void)
{
	char *base = xdg_dir("XDG_CONFIG_HOME", ".config"), *path;

	if (!base)
		return NULL;
	path = path_join(base, "phyos/phyos.conf");
	free(base);
	return path;
}

void
phyconf_parse(struct phyconf *c, const char *text)
{
	c->path = NULL;
	c->text = xstrdup(text ? text : "");
	c->exists = 0;
}

int
phyconf_load(struct phyconf *c, const char *path)
{
	char *text = read_file(path);

	if (!text && errno != ENOENT)
		return -1;
	phyconf_parse(c, text ? text : "");
	c->exists = text != NULL;
	c->path = xstrdup(path);
	free(text);
	return 0;
}

void
phyconf_free(struct phyconf *c)
{
	free(c->path);
	free(c->text);
	c->path = c->text = NULL;
}

char *
phyconf_get(const struct phyconf *c, const char *key)
{
	struct assign a;

	if (!c->text || !valid_key(key) || !find_assign(c->text, key, &a))
		return NULL;
	return a.value;
}

int
phyconf_set(struct phyconf *c, const char *key, const char *value)
{
	struct assign a;
	char *q, *out;
	size_t len, lq;

	if (!valid_key(key) || !value || strchr(value, '\n')) {
		errno = EINVAL;
		return -1;
	}
	q = shell_quote(value);
	lq = strlen(q);
	len = strlen(c->text);
	if (find_assign(c->text, key, &a)) {
		free(a.value);
		out = xmalloc(len - (a.vend - a.vstart) + lq + 1);
		memcpy(out, c->text, a.vstart);
		memcpy(out + a.vstart, q, lq);
		strcpy(out + a.vstart + lq, c->text + a.vend);
	} else {
		int nl = len > 0 && c->text[len - 1] != '\n';

		out = xmalloc(len + (size_t)nl + strlen(key) + lq + 3);
		sprintf(out, "%s%s%s=%s\n", c->text, nl ? "\n" : "", key, q);
	}
	free(q);
	free(c->text);
	c->text = out;
	return 0;
}

int
phyconf_save(struct phyconf *c)
{
	struct stat st;
	mode_t mode = 0644;
	char *old, *bak;

	if (!c->path) {
		errno = EINVAL;
		return -1;
	}
	if (make_parent(c->path) != 0)
		return -1;
	if (stat(c->path, &st) == 0) {
		mode = st.st_mode & 07777;
		old = read_file(c->path);
		if (!old)
			return -1;
		bak = xmalloc(strlen(c->path) + 5);
		sprintf(bak, "%s.bak", c->path);
		if (write_file_atomic(bak, old, mode) != 0) {
			int e = errno;

			free(old);
			free(bak);
			errno = e;
			return -1;
		}
		free(old);
		free(bak);
	}
	if (write_file_atomic(c->path, c->text, mode) != 0)
		return -1;
	c->exists = 1;
	return 0;
}

/* --- string lists ---------------------------------------------------------- */

void
strv_free(char **v)
{
	char **p;

	if (!v)
		return;
	for (p = v; *p; p++)
		free(*p);
	free(v);
}

size_t
strv_len(char *const *v)
{
	size_t n = 0;

	while (v && v[n])
		n++;
	return n;
}

int
strv_index(char *const *v, const char *s)
{
	size_t i;

	if (!s)
		return -1;
	for (i = 0; v && v[i]; i++)
		if (!strcmp(v[i], s))
			return (int)i;
	return -1;
}

struct strv {
	char **v;
	size_t n, cap;
};

static void
strv_push(struct strv *s, char *item)
{
	if (s->n + 2 > s->cap) {
		s->cap = s->cap ? s->cap * 2 : 8;
		s->v = realloc(s->v, s->cap * sizeof(*s->v));
		if (!s->v)
			abort();
	}
	s->v[s->n++] = item;
	s->v[s->n] = NULL;
}

static char **
strv_finish(struct strv *s)
{
	if (!s->v)
		strv_push(s, NULL);
	return s->v;
}

static int
cmp_version(const void *a, const void *b)
{
	return strverscmp(*(char *const *)a, *(char *const *)b);
}

static int
has_suffix(const char *s, const char *suffix)
{
	size_t ls = strlen(s), lx = strlen(suffix);

	return ls > lx && !strcasecmp(s + ls - lx, suffix);
}

/*
 * names in dir: folders whose name starts with prefix (want_dirs), or files ending in
 * suffix, with the suffix cut off. Sorted in version order, so style-10 comes after style-9.
 */
static char **
list_dir(const char *dir, int want_dirs, const char *prefix, const char *suffix,
	 const char *skip)
{
	struct strv out = { 0 };
	DIR *d = opendir(dir);
	struct dirent *e;
	struct stat st;
	char *full;
	int is_dir;

	if (!d)
		return strv_finish(&out);
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.')
			continue;
		full = path_join(dir, e->d_name);
		is_dir = stat(full, &st) == 0 && S_ISDIR(st.st_mode);
		free(full);
		if (want_dirs) {
			if (is_dir && !strncmp(e->d_name, prefix, strlen(prefix)))
				strv_push(&out, xstrdup(e->d_name));
		} else if (!is_dir && has_suffix(e->d_name, suffix)) {
			size_t n = strlen(e->d_name) - strlen(suffix);

			if (skip && strlen(skip) == n && !strncmp(e->d_name, skip, n))
				continue;
			strv_push(&out, xstrndup(e->d_name, n));
		}
	}
	closedir(d);
	if (out.n > 1)
		qsort(out.v, out.n, sizeof(*out.v), cmp_version);
	return strv_finish(&out);
}

/* --- theme files ------------------------------------------------------------- */

char *
phyos_config_dir(void)
{
	const char *env = getenv("pOS_CONFIG_DIR");

	return xstrdup(env && *env ? env : "/usr/share/phyos/config");
}

char **
powermenu_types(const char *cfgdir)
{
	char *dir = path_join(cfgdir, "rofi/powermenu");
	char **found = list_dir(dir, 1, "type-", NULL, NULL);
	struct strv out = { 0 };
	size_t i;

	strv_push(&out, xstrdup("Default"));
	for (i = 0; found[i]; i++)
		strv_push(&out, xstrdup(found[i]));
	strv_free(found);
	free(dir);
	return strv_finish(&out);
}

char **
powermenu_styles(const char *cfgdir, const char *type)
{
	char *rel, *dir, **v;
	struct strv none = { 0 };

	/* pOS-powermenu ignores the style for the default menu; a type is a single folder */
	if (!type || !strcmp(type, "Default") || strchr(type, '/') || type[0] == '.')
		return strv_finish(&none);
	rel = path_join("rofi/powermenu", type);
	dir = path_join(cfgdir, rel);
	v = list_dir(dir, 0, NULL, ".rasi", "confirm");
	free(rel);
	free(dir);
	return v;
}

char **
rofi_colors(const char *cfgdir)
{
	char *dir = path_join(cfgdir, "rofi/colors");
	char **v = list_dir(dir, 0, NULL, ".rasi", NULL);

	free(dir);
	return v;
}

char *
rofi_colors_link_path(void)
{
	char *base = xdg_dir("XDG_CONFIG_HOME", ".config"), *path;

	if (!base)
		return NULL;
	path = path_join(base, "rofi/colors.rasi");
	free(base);
	return path;
}

char *
rofi_color_current(const char *link, const char *cfgdir)
{
	char target[PATH_MAX], *dir, *real_dir, *real_target, *base, *name = NULL;
	size_t ld;

	if (!realpath(link, target))
		return NULL;
	real_target = target;
	dir = path_join(cfgdir, "rofi/colors");
	real_dir = realpath(dir, NULL);
	free(dir);
	if (!real_dir)
		return NULL;
	ld = strlen(real_dir);
	if (!strncmp(real_target, real_dir, ld) && real_target[ld] == '/') {
		base = real_target + ld + 1;
		if (!strchr(base, '/') && has_suffix(base, ".rasi"))
			name = xstrndup(base, strlen(base) - 5);
	}
	free(real_dir);
	return name;
}

int
rofi_color_set(const char *link, const char *cfgdir, const char *name)
{
	char *file, *rel, *tmp, *bak;
	struct stat st;
	int e;

	if (!name || !*name || strchr(name, '/') || name[0] == '.') {
		errno = EINVAL;
		return -1;
	}
	rel = xmalloc(strlen(name) + 18);
	sprintf(rel, "rofi/colors/%s.rasi", name);
	file = path_join(cfgdir, rel);
	free(rel);
	if (stat(file, &st) != 0 || !S_ISREG(st.st_mode)) {
		free(file);
		errno = ENOENT;
		return -1;
	}
	if (make_parent(link) != 0) {
		free(file);
		return -1;
	}
	/* a scheme written by hand is kept, not lost */
	if (lstat(link, &st) == 0 && !S_ISLNK(st.st_mode)) {
		bak = xmalloc(strlen(link) + 5);
		sprintf(bak, "%s.bak", link);
		if (rename(link, bak) != 0) {
			e = errno;
			free(bak);
			free(file);
			errno = e;
			return -1;
		}
		free(bak);
	}
	tmp = xmalloc(strlen(link) + 5);
	sprintf(tmp, "%s.tmp", link);
	unlink(tmp);
	if (symlink(file, tmp) != 0 || rename(tmp, link) != 0) {
		e = errno;
		unlink(tmp);
		free(tmp);
		free(file);
		errno = e;
		return -1;
	}
	free(tmp);
	free(file);
	return 0;
}

static int
hexval(int c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	c = tolower(c);
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

int
parse_hex_color(const char *s, size_t len, unsigned *rgba)
{
	unsigned v[8];
	size_t i, n;

	if (len < 2 || s[0] != '#')
		return -1;
	n = len - 1;
	if (n != 3 && n != 4 && n != 6 && n != 8)
		return -1;
	for (i = 0; i < n; i++) {
		int h = hexval((unsigned char)s[i + 1]);

		if (h < 0)
			return -1;
		v[i] = (unsigned)h;
	}
	if (n <= 4) {
		*rgba = (v[0] * 17u) << 24 | (v[1] * 17u) << 16 | (v[2] * 17u) << 8 |
			(n == 4 ? v[3] * 17u : 0xffu);
	} else {
		*rgba = (v[0] << 4 | v[1]) << 24 | (v[2] << 4 | v[3]) << 16 |
			(v[4] << 4 | v[5]) << 8 | (n == 8 ? (v[6] << 4 | v[7]) : 0xffu);
	}
	return 0;
}

size_t
rasi_colors(const char *path, struct rasi_color *out, size_t max)
{
	char *text = read_file(path), *p, *q, *h, *end;
	size_t n = 0, ln;

	if (!text)
		return 0;
	for (p = text; *p && n < max; p = *end ? end + 1 : end) {
		end = strchr(p, '\n');
		if (!end)
			end = p + strlen(p);
		while (p < end && isspace((unsigned char)*p))
			p++;
		q = p;
		while (q < end && (isalnum((unsigned char)*q) || *q == '-' || *q == '_'))
			q++;
		ln = (size_t)(q - p);
		if (!ln || ln >= sizeof(out->name))
			continue;
		while (q < end && isblank((unsigned char)*q))
			q++;
		if (q >= end || *q != ':')
			continue;
		for (q++; q < end && isblank((unsigned char)*q); q++)
			;
		h = q;
		if (q < end && *q == '#')
			for (q++; q < end && isxdigit((unsigned char)*q); q++)
				;
		if (parse_hex_color(h, (size_t)(q - h), &out[n].rgba) != 0)
			continue;
		memcpy(out[n].name, p, ln);
		out[n].name[ln] = '\0';
		n++;
	}
	free(text);
	return n;
}

/* --- wallpaper ------------------------------------------------------------------ */

char *
wallpaper_link_path(void)
{
	char *base = xdg_dir("XDG_DATA_HOME", ".local/share"), *path;

	if (!base)
		return NULL;
	path = path_join(base, "bg");
	free(base);
	return path;
}

char *
wallpaper_current(const char *link)
{
	struct stat st;

	if (!link || stat(link, &st) != 0 || !S_ISREG(st.st_mode))
		return NULL;
	return realpath(link, NULL);
}

int
is_wallpaper_name(const char *name)
{
	static const char *const ext[] = { ".jpg", ".jpeg", ".png" };
	size_t i;

	for (i = 0; i < LEN(ext); i++)
		if (has_suffix(name, ext[i]))
			return 1;
	return 0;
}

char **
wallpaper_list(const char *dir)
{
	struct strv out = { 0 };
	DIR *d = opendir(dir);
	struct dirent *e;
	struct stat st;
	char *full;

	if (!d)
		return strv_finish(&out);
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.' || !is_wallpaper_name(e->d_name))
			continue;
		full = path_join(dir, e->d_name);
		if (stat(full, &st) == 0 && S_ISREG(st.st_mode))
			strv_push(&out, full);
		else
			free(full);
	}
	closedir(d);
	if (out.n > 1)
		qsort(out.v, out.n, sizeof(*out.v), cmp_version);
	return strv_finish(&out);
}
