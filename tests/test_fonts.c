/* tests for src/fonts.c: the physettings fontconfig file, settings.ini edits, font descriptions */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "conffile.h"
#include "fonts.h"

static int failures;

#define CHECK(cond)                                                              \
	do {                                                                     \
		if (!(cond)) {                                                   \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__,   \
				__LINE__, #cond);                                \
			failures++;                                              \
		}                                                                \
	} while (0)

static int
str_eq(const char *a, const char *b)
{
	return a && b && !strcmp(a, b);
}

#define STREQ(a, b) str_eq((a), (b))

static void
test_render_parse(void)
{
	struct fontconf c = { 0 }, back;
	char *text;

	CHECK(fontconf_render(&c) == NULL);
	fontconf_set(&c, FONT_SANS, "Poppins");
	fontconf_set(&c, FONT_MONO, "JetBrainsMono Nerd Font");
	fontconf_set(&c, FONT_EMOJI, "A&B <\"Emoji\">");
	fontconf_set(&c, FONT_SERIF, "");
	CHECK(c.family[FONT_SERIF] == NULL);

	text = fontconf_render(&c);
	CHECK(text != NULL);
	CHECK(strstr(text, "<alias binding=\"strong\">") != NULL);
	CHECK(strstr(text, "<family>sans-serif</family>") != NULL);
	CHECK(strstr(text, "<family>serif</family>") == NULL);
	CHECK(strstr(text, "A&amp;B &lt;&quot;Emoji&quot;&gt;") != NULL);

	fontconf_parse(&back, text);
	CHECK(STREQ(back.family[FONT_SANS], "Poppins"));
	CHECK(back.family[FONT_SERIF] == NULL);
	CHECK(STREQ(back.family[FONT_MONO], "JetBrainsMono Nerd Font"));
	CHECK(STREQ(back.family[FONT_EMOJI], "A&B <\"Emoji\">"));
	CHECK(fontconf_equal(&c, &back));
	fontconf_set(&back, FONT_SANS, "Inter");
	CHECK(!fontconf_equal(&c, &back));
	free(text);
	fontconf_free(&c);
	fontconf_free(&back);
}

static void
test_parse_other(void)
{
	/* the layout of /etc/fonts/local.conf: weak aliases with several families, a match */
	static const char text[] =
		"<?xml version='1.0'?>\n<fontconfig>\n"
		"<match target=\"pattern\"><edit name=\"family\" mode=\"append_last\">"
		"<string>Material</string></edit></match>\n"
		"<alias>\n  <family> monospace </family>\n  <prefer>\n"
		"    <family>JetBrainsMono Nerd Font</family>\n    <family>DejaVu Sans Mono</family>\n"
		"  </prefer>\n</alias>\n"
		"<alias><family>Helvetica</family><prefer><family>Arial</family></prefer></alias>\n"
		"<alias><family>emoji</family><accept><family>Noto Color Emoji</family></accept>"
		"</alias>\n"
		"<alias><family>serif</family><prefer>\n";
	struct fontconf c;

	fontconf_parse(&c, text);
	CHECK(STREQ(c.family[FONT_MONO], "JetBrainsMono Nerd Font"));
	CHECK(c.family[FONT_SANS] == NULL);
	/* <accept> is not a preference */
	CHECK(c.family[FONT_EMOJI] == NULL);
	/* cut short */
	CHECK(c.family[FONT_SERIF] == NULL);
	fontconf_free(&c);
}

static void
test_save_load(void)
{
	char dir[] = "/tmp/test_fonts_XXXXXX";
	char path[256];
	struct fontconf c = { 0 }, back;
	struct stat st;

	CHECK(mkdtemp(dir) != NULL);
	snprintf(path, sizeof path, "%s/fontconfig/conf.d/50-physettings-fonts.conf", dir);

	CHECK(fontconf_load(&back, path) == 0);
	CHECK(back.family[FONT_SANS] == NULL);

	fontconf_set(&c, FONT_SERIF, "Liberation Serif");
	CHECK(fontconf_save(&c, path) == 0);
	CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0644);
	CHECK(fontconf_load(&back, path) == 0);
	CHECK(STREQ(back.family[FONT_SERIF], "Liberation Serif"));
	fontconf_free(&back);

	/* back to the system defaults: the file goes away */
	fontconf_set(&c, FONT_SERIF, NULL);
	CHECK(fontconf_save(&c, path) == 0);
	CHECK(stat(path, &st) != 0 && errno == ENOENT);
	CHECK(fontconf_save(&c, path) == 0);

	snprintf(path, sizeof path, "%s/fontconfig/conf.d", dir);
	rmdir(path);
	snprintf(path, sizeof path, "%s/fontconfig", dir);
	rmdir(path);
	rmdir(dir);
	fontconf_free(&c);
}

