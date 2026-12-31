/*
 * grub — see grub.h.
 */
#include "grub.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static char *
xstrndup(const char *s, size_t n)
{
	char *d = malloc(n + 1);

	if (!d)
		return NULL;
	memcpy(d, s, n);
	d[n] = '\0';
	return d;
}

static char *
join(const char *a, const char *b)
{
	size_t la = strlen(a), lb = strlen(b);
	char *p = malloc(la + lb + 2);

	if (!p)
		return NULL;
	memcpy(p, a, la);
	p[la] = '/';
	memcpy(p + la + 1, b, lb + 1);
	return p;
}

static int
is_file(const char *path)
{
	struct stat st;

	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

char *
grub_read_file(const char *path)
{
	FILE *f = fopen(path, "r");
	char *buf = NULL;
	size_t len = 0, cap = 0, n;

	if (!f)
		return NULL;
	for (;;) {
		if (cap - len < 4096) {
			char *nb = realloc(buf, cap ? cap * 2 : 8192);

			if (!nb) {
				free(buf);
				fclose(f);
				errno = ENOMEM;
				return NULL;
			}
			buf = nb;
			cap = cap ? cap * 2 : 8192;
		}
		n = fread(buf + len, 1, cap - len - 1, f);
		len += n;
		if (n == 0)
			break;
	}
	if (ferror(f)) {
		free(buf);
		fclose(f);
		errno = EIO;
		return NULL;
	}
	fclose(f);
	buf[len] = '\0';
	return buf;
}

static const char *
skip_space(const char *p, const char *end)
{
	while (p < end && (*p == ' ' || *p == '\t'))
		p++;
	return p;
}

static const char *
trim_end(const char *start, const char *end)
{
	while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
		end--;
	return end;
}

/* a value that starts at p: the text inside matching quotes, or up to a space or a comment */
static char *
read_value(const char *p, const char *eol)
{
	const char *e;

	if (p < eol && (*p == '"' || *p == '\'')) {
		e = memchr(p + 1, *p, (size_t)(eol - p - 1));
		if (!e)
			e = trim_end(p + 1, eol);
		return xstrndup(p + 1, (size_t)(e - p - 1));
	}
	for (e = p; e < eol && *e != ' ' && *e != '\t' && *e != '#' && *e != '\r'; e++)
		;
	return xstrndup(p, (size_t)(e - p));
}

/* --- /etc/default/grub -------------------------------------------------------- */

char *
grub_defaults_get(const char *text, const char *key)
{
	const char *p = text, *line, *eol;
	size_t klen = strlen(key);
	char *val = NULL;

	if (!text)
		return NULL;
	for (; *p; p = *eol ? eol + 1 : eol) {
		eol = strchr(p, '\n');
		if (!eol)
			eol = p + strlen(p);
		line = skip_space(p, eol);
		if (line == eol || *line == '#')
			continue;
		if (eol - line > 7 && !strncmp(line, "export", 6) &&
		    isblank((unsigned char)line[6]))
			line = skip_space(line + 7, eol);
		if ((size_t)(eol - line) <= klen || strncmp(line, key, klen) || line[klen] != '=')
			continue;
		free(val);
		val = read_value(line + klen + 1, eol);
	}
	return val;
}

char *
grub_current_theme(const char *defaults)
{
	char *text, *v;

	if (!defaults || !(text = grub_read_file(defaults)))
		return NULL;
	v = grub_defaults_get(text, "GRUB_THEME");
	free(text);
	if (v && !*v) {
		free(v);
		v = NULL;
	}
	return v;
}

/* 1 when the space or comma separated list holds word */
static int
has_word(const char *list, const char *word)
{
	size_t wl = strlen(word);
	const char *p = list;

	while (p && *p) {
		const char *w;

		while (*p == ' ' || *p == '\t' || *p == ',')
			p++;
		w = p;
		while (*p && *p != ' ' && *p != '\t' && *p != ',')
			p++;
		if ((size_t)(p - w) == wl && !strncmp(w, word, wl))
			return 1;
	}
	return 0;
}

const char *
grub_theme_blocker(const char *text)
{
	char *out = grub_defaults_get(text, "GRUB_TERMINAL_OUTPUT");
	char *style = grub_defaults_get(text, "GRUB_TIMEOUT_STYLE");
	char *timeout = grub_defaults_get(text, "GRUB_TIMEOUT");
	const char *why = NULL;

	if (!out)
		out = grub_defaults_get(text, "GRUB_TERMINAL");
	if (out && has_word(out, "console") && !has_word(out, "gfxterm"))
		why = "GRUB_TERMINAL_OUTPUT is console, so GRUB draws its plain text menu and "
		      "no theme. Set it to gfxterm or remove the line in /etc/default/grub";
	else if (style && (!strcmp(style, "hidden") || !strcmp(style, "countdown")))
		why = "GRUB_TIMEOUT_STYLE hides the menu, so the theme shows only while you "
		      "hold Shift or press Esc at boot";
	else if (timeout && !strcmp(timeout, "0"))
		why = "GRUB_TIMEOUT is 0, so GRUB boots right away and the menu never shows";
	free(out);
	free(style);
	free(timeout);
	return why;
}

int
grub_mkconfig_pending(const char *defaults, const char *cfg)
{
	struct stat ds, cs;

	if (stat(defaults, &ds) < 0 || stat(cfg, &cs) < 0)
		return -1;
	if (ds.st_mtim.tv_sec != cs.st_mtim.tv_sec)
		return ds.st_mtim.tv_sec > cs.st_mtim.tv_sec;
	return ds.st_mtim.tv_nsec > cs.st_mtim.tv_nsec;
}

/* --- themes ---------------------------------------------------------------------- */

char *
grub_theme_get(const char *text, const char *key)
{
	const char *p = text, *line, *eol, *q, *ke;
	size_t klen = strlen(key);
	int depth = 0;
	char *val = NULL;

	if (!text)
		return NULL;
	for (; *p; p = *eol ? eol + 1 : eol) {
		eol = strchr(p, '\n');
		if (!eol)
			eol = p + strlen(p);
		line = skip_space(p, eol);
		if (line == eol || *line == '#')
			continue;
		/* components ("+ boot_menu { ... }") have keys of their own */
		for (q = line; q < eol; q++) {
			if (*q == '{')
				depth++;
			else if (*q == '}' && depth > 0)
				depth--;
		}
		if (depth || *line == '+' || *line == '}')
			continue;
		q = memchr(line, ':', (size_t)(eol - line));
		if (!q)
			continue;
		ke = trim_end(line, q);
		if ((size_t)(ke - line) != klen || strncmp(line, key, klen))
			continue;
		free(val);
		val = read_value(skip_space(q + 1, eol), eol);
	}
	return val;
}

/* folder names the themes dir may hold: what plymouth also takes, nothing hidden */
static int
id_ok(const char *id)
{
	const char *p;

	if (!id || !*id || *id == '.' || *id == '-' || strlen(id) > 128)
		return 0;
	for (p = id; *p; p++)
		if (!isalnum((unsigned char)*p) && !strchr("._+-", *p))
			return 0;
	return 1;
}

int
grub_path_ok(const char *path)
{
	static const char tail[] = "/theme.txt";
	size_t len, tl = sizeof tail - 1;
	const char *p;

	if (!path || *path != '/' || strstr(path, "..") || (len = strlen(path)) <= tl ||
	    len > 1024 || strcmp(path + len - tl, tail))
		return 0;
	for (p = path; *p; p++)
		if (!isalnum((unsigned char)*p) && !strchr("/._+-", *p))
			return 0;
	return 1;
}

/* the first of names that exists in dir, malloc'd, or NULL */
static char *
first_file(const char *dir, const char *const *names)
{
	char buf[4096];

	for (; *names; names++) {
		snprintf(buf, sizeof buf, "%s/%s", dir, *names);
		if (is_file(buf))
			return strdup(buf);
	}
	return NULL;
}

static int
load_theme(struct grub_theme *t, const char *dir, const char *sys_dir, const char *id)
{
	static const char *const previews[] = { "preview.png", "screenshot.png", "preview.jpg",
						NULL };
	char *tdir = join(dir, id), *file = NULL, *text = NULL, *img = NULL, *sys = NULL;

	memset(t, 0, sizeof *t);
	if (!tdir || !(file = join(tdir, "theme.txt")) || !(text = grub_read_file(file)) ||
	    !(sys = join(sys_dir, id))) {
		free(tdir);
		free(file);
		free(text);
		free(sys);
		return -1;
	}
	t->id = strdup(id);
	t->name = strdup(id);
	if (t->name)
		t->name[0] = (char)toupper((unsigned char)t->name[0]);
	t->path = join(sys, "theme.txt");
	t->preview = first_file(tdir, previews);
	img = grub_theme_get(text, "desktop-image");
	if (img && *img && *img != '/' && !strstr(img, "..")) {
		char *bg = join(tdir, img);

		if (bg && is_file(bg))
			t->background = bg;
		else
			free(bg);
	}
	free(img);
	free(text);
	free(file);
	free(tdir);
	free(sys);
	return t->id && t->name && t->path ? 0 : -1;
}

static void
theme_free(struct grub_theme *t)
{
	free(t->id);
	free(t->name);
	free(t->path);
	free(t->preview);
	free(t->background);
}

static int
theme_cmp(const void *a, const void *b)
{
	return strcmp(((const struct grub_theme *)a)->id, ((const struct grub_theme *)b)->id);
}

static int
has_id(const struct grub_themes *t, const char *id)
{
	size_t i;

	for (i = 0; i < t->n; i++)
		if (!strcmp(t->v[i].id, id))
			return 1;
	return 0;
}

void
grub_themes_add(struct grub_themes *t, const char *dir, const char *sys_dir)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	size_t cap = t->n;

	if (!d)
		return;
	while ((e = readdir(d))) {
		struct grub_theme th;

		if (!id_ok(e->d_name) || has_id(t, e->d_name))
			continue;
		if (load_theme(&th, dir, sys_dir, e->d_name) < 0) {
			theme_free(&th);
			continue;
		}
		if (t->n >= cap) {
			size_t nc = cap < 8 ? 8 : cap * 2;
			struct grub_theme *nv = realloc(t->v, nc * sizeof *nv);

			if (!nv) {
				theme_free(&th);
				break;
			}
			t->v = nv;
			cap = nc;
		}
		t->v[t->n++] = th;
	}
	closedir(d);
	if (t->n)
		qsort(t->v, t->n, sizeof *t->v, theme_cmp);
}

