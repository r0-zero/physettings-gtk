/*
 * barfont — see barfont.h.
 */
#include "barfont.h"

#include <stdlib.h>
#include <string.h>

#include "conffile.h"
#include "fonts.h"

#define BEGIN "/* physettings: bar font (begin) */"
#define END "/* physettings: bar font (end) */"

char *
barfont_config_dir(void)
{
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	struct conffile_buf b = { 0 };

	if (xdg && *xdg)
		conffile_buf_printf(&b, "%s/phyos/pdwmbar", xdg);
	else if (home && *home)
		conffile_buf_printf(&b, "%s/.config/phyos/pdwmbar", home);
	else
		return NULL;
	return conffile_buf_take(&b);
}

char *
barfont_style_path(const char *dir, const char *conf_text)
{
	char *style = ini_get(conf_text, "bar", "style");
	struct conffile_buf b = { 0 };
	const char *home = getenv("HOME");

	if (style && *style) {
		if (!strncmp(style, "~/", 2) && home)
			conffile_buf_printf(&b, "%s/%s", home, style + 2);
		else
			conffile_buf_printf(&b, "%s", style);
	} else {
		conffile_buf_printf(&b, "%s/style.css", dir);
	}
	free(style);
	return conffile_buf_take(&b);
}

/* [*a, *z) is physettings' block, markers included, with the newline after it */
static int
find_block(const char *css, const char **a, const char **z)
{
	const char *s, *e;

	if (!css || !(s = strstr(css, BEGIN)) || !(e = strstr(s, END)))
		return 0;
	e += strlen(END);
	if (*e == '\n')
		e++;
	*a = s;
	*z = e;
	return 1;
}

/* the first quoted name, unescaped, or NULL when the list starts with a bare generic name */
static char *
first_family(const char *v, const char *end)
{
	struct conffile_buf b = { 0 };
	char q;

	while (v < end && (*v == ' ' || *v == '\t'))
		v++;
	if (v >= end || (*v != '"' && *v != '\''))
		return NULL;
	q = *v++;
	for (; v < end && *v != q; v++) {
		if (*v == '\\' && v + 1 < end)
			v++;
		conffile_buf_add(&b, v, 1);
	}
	if (v >= end || !b.len) {
		free(b.s);
		return NULL;
	}
	return conffile_buf_take(&b);
}

void
barfont_parse(struct barfont *f, const char *css)
{
	const char *a, *z, *p, *e;

	f->family = NULL;
	f->size = BARFONT_DEFAULT_SIZE;
	if (!find_block(css, &a, &z))
		return;
	if ((p = strstr(a, "font-family:")) && p < z) {
		e = strchr(p, ';');
		if (e && e < z)
			f->family = first_family(p + strlen("font-family:"), e);
	}
	if ((p = strstr(a, "font-size:")) && p < z) {
		int v = atoi(p + strlen("font-size:"));

		if (v > 0)
			f->size = v;
	}
}

static void
add_family(struct conffile_buf *b, const char *family)
{
	const char *s;

	if (!family) {
		conffile_buf_printf(b, "monospace, \"Symbols Nerd Font\"");
		return;
	}
	conffile_buf_add(b, "\"", 1);
	for (s = family; *s; s++) {
		/* a quote or backslash would end the CSS string */
		if (*s == '"' || *s == '\\')
			conffile_buf_add(b, "\\", 1);
		conffile_buf_add(b, s, 1);
	}
	conffile_buf_printf(b, "\", \"Symbols Nerd Font\", monospace");
}

char *
barfont_apply(const char *css, const struct barfont *f)
{
	struct conffile_buf b = { 0 };
	const char *a, *z;
	int have = find_block(css, &a, &z);
	int is_default = !f->family && f->size == BARFONT_DEFAULT_SIZE;

	if (!css)
		css = "";
	if (have) {
		conffile_buf_add(&b, css, (size_t)(a - css));
		/* the blank line put above the block when it was added goes with it */
		if (is_default && !*z && b.len >= 2 && !strcmp(b.s + b.len - 2, "\n\n"))
			b.s[--b.len] = '\0';
	} else
		conffile_buf_add(&b, css, strlen(css));
	if (!is_default) {
		if (!have && b.len && b.s[b.len - 1] != '\n')
			conffile_buf_add(&b, "\n", 1);
		if (!have && b.len)
			conffile_buf_add(&b, "\n", 1);
		conffile_buf_printf(&b, "%s\n/* written by physettings-gtk's Status bar page; edits "
					"inside this block are replaced */\nwindow.pdwmbar {\n"
					"\tfont-family: ",
				    BEGIN);
		add_family(&b, f->family);
		conffile_buf_printf(&b, ";\n\tfont-size: %dpx;\n}\n\n"
					"popover.pdwmbar-popover > contents {\n\tfont-family: ",
				    f->size);
		add_family(&b, f->family);
		conffile_buf_printf(&b, ";\n}\n%s\n", END);
	}
	if (have)
		conffile_buf_add(&b, z, strlen(z));
	return conffile_buf_take(&b);
}

int
barfont_height(const char *conf_text)
{
	char *v = ini_get(conf_text, "bar", "height");
	int h = v ? atoi(v) : 0;

	free(v);
	return h >= 16 && h <= 200 ? h : BARFONT_DEFAULT_HEIGHT;
}

int
barfont_min_height(int size)
{
	/* 14px text in a 36px island: keep that ratio, rounded up */
	return (size * BARFONT_DEFAULT_HEIGHT + BARFONT_DEFAULT_SIZE - 1) / BARFONT_DEFAULT_SIZE;
}

void
barfont_free(struct barfont *f)
{
	free(f->family);
	f->family = NULL;
}
