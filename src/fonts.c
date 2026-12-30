/*
 * fonts — see fonts.h.
 */
#include "fonts.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "conffile.h"

#define FONTCONF_NAME "fontconfig/conf.d/50-physettings-fonts.conf"

static const char *const generics[FONT_NROLES] = { "sans-serif", "serif", "monospace", "emoji" };

const char *
font_role_generic(enum font_role r)
{
	return r < FONT_NROLES ? generics[r] : NULL;
}

static char *
config_file(const char *rel)
{
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	struct conffile_buf b = { 0 };

	if (xdg && *xdg)
		conffile_buf_printf(&b, "%s/%s", xdg, rel);
	else if (home && *home)
		conffile_buf_printf(&b, "%s/.config/%s", home, rel);
	else
		return NULL;
	return conffile_buf_take(&b);
}

char *
fontconf_default_path(void)
{
	return config_file(FONTCONF_NAME);
}

/* --- XML text ------------------------------------------------------------ */

static void
add_escaped(struct conffile_buf *b, const char *s)
{
	for (; *s; s++) {
		switch (*s) {
		case '&': conffile_buf_add(b, "&amp;", 5); break;
		case '<': conffile_buf_add(b, "&lt;", 4); break;
		case '>': conffile_buf_add(b, "&gt;", 4); break;
		case '"': conffile_buf_add(b, "&quot;", 6); break;
		case '\'': conffile_buf_add(b, "&apos;", 6); break;
		default: conffile_buf_add(b, s, 1); break;
		}
	}
}