void
grub_themes_free(struct grub_themes *t)
{
	size_t i;

	for (i = 0; i < t->n; i++)
		theme_free(&t->v[i]);
	free(t->v);
	t->v = NULL;
	t->n = 0;
}

/* a and b are the same path when repeated slashes are read as one */
static int
same_path(const char *a, const char *b)
{
	while (*a && *b) {
		if (*a != *b)
			return 0;
		if (*a == '/') {
			while (*a == '/')
				a++;
			while (*b == '/')
				b++;
		} else {
			a++;
			b++;
		}
	}
	return !*a && !*b;
}

int
grub_themes_find(const struct grub_themes *t, const char *path)
{
	size_t i;

	for (i = 0; path && i < t->n; i++)
		if (same_path(t->v[i].path, path))
			return (int)i;
	return -1;
}

/* --- root scripts ------------------------------------------------------------------ */

const char *
grub_apply_script(void)
{
	/* Only uncommented GRUB_THEME lines change, so the comments in the file stay. The
	 * path was checked with grub_path_ok, so it needs no escaping inside the sed command.
	 * grub-mkconfig reads the /etc/grub.d scripts that phyOS-grub-conf already patched, so
	 * the quiet boot entries stay as they are. */
	return "f=" GRUB_DEFAULTS "\n"
	       "if [ -n \"$1\" ]; then\n"
	       "	[ -f \"$1\" ] || { echo \"$1 is not there\"; exit 1; }\n"
	       "	if grep -q '^[[:space:]]*GRUB_THEME=' \"$f\"; then\n"
	       "		sed -i \"s|^[[:space:]]*GRUB_THEME=.*|GRUB_THEME=\\\"$1\\\"|\" \\\n"
	       "			\"$f\"\n"
	       "	else\n"
	       "		printf 'GRUB_THEME=\"%s\"\\n' \"$1\" >>\"$f\"\n"
	       "	fi\n"
	       "else\n"
	       "	sed -i 's|^[[:space:]]*GRUB_THEME=|#GRUB_THEME=|' \"$f\"\n"
	       "fi || exit 1\n"
	       "grub-mkconfig -o " GRUB_CFG "\n";
}

const char *
grub_mkconfig_script(void)
{
	return "grub-mkconfig -o " GRUB_CFG;
}
