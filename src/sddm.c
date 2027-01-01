/*
 * sddm — see sddm.h.
 */
#include "sddm.h"

#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "conffile.h"

static char *
join(const char *a, const char *b)
{
	size_t la = strlen(a), lb = strlen(b);
	char *p = conffile_xmalloc(la + lb + 2);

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

/* --- INI files ----------------------------------------------------------------- */

char *
sddm_ini_get(const char *text, const char *section, const char *key)
{
	const char *p = text, *line, *eol, *end, *eq;
	size_t slen = strlen(section), klen = strlen(key);
	int in = 0;
	char *val = NULL;

	if (!text)
		return NULL;
	for (; *p; p = *eol ? eol + 1 : eol) {
		eol = strchr(p, '\n');
		if (!eol)
			eol = p + strlen(p);
		line = skip_space(p, eol);
		end = trim_end(line, eol);
		if (line == end || *line == '#' || *line == ';')
			continue;
		if (*line == '[') {
			in = end[-1] == ']' && (size_t)(end - line) == slen + 2 &&
			     !strncmp(line + 1, section, slen);
			continue;
		}
		if (!in || !(eq = memchr(line, '=', (size_t)(end - line))))
			continue;
		if ((size_t)(trim_end(line, eq) - line) != klen || strncmp(line, key, klen))
			continue;
		free(val);
		line = skip_space(eq + 1, end);
		val = conffile_xstrndup(line, (size_t)(end - line));
	}
	return val;
}

static int
str_cmp(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* the *.conf files of dir, sorted by name, NULL terminated; NULL when dir can't be read */
static char **
conf_files(const char *dir)
{
	DIR *d = dir ? opendir(dir) : NULL;
	struct dirent *e;
	char **v = NULL;
	size_t n = 0, cap = 0, len;

	if (!d)
		return NULL;
	while ((e = readdir(d))) {
		len = strlen(e->d_name);
		if (e->d_name[0] == '.' || len < 6 || strcmp(e->d_name + len - 5, ".conf"))
			continue;
		if (n + 2 > cap) {
			cap = cap ? cap * 2 : 8;
			v = realloc(v, cap * sizeof *v);
			if (!v)
				abort();
		}
		v[n++] = join(dir, e->d_name);
	}
	closedir(d);
	if (!v)
		return NULL;
	qsort(v, n, sizeof *v, str_cmp);
	v[n] = NULL;
	return v;
}

/* reads key from path and, when it is set there, makes it the value so far */
static void
take_from(const char *path, const char *section, const char *key, char **val, char **source)
{
	char *text, *v;

	if (!path || !is_file(path) || !(text = conffile_read(path)))
		return;
	v = sddm_ini_get(text, section, key);
	free(text);
	if (!v)
		return;
	free(*val);
	*val = v;
	if (source) {
		free(*source);
		*source = conffile_xstrdup(path);
	}
}

char *
sddm_config_get(const char *sys_dir, const char *conf_dir, const char *conf,
		const char *section, const char *key, char **source)
{
	const char *dirs[2] = { sys_dir, conf_dir };
	char *val = NULL, **files;
	size_t i, j;

	if (source)
		*source = NULL;
	for (i = 0; i < 2; i++) {
		if (!(files = conf_files(dirs[i])))
			continue;
		for (j = 0; files[j]; j++) {
			take_from(files[j], section, key, &val, source);
			free(files[j]);
		}
		free(files);
	}
	take_from(conf, section, key, &val, source);
	return val;
}

/* --- themes ------------------------------------------------------------------------ */

int
sddm_id_ok(const char *id)
{
	const char *p;

	if (!id || strlen(id) > 128 || *id == '.' || *id == '-')
		return 0;
	for (p = id; *p; p++)
		if (!isalnum((unsigned char)*p) && !strchr("._+-", *p))
			return 0;
	return 1;
}

/* the file rel names inside the theme folder tdir, when it is a plain relative name there */
static char *
theme_file(const char *tdir, const char *rel)
{
	char *path;

	if (!rel || !*rel || *rel == '/' || strstr(rel, ".."))
		return NULL;
	path = join(tdir, rel);
	if (is_file(path))
		return path;
	free(path);
	return NULL;
}

static void
theme_free(struct sddm_theme *t)
{
	free(t->id);
	free(t->name);
	free(t->description);
	free(t->dir);
	free(t->preview);
	free(t->background);
}

static int
load_theme(struct sddm_theme *t, const char *dir, const char *sys_dir, const char *id)
{
	char *tdir = join(dir, id), *meta = join(tdir, "metadata.desktop"), *text, *cfg_name;
	char *cfg, *cfg_text, *v;

	memset(t, 0, sizeof *t);
	text = is_file(meta) ? conffile_read(meta) : NULL;
	free(meta);
	if (!text) {
		free(tdir);
		return -1;
	}
	t->id = conffile_xstrdup(id);
	t->name = sddm_ini_get(text, "SddmGreeterTheme", "Name");
	if (!t->name || !*t->name) {
		free(t->name);
		t->name = conffile_xstrdup(id);
	}
	t->description = sddm_ini_get(text, "SddmGreeterTheme", "Description");
	if (t->description && !*t->description) {
		free(t->description);
		t->description = NULL;
	}
	t->dir = join(sys_dir, id);
	v = sddm_ini_get(text, "SddmGreeterTheme", "QtVersion");
	t->qt6 = v && !strcmp(v, "6");
	free(v);
	v = sddm_ini_get(text, "SddmGreeterTheme", "Screenshot");
	t->preview = theme_file(tdir, v);
	free(v);

	/* the theme's own settings: ConfigFile=, theme.conf when it names none */
	cfg_name = sddm_ini_get(text, "SddmGreeterTheme", "ConfigFile");
	cfg = theme_file(tdir, cfg_name && *cfg_name ? cfg_name : "theme.conf");
	if (cfg && (cfg_text = conffile_read(cfg))) {
		v = sddm_ini_get(cfg_text, "General", "background");
		t->background = theme_file(tdir, v);
		free(v);
		free(cfg_text);
	}
	free(cfg);
	free(cfg_name);
	free(text);
	free(tdir);
	return 0;
}

static int
theme_cmp(const void *a, const void *b)
{
	const struct sddm_theme *ta = a, *tb = b;
	int c = strcasecmp(ta->name, tb->name);

	return c ? c : strcmp(ta->id, tb->id);
}

int
sddm_themes_find(const struct sddm_themes *t, const char *id)
{
	size_t i;

	for (i = 0; id && i < t->n; i++)
		if (!strcmp(t->v[i].id, id))
			return (int)i;
	return -1;
}

void
sddm_themes_add(struct sddm_themes *t, const char *dir, const char *sys_dir)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	size_t cap = t->n;

	if (!d)
		return;
	while ((e = readdir(d))) {
		struct sddm_theme th;

		if (!*e->d_name || !sddm_id_ok(e->d_name) || sddm_themes_find(t, e->d_name) >= 0)
			continue;
		if (load_theme(&th, dir, sys_dir, e->d_name) < 0)
			continue;
		if (t->n >= cap) {
			cap = cap < 8 ? 8 : cap * 2;
			t->v = realloc(t->v, cap * sizeof *t->v);
			if (!t->v)
				abort();
		}
		t->v[t->n++] = th;
	}
	closedir(d);
	if (t->n)
		qsort(t->v, t->n, sizeof *t->v, theme_cmp);
}

void
sddm_themes_free(struct sddm_themes *t)
{
	size_t i;

	for (i = 0; i < t->n; i++)
		theme_free(&t->v[i]);
	free(t->v);
	t->v = NULL;
	t->n = 0;
}

/* --- display manager ------------------------------------------------------------- */

int
sddm_is_display_manager(const char *link, char **other)
{
	char buf[PATH_MAX];
	ssize_t n;
	const char *base;

	if (other)
		*other = NULL;
	if (!link || (n = readlink(link, buf, sizeof buf - 1)) < 0)
		return -1;
	buf[n] = '\0';
	base = strrchr(buf, '/');
	base = base ? base + 1 : buf;
	if (!strcmp(base, "sddm.service"))
		return 1;
	if (other)
		*other = conffile_xstrdup(base);
	return 0;
}

/* --- root script ------------------------------------------------------------------ */

const char *
sddm_apply_script(void)
{
	/* The id was checked with sddm_id_ok and is checked again here, so it needs no
	 * escaping for awk. The file is read whole first, so Current= can go right under the
	 * [Theme] header when the section has none. */
	return "id=$1\n"
	       "f=${2:-" SDDM_CONF "}\n"
	       "case $id in\n"
	       "*[!A-Za-z0-9._+-]* | .* | -*) echo \"Not a theme name: $id\"; exit 1 ;;\n"
	       "esac\n"
	       "src=/dev/null\n"
	       "[ -f \"$f\" ] && src=$f\n"
	       "tmp=$(mktemp \"$f.XXXXXX\") || exit 1\n"
	       "awk -v id=\"$id\" '\n"
	       "{ line[NR] = $0 }\n"
	       "END {\n"
	       "	ts = 0; cur = 0\n"
	       "	for (i = 1; i <= NR; i++) {\n"
	       "		if (line[i] ~ /^[ \\t]*\\[.*\\][ \\t\\r]*$/) {\n"
	       "			if (ts)\n"
	       "				break\n"
	       "			if (line[i] ~ /^[ \\t]*\\[Theme\\][ \\t\\r]*$/)\n"
	       "				ts = i\n"
	       "			continue\n"
	       "		}\n"
	       "		if (ts && line[i] ~ /^[ \\t]*Current[ \\t]*=/) {\n"
	       "			cur = i\n"
	       "			break\n"
	       "		}\n"
	       "	}\n"
	       "	for (i = 1; i <= NR; i++) {\n"
	       "		if (i == cur) {\n"
	       "			print \"Current=\" id\n"
	       "			continue\n"
	       "		}\n"
	       "		print line[i]\n"
	       "		if (i == ts && !cur)\n"
	       "			print \"Current=\" id\n"
	       "	}\n"
	       "	if (!ts) {\n"
	       "		if (NR && line[NR] != \"\")\n"
	       "			print \"\"\n"
	       "		print \"[Theme]\"\n"
	       "		print \"Current=\" id\n"
	       "	}\n"
	       "}' \"$src\" >\"$tmp\" || { rm -f \"$tmp\"; exit 1; }\n"
	       "[ \"$src\" = \"$f\" ] && cp -p \"$f\" \"$f.bak\"\n"
	       "chmod 644 \"$tmp\" && mv -f \"$tmp\" \"$f\" || { rm -f \"$tmp\"; exit 1; }\n"
	       "echo \"Current=$id in $f\"\n";
}
