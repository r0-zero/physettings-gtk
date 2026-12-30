/* tests for src/appearance.c: phyos.conf edits, theme lists, the rofi colors link, wallpapers */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "appearance.h"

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

/* checks phyconf_get(c, key) against want (NULL = unset) and frees it */
static int
get_is(const struct phyconf *c, const char *key, const char *want)
{
	char *v = phyconf_get(c, key);
	int ok = want ? str_eq(v, want) : v == NULL;

	if (!ok)
		fprintf(stderr, "  %s = %s, want %s\n", key, v ? v : "(unset)",
			want ? want : "(unset)");
	free(v);
	return ok;
}

static char tmpdir[] = "/tmp/test_appearance.XXXXXX";

static char *
tpath(const char *rel)
{
	char *p = malloc(strlen(tmpdir) + strlen(rel) + 2);

	sprintf(p, "%s/%s", tmpdir, rel);
	return p;
}

static void
put(const char *rel, const char *text)
{
	char *p = tpath(rel), *dir = strdup(p), *s;
	FILE *f;
	char cmd[4096];

	s = strrchr(dir, '/');
	*s = '\0';
	snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", dir);
	if (system(cmd) != 0)
		abort();
	f = fopen(p, "w");
	if (!f)
		abort();
	fputs(text, f);
	fclose(f);
	free(dir);
	free(p);
}

static char *
slurp(const char *path)
{
	FILE *f = fopen(path, "r");
	static char buf[8192];
	size_t n;

	if (!f)
		return NULL;
	n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = '\0';
	fclose(f);
	return buf;
}

static const char sample[] =
	"# phyOS settings\n"
	"POWERMENU_TYPE=type-2\n"
	"export POWERMENU_STYLE=\"style-3\"   # chosen in physettings\n"
	"POWERMENU_CONFIRM='true'\n"
	"CONKY_WIDGETS=\n"
	"POWERMENU_TYPE=type-4\n"
	"if [ -n \"$X\" ]; then FOO=bar; fi\n"
	"NAME=a\\ b\n"
	"MIXED='x y'\"z\"\n";

static void
test_get(void)
{
	struct phyconf c;

	phyconf_parse(&c, sample);
	CHECK(get_is(&c, "POWERMENU_TYPE", "type-4"));   /* the last one wins */
	CHECK(get_is(&c, "POWERMENU_STYLE", "style-3"));
	CHECK(get_is(&c, "POWERMENU_CONFIRM", "true"));
	CHECK(get_is(&c, "CONKY_WIDGETS", ""));
	CHECK(get_is(&c, "NAME", "a b"));
	CHECK(get_is(&c, "MIXED", "x yz"));
	CHECK(get_is(&c, "FOO", NULL));                  /* not a plain assignment line */
	CHECK(get_is(&c, "MISSING", NULL));
	CHECK(get_is(&c, "bad-key", NULL));
	phyconf_free(&c);
}

static void
test_set(void)
{
	struct phyconf c;

	phyconf_parse(&c, sample);
	CHECK(phyconf_set(&c, "POWERMENU_STYLE", "style-1") == 0);
	CHECK(strstr(c.text, "export POWERMENU_STYLE=style-1   # chosen in physettings\n"));
	CHECK(phyconf_set(&c, "POWERMENU_TYPE", "type-1") == 0);
	/* only the last assignment changes, the first stays as written */
	CHECK(strstr(c.text, "POWERMENU_TYPE=type-2\n"));
	CHECK(strstr(c.text, "POWERMENU_TYPE=type-1\n"));
	CHECK(get_is(&c, "POWERMENU_TYPE", "type-1"));
	CHECK(phyconf_set(&c, "POWERMENU_CONFIRM", "false") == 0);
	CHECK(strstr(c.text, "POWERMENU_CONFIRM=false\n"));
	CHECK(phyconf_set(&c, "NEW_KEY", "it's here") == 0);
	CHECK(strstr(c.text, "NEW_KEY='it'\\''s here'\n"));
	CHECK(get_is(&c, "NEW_KEY", "it's here"));
	CHECK(strstr(c.text, "# phyOS settings\n"));
	CHECK(strstr(c.text, "if [ -n \"$X\" ]; then FOO=bar; fi\n"));
	CHECK(phyconf_set(&c, "BAD-KEY", "x") == -1 && errno == EINVAL);
	CHECK(phyconf_set(&c, "OK", "two\nlines") == -1 && errno == EINVAL);
	phyconf_free(&c);

	/* a file without a final newline gets one before the new line */
	phyconf_parse(&c, "A=1");
	CHECK(phyconf_set(&c, "B", "2") == 0);
	CHECK(STREQ(c.text, "A=1\nB=2\n"));
	phyconf_free(&c);

	phyconf_parse(&c, "");
	CHECK(phyconf_set(&c, "POWERMENU_TYPE", "Default") == 0);
	CHECK(STREQ(c.text, "POWERMENU_TYPE=Default\n"));
	phyconf_free(&c);
}