static void
test_paths(void)
{
	char *p;

	setenv("HOME", "/home/u", 1);
	unsetenv("XDG_CONFIG_HOME");
	p = fontconf_default_path();
	CHECK(STREQ(p, "/home/u/.config/fontconfig/conf.d/50-physettings-fonts.conf"));
	free(p);
	p = gtkini_path("gtk-4.0");
	CHECK(STREQ(p, "/home/u/.config/gtk-4.0/settings.ini"));
	free(p);
	setenv("XDG_CONFIG_HOME", "/x", 1);
	p = gtkini_path("gtk-3.0");
	CHECK(STREQ(p, "/x/gtk-3.0/settings.ini"));
	free(p);
	unsetenv("XDG_CONFIG_HOME");
	unsetenv("HOME");
	CHECK(fontconf_default_path() == NULL);
}

static void
test_gtkini(void)
{
	static const char text[] =
		"# my GTK settings\n"
		"[Settings]\n"
		"gtk-theme-name=Adwaita-dark\n"
		"gtk-font-name = Poppins 11\n"
		"gtk-icon-theme-name=Papirus\n"
		"\n"
		"[Other]\n"
		"gtk-font-name=Not this\n";
	char *v, *out;

	v = gtkini_get(text, "gtk-font-name");
	CHECK(STREQ(v, "Poppins 11"));
	free(v);
	CHECK(gtkini_get(text, "gtk-cursor-theme-name") == NULL);
	CHECK(gtkini_get(NULL, "gtk-font-name") == NULL);

	/* replaced in place, everything else kept */
	out = gtkini_set(text, "gtk-font-name", "Sans, 10");
	CHECK(STREQ(out, "# my GTK settings\n[Settings]\ngtk-theme-name=Adwaita-dark\n"
			 "gtk-font-name=Sans, 10\ngtk-icon-theme-name=Papirus\n\n[Other]\n"
			 "gtk-font-name=Not this\n"));
	free(out);

	/* added at the end of [Settings], above its blank line */
	out = gtkini_set(text, "gtk-cursor-theme-name", "Breeze");
	CHECK(STREQ(out, "# my GTK settings\n[Settings]\ngtk-theme-name=Adwaita-dark\n"
			 "gtk-font-name = Poppins 11\ngtk-icon-theme-name=Papirus\n"
			 "gtk-cursor-theme-name=Breeze\n\n[Other]\ngtk-font-name=Not this\n"));
	free(out);

	/* [Settings] last, no newline at the end */
	out = gtkini_set("[Settings]\ngtk-theme-name=X", "gtk-font-name", "Sans, 10");
	CHECK(STREQ(out, "[Settings]\ngtk-theme-name=X\ngtk-font-name=Sans, 10\n"));
	free(out);

	/* no file, or no [Settings] group */
	out = gtkini_set(NULL, "gtk-font-name", "Sans, 10");
	CHECK(STREQ(out, "[Settings]\ngtk-font-name=Sans, 10\n"));
	free(out);
	out = gtkini_set("[Other]\na=b", "gtk-font-name", "Sans, 10");
	CHECK(STREQ(out, "[Other]\na=b\n\n[Settings]\ngtk-font-name=Sans, 10\n"));
	free(out);
	out = gtkini_set("[Settings]\n", "gtk-font-name", "Sans, 10");
	CHECK(STREQ(out, "[Settings]\ngtk-font-name=Sans, 10\n"));
	free(out);

	/* the last of two lines is the one GTK reads, and the one changed */
	out = gtkini_set("[Settings]\ngtk-font-name=A 1\ngtk-font-name=B 2\n", "gtk-font-name",
			 "C, 3");
	CHECK(STREQ(out, "[Settings]\ngtk-font-name=A 1\ngtk-font-name=C, 3\n"));
	free(out);
}

static void
test_fontdesc(void)
{
	char *fam, *s;
	double size;

	fontdesc_split("Sans 10", &fam, &size);
	CHECK(STREQ(fam, "Sans") && size == 10);
	free(fam);
	fontdesc_split("Metropolis Black, 11.5", &fam, &size);
	CHECK(STREQ(fam, "Metropolis Black") && size == 11.5);
	free(fam);
	fontdesc_split("  Poppins  ", &fam, &size);
	CHECK(STREQ(fam, "Poppins") && size == 0);
	free(fam);
	fontdesc_split("Cantarell 15px", &fam, &size);
	CHECK(STREQ(fam, "Cantarell") && size == 15);
	free(fam);
	fontdesc_split("12", &fam, &size);
	CHECK(STREQ(fam, "") && size == 12);
	free(fam);

	s = fontdesc_format("Metropolis Black", 10);
	CHECK(STREQ(s, "Metropolis Black, 10"));
	free(s);
	s = fontdesc_format("Sans", 10.5);
	CHECK(STREQ(s, "Sans, 10.5"));
	free(s);

	CHECK(fontdesc_is_generic_sans("sans"));
	CHECK(fontdesc_is_generic_sans("Sans-Serif"));
	CHECK(!fontdesc_is_generic_sans("Poppins"));
	CHECK(!fontdesc_is_generic_sans(NULL));
}

int
main(void)
{
	test_render_parse();
	test_parse_other();
	test_save_load();
	test_paths();
	test_gtkini();
	test_fontdesc();
	if (failures) {
		fprintf(stderr, "test_fonts: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_fonts: ok\n");
	return 0;
}