static char *
unescape(const char *s, size_t n)
{
	static const struct {
		const char *ent;
		char c;
	} ents[] = { { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' },
		     { "&quot;", '"' }, { "&apos;", '\'' } };
	struct conffile_buf b = { 0 };
	size_t i = 0, k;

	while (i < n) {
		for (k = 0; k < sizeof ents / sizeof ents[0]; k++) {
			size_t l = strlen(ents[k].ent);

			if (i + l <= n && !strncmp(s + i, ents[k].ent, l)) {
				conffile_buf_add(&b, &ents[k].c, 1);
				i += l;
				break;
			}
		}
		if (k == sizeof ents / sizeof ents[0])
			conffile_buf_add(&b, s + i++, 1);
	}
	return conffile_buf_take(&b);
}

/* the text of the first <family>...</family> in [s, end), malloc'd and trimmed, or NULL */
static char *
first_family(const char *s, const char *end, const char **after)
{
	const char *open = strstr(s, "<family>"), *a, *z;
	char *raw, *t, *out;

	if (!open || open >= end)
		return NULL;
	a = open + strlen("<family>");
	z = strstr(a, "</family>");
	if (!z || z > end)
		return NULL;
	if (after)
		*after = z + strlen("</family>");
	raw = unescape(a, (size_t)(z - a));
	t = conffile_trim(raw);
	out = *t ? conffile_xstrdup(t) : NULL;
	free(raw);
	return out;
}

void
fontconf_parse(struct fontconf *c, const char *text)
{
	const char *p = text;

	memset(c, 0, sizeof *c);
	while (p && (p = strstr(p, "<alias")) != NULL) {
		const char *end = strstr(p, "</alias>"), *after = NULL, *prefer;
		char *generic, *family;
		int r;

		if (!end)
			break;
		generic = first_family(p, end, &after);
		prefer = after ? strstr(after, "<prefer>") : NULL;
		family = prefer && prefer < end ? first_family(prefer, end, NULL) : NULL;
		for (r = 0; generic && family && r < FONT_NROLES; r++) {
			if (!strcasecmp(generic, generics[r])) {
				free(c->family[r]);
				c->family[r] = family;
				family = NULL;
				break;
			}
		}
		free(generic);
		free(family);
		p = end + strlen("</alias>");
	}
}

int
fontconf_load(struct fontconf *c, const char *path)
{
	char *text = conffile_read(path);

	if (!text) {
		memset(c, 0, sizeof *c);
		return errno == ENOENT ? 0 : -1;
	}
	fontconf_parse(c, text);
	free(text);
	return 0;
}

char *
fontconf_render(const struct fontconf *c)
{
	struct conffile_buf b = { 0 };
	int r, any = 0;

	for (r = 0; r < FONT_NROLES; r++)
		any |= c->family[r] != NULL;
	if (!any)
		return NULL;
	conffile_buf_printf(&b,
		"<?xml version=\"1.0\"?>\n"
		"<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n"
		"<!--\n"
		"  Default fonts chosen on the Fonts page of physettings-gtk. physettings rewrites\n"
		"  this whole file when you apply there, so changes made here by hand are lost.\n"
		"  Strong bindings put each font first for its generic family, ahead of\n"
		"  /etc/fonts/local.conf and the system lists.\n"
		"-->\n"
		"<fontconfig>\n");
	for (r = 0; r < FONT_NROLES; r++) {
		if (!c->family[r])
			continue;
		conffile_buf_printf(&b, "  <alias binding=\"strong\">\n    <family>%s</family>\n"
					"    <prefer>\n      <family>",
				    generics[r]);
		add_escaped(&b, c->family[r]);
		conffile_buf_printf(&b, "</family>\n    </prefer>\n  </alias>\n");
	}
	conffile_buf_printf(&b, "</fontconfig>\n");
	return conffile_buf_take(&b);
}

int
fontconf_save(const struct fontconf *c, const char *path)
{
	char *text = fontconf_render(c);
	int rc;

	if (!text)
		return unlink(path) == 0 || errno == ENOENT ? 0 : -1;
	rc = conffile_save(path, text, NULL, 0644);
	free(text);
	return rc;
}

void
fontconf_set(struct fontconf *c, enum font_role r, const char *family)
{
	if (r >= FONT_NROLES)
		return;
	free(c->family[r]);
	c->family[r] = family && *family ? conffile_xstrdup(family) : NULL;
}

static int
same(const char *a, const char *b)
{
	return (!a && !b) || (a && b && !strcmp(a, b));
}

int
fontconf_equal(const struct fontconf *a, const struct fontconf *b)
{
	int r;

	for (r = 0; r < FONT_NROLES; r++)
		if (!same(a->family[r], b->family[r]))
			return 0;
	return 1;
}

void
fontconf_copy(struct fontconf *dst, const struct fontconf *src)
{
	int r;

	for (r = 0; r < FONT_NROLES; r++)
		dst->family[r] = src->family[r] ? conffile_xstrdup(src->family[r]) : NULL;
}

void
fontconf_free(struct fontconf *c)
{
	int r;

	for (r = 0; r < FONT_NROLES; r++) {
		free(c->family[r]);
		c->family[r] = NULL;
	}
}

/* --- GTK settings.ini and other key files ------------------------------------------------------- */

char *
gtkini_path(const char *gtkdir)
{
	struct conffile_buf b = { 0 };
	char *rel, *full;

	conffile_buf_printf(&b, "%s/settings.ini", gtkdir);
	rel = conffile_buf_take(&b);
	full = config_file(rel);
	free(rel);
	return full;
}

/* a line is "[Group]" (whitespace around allowed): returns 1 and the name in [*a, *z) */
static int
group_line(const char *s, const char *e, const char **a, const char **z)
{
	while (s < e && isspace((unsigned char)*s))
		s++;
	while (e > s && isspace((unsigned char)e[-1]))
		e--;
	if (e - s < 2 || *s != '[' || e[-1] != ']')
		return 0;
	*a = s + 1;
	*z = e - 1;
	return 1;
}

/* a "key = value" line for key: returns 1 and the value, trimmed, in [*a, *z) */
static int
key_line(const char *s, const char *e, const char *key, const char **a, const char **z)
{
	size_t kl = strlen(key);

	while (s < e && (*s == ' ' || *s == '\t'))
		s++;
	if ((size_t)(e - s) < kl || strncmp(s, key, kl))
		return 0;
	s += kl;
	while (s < e && (*s == ' ' || *s == '\t'))
		s++;
	if (s >= e || *s != '=')
		return 0;
	s++;
	while (s < e && isspace((unsigned char)*s))
		s++;
	while (e > s && isspace((unsigned char)e[-1]))
		e--;
	*a = s;
	*z = e;
	return 1;
}

static int
is_group(const char *a, const char *z, const char *group)
{
	size_t n = strlen(group);

	return (size_t)(z - a) == n && !strncmp(a, group, n);
}

char *
gtkini_get(const char *text, const char *key)
{
	return ini_get(text, "Settings", key);
}

char *
gtkini_set(const char *text, const char *key, const char *value)
{
	return ini_set(text, "Settings", key, value);
}

char *
ini_get(const char *text, const char *group, const char *key)
{
	size_t *starts, n, i;
	int in_settings = 0;
	char *found = NULL;

	if (!text)
		return NULL;
	n = conffile_lines(text, &starts);
	for (i = 0; i < n; i++) {
		const char *s = text + starts[i];
		const char *e = i + 1 < n ? text + starts[i + 1] : text + strlen(text);
		const char *a, *z;

		if (group_line(s, e, &a, &z)) {
			in_settings = is_group(a, z, group);
			continue;
		}
		if (in_settings && key_line(s, e, key, &a, &z)) {
			/* GKeyFile keeps the last one */
			free(found);
			found = conffile_xstrndup(a, (size_t)(z - a));
		}
	}
	free(starts);
	return found;
}

static int
blank_line(const char *s, const char *e)
{
	for (; s < e; s++)
		if (!isspace((unsigned char)*s))
			return 0;
	return 1;
}

char *
ini_set(const char *text, const char *group, const char *key, const char *value)
{
	struct conffile_buf b = { 0 };
	size_t *starts = NULL, n, i, tlen, last_key = (size_t)-1, insert = (size_t)-1;
	size_t group_start = 0, group_end = 0;
	int in_settings = 0, have_group = 0;

	if (!text)
		text = "";
	tlen = strlen(text);
	n = conffile_lines(text, &starts);
#define LINE_END(i) ((i) + 1 < n ? starts[(i) + 1] : tlen)
	for (i = 0; i < n; i++) {
		const char *s = text + starts[i], *e = text + LINE_END(i), *a, *z;

		if (group_line(s, e, &a, &z)) {
			if (in_settings)
				group_end = i;
			in_settings = is_group(a, z, group);
			if (in_settings && !have_group) {
				have_group = 1;
				group_start = i;
			}
			continue;
		}
		if (in_settings && key_line(s, e, key, &a, &z))
			last_key = i;
	}
	if (in_settings)
		group_end = n;
	if (last_key == (size_t)-1 && have_group) {
		/* a new key goes at the end of its group, above the blank lines that close it */
		insert = group_end;
		while (insert > group_start + 1 &&
		       blank_line(text + starts[insert - 1], text + LINE_END(insert - 1)))
			insert--;
	}

	for (i = 0; i <= n; i++) {
		if (i == insert) {
			if (b.len && b.s[b.len - 1] != '\n')
				conffile_buf_add(&b, "\n", 1);
			conffile_buf_printf(&b, "%s=%s\n", key, value);
		}
		if (i == n)
			break;
		if (i == last_key) {
			conffile_buf_printf(&b, "%s=%s\n", key, value);
			continue;
		}
		conffile_buf_add(&b, text + starts[i], LINE_END(i) - starts[i]);
	}
#undef LINE_END
	if (!have_group) {
		if (b.len && b.s[b.len - 1] != '\n')
			conffile_buf_add(&b, "\n", 1);
		if (b.len)
			conffile_buf_add(&b, "\n", 1);
		conffile_buf_printf(&b, "[%s]\n%s=%s\n", group, key, value);
	}
	free(starts);
	return conffile_buf_take(&b);
}

/* --- Pango font descriptions --------------------------------------------------- */

void
fontdesc_split(const char *desc, char **family, double *size)
{
	char *s = conffile_xstrdup(desc ? desc : ""), *t, *last, *endp;
	double v;

	*size = 0;
	t = conffile_trim(s);
	last = strrchr(t, ' ');
	last = last ? last + 1 : t;
	v = strtod(last, &endp);
	if (endp != last && (*endp == '\0' || !strcmp(endp, "px")) && v > 0) {
		*size = v;
		*last = '\0';
	}
	t = conffile_trim(t);
	/* "Family, 10": the comma ends the family list */
	{
		size_t l = strlen(t);

		while (l && (t[l - 1] == ',' || t[l - 1] == ' '))
			t[--l] = '\0';
	}
	*family = conffile_xstrdup(t);
	free(s);
}

char *
fontdesc_format(const char *family, double size)
{
	struct conffile_buf b = { 0 };
	char num[32];

	snprintf(num, sizeof num, "%g", size);
	/* %g follows the locale; GTK reads a C-locale number */
	for (char *p = num; *p; p++)
		if (*p == ',')
			*p = '.';
	conffile_buf_printf(&b, "%s, %s", family, num);
	return conffile_buf_take(&b);
}

int
fontdesc_is_generic_sans(const char *family)
{
	return family && (!strcasecmp(family, "Sans") || !strcasecmp(family, "sans-serif") ||
			  !strcasecmp(family, "Sans Serif"));
}