static void
test_save(void)
{
	struct phyconf c;
	char *path = tpath("home/.config/phyos/phyos.conf"), *bak;

	/* a missing file loads empty; saving creates it and its folder */
	CHECK(phyconf_load(&c, path) == 0);
	CHECK(!c.exists);
	CHECK(phyconf_set(&c, "POWERMENU_CONFIRM", "true") == 0);
	CHECK(phyconf_save(&c) == 0);
	CHECK(STREQ(slurp(path), "POWERMENU_CONFIRM=true\n"));
	phyconf_free(&c);

	put("home/.config/phyos/phyos.conf", "# mine\nPOWERMENU_CONFIRM=true\n");
	CHECK(phyconf_load(&c, path) == 0);
	CHECK(c.exists);
	CHECK(phyconf_set(&c, "POWERMENU_CONFIRM", "false") == 0);
	CHECK(phyconf_save(&c) == 0);
	CHECK(STREQ(slurp(path), "# mine\nPOWERMENU_CONFIRM=false\n"));
	bak = tpath("home/.config/phyos/phyos.conf.bak");
	CHECK(STREQ(slurp(bak), "# mine\nPOWERMENU_CONFIRM=true\n"));
	phyconf_free(&c);
	free(bak);
	free(path);
}

static void
test_themes(void)
{
	char *cfg = tpath("config"), **v;

	put("config/rofi/powermenu/default.rasi", "");
	put("config/rofi/powermenu/type-10/style-1.rasi", "");
	put("config/rofi/powermenu/type-2/style-10.rasi", "");
	put("config/rofi/powermenu/type-2/style-2.rasi", "");
	put("config/rofi/powermenu/type-2/confirm.rasi", "");
	put("config/rofi/powermenu/type-2/notes.txt", "");
	put("config/rofi/powermenu/type-1/style-1.rasi", "");
	put("config/rofi/colors/onedark.rasi", "* {\n    background:     #1E2127FF;\n"
					       "    background-alt: #282B31;\n"
					       "    foreground:     #fff;\n"
					       "    selected:       rgba(1,2,3,1);\n"
					       "    urgent:         #E06C75FF;\n}\n");
	put("config/rofi/colors/arc.rasi", "* { }\n");

	v = powermenu_types(cfg);
	CHECK(strv_len(v) == 4);
	CHECK(STREQ(v[0], "Default") && STREQ(v[1], "type-1") && STREQ(v[2], "type-2") &&
	      STREQ(v[3], "type-10"));
	strv_free(v);

	v = powermenu_styles(cfg, "type-2");
	CHECK(strv_len(v) == 2 && STREQ(v[0], "style-2") && STREQ(v[1], "style-10"));
	CHECK(strv_index(v, "style-10") == 1 && strv_index(v, "confirm") == -1);
	strv_free(v);
	v = powermenu_styles(cfg, "Default");
	CHECK(strv_len(v) == 0);
	strv_free(v);
	v = powermenu_styles(cfg, "../colors");
	CHECK(strv_len(v) == 0);
	strv_free(v);

	v = rofi_colors(cfg);
	CHECK(strv_len(v) == 2 && STREQ(v[0], "arc") && STREQ(v[1], "onedark"));
	strv_free(v);

	{
		struct rasi_color col[8];
		char *f = tpath("config/rofi/colors/onedark.rasi");
		size_t n = rasi_colors(f, col, 8);

		CHECK(n == 4);
		CHECK(STREQ(col[0].name, "background") && col[0].rgba == 0x1E2127FFu);
		CHECK(STREQ(col[1].name, "background-alt") && col[1].rgba == 0x282B31FFu);
		CHECK(STREQ(col[2].name, "foreground") && col[2].rgba == 0xFFFFFFFFu);
		CHECK(STREQ(col[3].name, "urgent"));
		CHECK(rasi_colors(f, col, 2) == 2);
		free(f);
	}
	free(cfg);
}

static void
test_hex(void)
{
	unsigned c = 0;

	CHECK(parse_hex_color("#1e90ff", 7, &c) == 0 && c == 0x1e90ffffu);
	CHECK(parse_hex_color("#f00", 4, &c) == 0 && c == 0xff0000ffu);
	CHECK(parse_hex_color("#f008", 5, &c) == 0 && c == 0xff000088u);
	CHECK(parse_hex_color("#11223344", 9, &c) == 0 && c == 0x11223344u);
	CHECK(parse_hex_color("#12345", 6, &c) == -1);
	CHECK(parse_hex_color("#zzzzzz", 7, &c) == -1);
	CHECK(parse_hex_color("123456", 6, &c) == -1);
}

