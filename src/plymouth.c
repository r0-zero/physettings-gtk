/*
 * plymouth — see plymouth.h.
 */
#include "plymouth.h"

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

char *
ply_read_file(const char *path)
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

/* --- ini files --------------------------------------------------------------- */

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

char *
ply_ini_get(const char *text, const char *section, const char *key)
{
	const char *p = text, *line, *eol, *q, *ke;
	size_t slen = strlen(section), klen = strlen(key);
	int in_section = 0;
	char *val = NULL;

	if (!text)
		return NULL;
	for (; *p; p = *eol ? eol + 1 : eol) {
		eol = strchr(p, '\n');
		if (!eol)
			eol = p + strlen(p);
		line = skip_space(p, eol);
		if (line == eol || *line == '#' || *line == ';')
			continue;
		if (*line == '[') {
			q = trim_end(line, eol);
			in_section = q - line == (long)slen + 2 && q[-1] == ']' &&
				     !strncmp(line + 1, section, slen);
			continue;
		}
		if (!in_section)
			continue;
		q = memchr(line, '=', (size_t)(eol - line));
		if (!q)
			continue;
		ke = trim_end(line, q);
		if ((size_t)(ke - line) != klen || strncmp(line, key, klen))
			continue;
		q = skip_space(q + 1, eol);
		free(val);
		val = xstrndup(q, (size_t)(trim_end(q, eol) - q));
	}
	return val;
}

/* --- themes ------------------------------------------------------------------ */

int
ply_id_ok(const char *id)
{
	const char *p;

	if (!id || !*id || *id == '.' || *id == '-' || strlen(id) > 128)
		return 0;
	for (p = id; *p; p++)
		if (!isalnum((unsigned char)*p) && !strchr("._+-", *p))
			return 0;
	return 1;
}