static void
test_rofi_link(void)
{
	char *cfg = tpath("config"), *link = tpath("home/.config/rofi/colors.rasi"), *cur, *bak;
	char target[4096];
	ssize_t n;

	/* no link yet */
	CHECK(rofi_color_current(link, cfg) == NULL);
	CHECK(rofi_color_set(link, cfg, "onedark") == 0);
	cur = rofi_color_current(link, cfg);
	CHECK(STREQ(cur, "onedark"));
	free(cur);
	n = readlink(link, target, sizeof(target) - 1);
	CHECK(n > 0);
	target[n > 0 ? n : 0] = '\0';
	CHECK(strstr(target, "rofi/colors/onedark.rasi") != NULL);

	CHECK(rofi_color_set(link, cfg, "arc") == 0);
	cur = rofi_color_current(link, cfg);
	CHECK(STREQ(cur, "arc"));
	free(cur);

	CHECK(rofi_color_set(link, cfg, "missing") == -1 && errno == ENOENT);
	CHECK(rofi_color_set(link, cfg, "../x") == -1 && errno == EINVAL);

	/* a scheme written by hand is not one of the shipped ones, and is kept when replaced */
	unlink(link);
	put("home/.config/rofi/colors.rasi", "* { background: #000; }\n");
	CHECK(rofi_color_current(link, cfg) == NULL);
	CHECK(rofi_color_set(link, cfg, "onedark") == 0);
	bak = tpath("home/.config/rofi/colors.rasi.bak");
	CHECK(STREQ(slurp(bak), "* { background: #000; }\n"));
	cur = rofi_color_current(link, cfg);
	CHECK(STREQ(cur, "onedark"));
	free(cur);
	free(bak);
	free(link);
	free(cfg);
}

static void
test_wallpaper(void)
{
	char *dir = tpath("walls"), *link = tpath("home/.local/share/bg"), *img, *cur, **v;

	put("walls/b-2.png", "x");
	put("walls/b-10.JPG", "x");
	put("walls/a.jpeg", "x");
	put("walls/notes.txt", "x");
	put("walls/.hidden.png", "x");
	put("walls/sub.png/x.png", "x");      /* a folder named like an image */

	v = wallpaper_list(dir);
	CHECK(strv_len(v) == 3);
	CHECK(v[0] && strstr(v[0], "/walls/a.jpeg"));
	CHECK(v[1] && strstr(v[1], "/walls/b-2.png"));
	CHECK(v[2] && strstr(v[2], "/walls/b-10.JPG"));
	strv_free(v);
	v = wallpaper_list("/nonexistent/dir");
	CHECK(strv_len(v) == 0);
	strv_free(v);

	CHECK(is_wallpaper_name("x.PNG") && is_wallpaper_name("x.jpg") &&
	      !is_wallpaper_name("x.gif") && !is_wallpaper_name(".png"));

	CHECK(wallpaper_current(link) == NULL);
	img = tpath("walls/a.jpeg");
	put("home/.local/share/keep", "");
	CHECK(symlink(img, link) == 0);
	cur = wallpaper_current(link);
	CHECK(cur && strstr(cur, "/walls/a.jpeg"));
	free(cur);
	free(img);
	free(link);
	free(dir);
}

static void
test_paths(void)
{
	char *p;

	setenv("HOME", "/home/u", 1);
	unsetenv("XDG_CONFIG_HOME");
	unsetenv("XDG_DATA_HOME");
	unsetenv("pOS_CONFIG_DIR");
	p = phyconf_default_path();
	CHECK(STREQ(p, "/home/u/.config/phyos/phyos.conf"));
	free(p);
	p = rofi_colors_link_path();
	CHECK(STREQ(p, "/home/u/.config/rofi/colors.rasi"));
	free(p);
	p = wallpaper_link_path();
	CHECK(STREQ(p, "/home/u/.local/share/bg"));
	free(p);
	p = phyos_config_dir();
	CHECK(STREQ(p, "/usr/share/phyos/config"));
	free(p);

	setenv("XDG_CONFIG_HOME", "/x/cfg", 1);
	setenv("XDG_DATA_HOME", "/x/data", 1);
	setenv("pOS_CONFIG_DIR", "/opt/phy", 1);
	p = phyconf_default_path();
	CHECK(STREQ(p, "/x/cfg/phyos/phyos.conf"));
	free(p);
	p = wallpaper_link_path();
	CHECK(STREQ(p, "/x/data/bg"));
	free(p);
	p = phyos_config_dir();
	CHECK(STREQ(p, "/opt/phy"));
	free(p);
}

int
main(void)
{
	char cmd[256];

	if (!mkdtemp(tmpdir)) {
		perror("mkdtemp");
		return 1;
	}
	test_get();
	test_set();
	test_save();
	test_themes();
	test_hex();
	test_rofi_link();
	test_wallpaper();
	test_paths();
	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmpdir);
	if (system(cmd) != 0)
		fprintf(stderr, "could not remove %s\n", tmpdir);
	if (failures) {
		fprintf(stderr, "test_appearance: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_appearance: ok\n");
	return 0;
}