static int
is_file(const char *path)
{
	struct stat st;

	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* the first of names (without extension) that exists as a .png in dir, malloc'd, or NULL */
static char *
first_png(const char *dir, const char *const *names)
{
	char buf[4096];

	for (; *names; names++) {
		snprintf(buf, sizeof buf, "%s/%s.png", dir, *names);
		if (is_file(buf))
			return strdup(buf);
	}
	return NULL;
}

/*
 * picks the images that show what a theme looks like. A theme may ship a preview; otherwise
 * the background and the logo (or watermark) are looked for under their usual names, in the
 * theme folder and in its ImageDir.
 */
static void
find_images(struct ply_theme *t, const char *dir, const char *text)
{
	static const char *const previews[] = { "preview", "screenshot", NULL };
	static const char *const backgrounds[] = { "background", "bg", "wallpaper",
						   "background-tile", NULL };
	static const char *const logos[] = { "logo", "watermark", "header-image", "phyOS-logo",
					     NULL };
	char *imgdir = NULL;
	const char *dirs[2];
	size_t i;

	if (t->module)
		imgdir = ply_ini_get(text, t->module, "ImageDir");
	dirs[0] = dir;
	dirs[1] = imgdir && *imgdir && strcmp(imgdir, dir) ? imgdir : NULL;
	for (i = 0; i < 2 && dirs[i]; i++) {
		if (!t->preview)
			t->preview = first_png(dirs[i], previews);
		if (!t->background)
			t->background = first_png(dirs[i], backgrounds);
		if (!t->logo)
			t->logo = first_png(dirs[i], logos);
	}
	free(imgdir);
}

static int
load_theme(struct ply_theme *t, const char *themes_dir, const char *id)
{
	char *dir = join(themes_dir, id), *file, *text;
	size_t flen;

	memset(t, 0, sizeof *t);
	if (!dir)
		return -1;
	flen = strlen(dir) + strlen(id) * 2 + 16;
	file = malloc(flen);
	if (!file) {
		free(dir);
		return -1;
	}
	snprintf(file, flen, "%s/%s.plymouth", dir, id);
	text = ply_read_file(file);
	free(file);
	if (!text) {
		free(dir);
		return -1;
	}
	t->id = strdup(id);
	t->name = ply_ini_get(text, "Plymouth Theme", "Name");
	if (!t->name || !*t->name) {
		free(t->name);
		t->name = strdup(id);
	}
	t->description = ply_ini_get(text, "Plymouth Theme", "Description");
	if (t->description && !*t->description) {
		free(t->description);
		t->description = NULL;
	}
	t->module = ply_ini_get(text, "Plymouth Theme", "ModuleName");
	find_images(t, dir, text);
	free(text);
	free(dir);
	return 0;
}

static void
theme_free(struct ply_theme *t)
{
	free(t->id);
	free(t->name);
	free(t->description);
	free(t->module);
	free(t->preview);
	free(t->background);
	free(t->logo);
}

static int
theme_cmp(const void *a, const void *b)
{
	return strcmp(((const struct ply_theme *)a)->id, ((const struct ply_theme *)b)->id);
}

void
ply_themes_load(struct ply_themes *t, const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	size_t cap = 0;

	t->v = NULL;
	t->n = 0;
	if (!d)
		return;
	while ((e = readdir(d))) {
		struct ply_theme th;

		if (!ply_id_ok(e->d_name))
			continue;
		if (load_theme(&th, dir, e->d_name) < 0)
			continue;
		if (t->n == cap) {
			struct ply_theme *nv = realloc(t->v, (cap ? cap * 2 : 8) * sizeof *nv);

			if (!nv) {
				theme_free(&th);
				break;
			}
			t->v = nv;
			cap = cap ? cap * 2 : 8;
		}
		t->v[t->n++] = th;
	}
	closedir(d);
	if (t->n)
		qsort(t->v, t->n, sizeof *t->v, theme_cmp);
}

void
ply_themes_free(struct ply_themes *t)
{
	size_t i;

	for (i = 0; i < t->n; i++)
		theme_free(&t->v[i]);
	free(t->v);
	t->v = NULL;
	t->n = 0;
}

int
ply_themes_find(const struct ply_themes *t, const char *id)
{
	size_t i;

	for (i = 0; id && i < t->n; i++)
		if (!strcmp(t->v[i].id, id))
			return (int)i;
	return -1;
}

static char *
theme_in(const char *path)
{
	char *text, *v;

	if (!path || !(text = ply_read_file(path)))
		return NULL;
	v = ply_ini_get(text, "Daemon", "Theme");
	free(text);
	if (v && !*v) {
		free(v);
		v = NULL;
	}
	return v;
}

char *
ply_current_theme(const char *conf, const char *defaults)
{
	char *v = theme_in(conf);

	return v ? v : theme_in(defaults);
}

/* --- boot setup -------------------------------------------------------------- */

static int
word_is_hook(const char *w, size_t n)
{
	return (n == 8 && !strncmp(w, "plymouth", 8)) ||
	       (n == 11 && !strncmp(w, "sd-plymouth", 11));
}

/*
 * reads the HOOKS assignments of one mkinitcpio file into *state: -1 not set yet, 0 set
 * without plymouth, 1 set with it. Both HOOKS=(a b) arrays, which may span lines, and the old
 * HOOKS="a b" strings are understood; HOOKS+=(...) adds to the hooks set so far.
 */
static void
scan_hooks(const char *text, int *state)
{
	const char *p = text;

	while (*p) {
		const char *line = p, *eol = strchr(p, '\n'), *q, *end;
		int append = 0, found = 0;
		char close;

		if (!eol)
			eol = p + strlen(p);
		p = *eol ? eol + 1 : eol;
		line = skip_space(line, eol);
		if (strncmp(line, "HOOKS", 5))
			continue;
		q = line + 5;
		if (*q == '+') {
			append = 1;
			q++;
		}
		if (*q != '=')
			continue;
		q++;
		if (*q == '(')
			close = ')';
		else if (*q == '"' || *q == '\'')
			close = *q;
		else
			continue;
		q++;
		end = strchr(q, close);
		if (!end)
			end = q + strlen(q);
		while (q < end) {
			const char *w;

			while (q < end && isspace((unsigned char)*q))
				q++;
			if (q < end && *q == '#' && close == ')') {
				/* a comment inside the array runs to the end of its line */
				while (q < end && *q != '\n')
					q++;
				continue;
			}
			w = q;
			while (q < end && !isspace((unsigned char)*q))
				q++;
			if (q > w) {
				size_t n = (size_t)(q - w);

				if ((*w == '"' || *w == '\'') && n >= 2 && w[n - 1] == *w) {
					w++;
					n -= 2;
				}
				if (word_is_hook(w, n))
					found = 1;
			}
		}
		if (append)
			*state = (*state == 1 || found) ? 1 : 0;
		else
			*state = found;
		p = *end ? end + 1 : end;
	}
}

static int
str_cmp(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

int
ply_hook_enabled(const char *conf, const char *conf_d)
{
	int state = -1;
	char *text = conf ? ply_read_file(conf) : NULL;
	DIR *d;

	if (text) {
		scan_hooks(text, &state);
		free(text);
	}
	if (conf_d && (d = opendir(conf_d))) {
		struct dirent *e;
		char **names = NULL;
		size_t n = 0, cap = 0, i;

		while ((e = readdir(d))) {
			size_t l = strlen(e->d_name);

			if (l < 6 || strcmp(e->d_name + l - 5, ".conf") || e->d_name[0] == '.')
				continue;
			if (n == cap) {
				char **nn = realloc(names, (cap ? cap * 2 : 8) * sizeof *nn);

				if (!nn)
					break;
				names = nn;
				cap = cap ? cap * 2 : 8;
			}
			names[n++] = strdup(e->d_name);
		}
		closedir(d);
		if (n)
			qsort(names, n, sizeof *names, str_cmp);
		for (i = 0; i < n; i++) {
			char *path = names[i] ? join(conf_d, names[i]) : NULL;

			if (path && (text = ply_read_file(path))) {
				scan_hooks(text, &state);
				free(text);
			}
			free(path);
			free(names[i]);
		}
		free(names);
	}
	return state;
}

int
ply_cmdline_has_splash(const char *cmdline)
{
	const char *p = cmdline;

	while (p && *p) {
		const char *w;

		while (*p && isspace((unsigned char)*p))
			p++;
		w = p;
		while (*p && !isspace((unsigned char)*p))
			p++;
		if ((p - w == 6 && !strncmp(w, "splash", 6)) ||
		    (p - w == 4 && !strncmp(w, "rhgb", 4)) ||
		    (p - w == 21 && !strncmp(w, "plymouth.force-splash", 21)))
			return 1;
	}
	return 0;
}

int
ply_rebuild_pending(const char *conf, const char *boot_dir)
{
	struct stat cst;
	DIR *d;
	struct dirent *e;
	int seen = 0, newer = 0;

	if (stat(conf, &cst) < 0 || !(d = opendir(boot_dir)))
		return -1;
	while ((e = readdir(d))) {
		size_t l = strlen(e->d_name);
		struct stat st;
		char *path;

		if (strncmp(e->d_name, "initramfs-", 10) || l < 14 ||
		    strcmp(e->d_name + l - 4, ".img"))
			continue;
		path = join(boot_dir, e->d_name);
		if (path && stat(path, &st) == 0) {
			seen = 1;
			if (st.st_mtim.tv_sec > cst.st_mtim.tv_sec ||
			    (st.st_mtim.tv_sec == cst.st_mtim.tv_sec &&
			     st.st_mtim.tv_nsec >= cst.st_mtim.tv_nsec))
				newer = 1;
		}
		free(path);
	}
	closedir(d);
	if (!seen)
		return -1;
	return !newer;
}

const char *
ply_apply_script(void)
{
	/* plymouth-set-default-theme only writes plymouthd.conf; mkinitcpio -P then copies the
	 * theme into every preset's image. Its -R would do the same through plymouth's own
	 * update-initrd script, which distributions patch differently. */
	return "plymouth-set-default-theme \"$1\" && mkinitcpio -P";
}
