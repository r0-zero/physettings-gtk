/* tests for src/grub.c: /etc/default/grub, theme folders, the checks and the root script */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "grub.h"

static int failures;

#define CHECK(cond)                                                              \
	do {                                                                     \
		if (!(cond)) {                                                   \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__,   \
				__LINE__, #cond);                                \
			failures++;                                              \
		}                                                                \
	} while (0)

/* frees got after comparing it with want (NULL = not set) */
static int
is(char *got, const char *want)
{
	int ok = want ? got && !strcmp(got, want) : got == NULL;

	if (!ok)
		fprintf(stderr, "  got %s, want %s\n", got ? got : "(null)",
			want ? want : "(null)");
	free(got);
	return ok;
}

static char tmpdir[] = "/tmp/test_grub.XXXXXX";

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
	char *p = tpath(rel), cmd[4096];
	FILE *f;

	snprintf(cmd, sizeof cmd, "mkdir -p \"$(dirname '%s')\"", p);
	if (system(cmd) != 0)
		failures++;
	f = fopen(p, "w");
	if (f) {
		fputs(text, f);
		fclose(f);
	} else {
		failures++;
	}
	free(p);
}

static void
test_defaults(void)
{
	const char *text = "# GRUB_THEME=/old/theme.txt\n"
			   "GRUB_TIMEOUT=\"5\"\n"
			   "GRUB_THEME=/boot/grub/themes/xenlism/theme.txt\n"
			   "  export GRUB_GFXMODE='auto'\n"
			   "GRUB_CMDLINE_LINUX_DEFAULT=\"quiet splash\"   # comment\n"
			   "GRUB_DISTRIBUTOR=phyOS # trailing\n"
			   "GRUB_THEME_X=nope\n";

	CHECK(is(grub_defaults_get(text, "GRUB_THEME"), "/boot/grub/themes/xenlism/theme.txt"));
	CHECK(is(grub_defaults_get(text, "GRUB_TIMEOUT"), "5"));
	CHECK(is(grub_defaults_get(text, "GRUB_GFXMODE"), "auto"));
	CHECK(is(grub_defaults_get(text, "GRUB_CMDLINE_LINUX_DEFAULT"), "quiet splash"));
	CHECK(is(grub_defaults_get(text, "GRUB_DISTRIBUTOR"), "phyOS"));
	CHECK(is(grub_defaults_get(text, "GRUB_DEFAULT"), NULL));
	CHECK(is(grub_defaults_get("GRUB_THEME=a/theme.txt\nGRUB_THEME=\"b/theme.txt\"\n",
				   "GRUB_THEME"), "b/theme.txt"));
	CHECK(is(grub_defaults_get(NULL, "GRUB_THEME"), NULL));
}

static void
test_blocker(void)
{
	CHECK(grub_theme_blocker("GRUB_TIMEOUT=5\nGRUB_TIMEOUT_STYLE=menu\n") == NULL);
	CHECK(grub_theme_blocker("GRUB_TERMINAL_INPUT=console\n") == NULL);
	CHECK(grub_theme_blocker("GRUB_TERMINAL_OUTPUT=console\n") != NULL);
	CHECK(grub_theme_blocker("GRUB_TERMINAL_OUTPUT=\"gfxterm console\"\n") == NULL);
	CHECK(grub_theme_blocker("GRUB_TERMINAL=console\n") != NULL);
	CHECK(grub_theme_blocker("#GRUB_TERMINAL_OUTPUT=console\n") == NULL);
	CHECK(grub_theme_blocker("GRUB_TIMEOUT_STYLE=hidden\n") != NULL);
	CHECK(grub_theme_blocker("GRUB_TIMEOUT=0\n") != NULL);
}

static void
test_paths(void)
{
	CHECK(grub_path_ok("/boot/grub/themes/reactor/theme.txt"));
	CHECK(grub_path_ok("/usr/share/grub/themes/starfield/theme.txt"));
	CHECK(!grub_path_ok("boot/grub/themes/reactor/theme.txt"));
	CHECK(!grub_path_ok("/boot/grub/themes/../../etc/theme.txt"));
	CHECK(!grub_path_ok("/boot/grub/themes/re actor/theme.txt"));
	CHECK(!grub_path_ok("/boot/grub/themes/x\"$(id)/theme.txt"));
	CHECK(!grub_path_ok("/boot/grub/themes/x|y/theme.txt"));
	CHECK(!grub_path_ok("/boot/grub/themes/reactor/other.txt"));
	CHECK(!grub_path_ok("/theme.txt"));
	CHECK(!grub_path_ok(NULL));
}

static void
test_themes(void)
{
	struct grub_themes t = { 0 };
	char *boot = tpath("boot/grub/themes"), *share = tpath("usr/share/grub/themes");
	char *pv, *bg;
	int i;

	put("boot/grub/themes/reactor/theme.txt",
	    "# comment\ntitle-text: \"\"\ndesktop-image: \"background.png\"\n"
	    "+ boot_menu {\n  desktop-image = \"nope.png\"\n}\n");
	put("boot/grub/themes/reactor/background.png", "x");
	put("boot/grub/themes/reactor/preview.png", "x");
	put("boot/grub/themes/xenlism/theme.txt", "desktop-image: \"missing.png\"\n");
	put("boot/grub/themes/empty/readme", "not a theme");
	put("boot/grub/themes/.hidden/theme.txt", "x");
	put("usr/share/grub/themes/starfield/theme.txt", "desktop-image: \"starfield.png\"\n");
	put("usr/share/grub/themes/starfield/starfield.png", "x");
	put("usr/share/grub/themes/reactor/theme.txt", "a second reactor\n");

	grub_themes_add(&t, boot, GRUB_THEMES_BOOT);
	grub_themes_add(&t, share, GRUB_THEMES_SHARE);
	CHECK(t.n == 3);
	if (t.n == 3) {
		CHECK(!strcmp(t.v[0].id, "reactor"));
		CHECK(!strcmp(t.v[0].name, "Reactor"));
		CHECK(!strcmp(t.v[0].path, "/boot/grub/themes/reactor/theme.txt"));
		pv = tpath("boot/grub/themes/reactor/preview.png");
		bg = tpath("boot/grub/themes/reactor/background.png");
		CHECK(t.v[0].preview && !strcmp(t.v[0].preview, pv));
		CHECK(t.v[0].background && !strcmp(t.v[0].background, bg));
		free(pv);
		free(bg);
		CHECK(!strcmp(t.v[1].id, "starfield"));
		CHECK(!strcmp(t.v[1].path, "/usr/share/grub/themes/starfield/theme.txt"));
		CHECK(t.v[1].preview == NULL && t.v[1].background != NULL);
		CHECK(!strcmp(t.v[2].id, "xenlism"));
		CHECK(t.v[2].preview == NULL && t.v[2].background == NULL);
	}
	i = grub_themes_find(&t, "/boot//grub/themes/xenlism/theme.txt");
	CHECK(i == 2);
	CHECK(grub_themes_find(&t, "/boot/grub/themes/nope/theme.txt") == -1);
	CHECK(grub_themes_find(&t, NULL) == -1);
	grub_themes_free(&t);
	CHECK(t.n == 0 && t.v == NULL);

	grub_themes_add(&t, "/nonexistent/dir", GRUB_THEMES_BOOT);
	CHECK(t.n == 0);
	free(boot);
	free(share);
}

static void
test_current_and_pending(void)
{
	char *def = tpath("etc/default/grub"), *cfg = tpath("boot/grub/grub.cfg");
	struct timeval tv[2];

	put("etc/default/grub", "GRUB_TIMEOUT=5\n#GRUB_THEME=/x/theme.txt\n");
	CHECK(is(grub_current_theme(def), NULL));
	put("etc/default/grub", "GRUB_THEME=\"\"\n");
	CHECK(is(grub_current_theme(def), NULL));
	put("etc/default/grub", "GRUB_THEME=/boot/grub/themes/reactor/theme.txt\n");
	CHECK(is(grub_current_theme(def), "/boot/grub/themes/reactor/theme.txt"));
	CHECK(is(grub_current_theme("/nonexistent"), NULL));

	CHECK(grub_mkconfig_pending(def, cfg) == -1);
	put("boot/grub/grub.cfg", "menuentry\n");
	tv[0].tv_sec = tv[1].tv_sec = 1000;
	tv[0].tv_usec = tv[1].tv_usec = 0;
	utimes(def, tv);
	tv[0].tv_sec = tv[1].tv_sec = 2000;
	utimes(cfg, tv);
	CHECK(grub_mkconfig_pending(def, cfg) == 0);
	tv[0].tv_sec = tv[1].tv_sec = 3000;
	utimes(def, tv);
	CHECK(grub_mkconfig_pending(def, cfg) == 1);
	free(def);
	free(cfg);
}

/*
 * runs the root script against a copy of /etc/default/grub in tmpdir, with a grub-mkconfig
 * stub on PATH that records it ran
 */
static char *
run_script(const char *defaults, const char *arg)
{
	char *def = tpath("script/grub"), *bin = tpath("script/bin"), *log = tpath("script/log");
	char *script = strdup(grub_apply_script()), *p, cmd[8192], *out;
	FILE *f;
	size_t dl = strlen(GRUB_DEFAULTS);

	put("script/grub", defaults);
	put("script/bin/grub-mkconfig", "#!/bin/sh\necho \"mkconfig $*\" >\"$LOG\"\n");
	snprintf(cmd, sizeof cmd, "chmod +x '%s/grub-mkconfig'; rm -f '%s'", bin, log);
	if (system(cmd) != 0)
		failures++;
	/* point the script at the copy */
	p = strstr(script, GRUB_DEFAULTS);
	if (p) {
		size_t nl = strlen(def), sl = strlen(script);
		char *ns = malloc(sl - dl + nl + 1);

		memcpy(ns, script, (size_t)(p - script));
		memcpy(ns + (p - script), def, nl);
		strcpy(ns + (p - script) + nl, p + dl);
		free(script);
		script = ns;
	}
	f = fopen("/tmp/test_grub_script.sh", "w");
	fputs(script, f);
	fclose(f);
	snprintf(cmd, sizeof cmd, "LOG='%s' PATH='%s':\"$PATH\" /bin/sh /tmp/test_grub_script.sh "
		 "'%s' >/dev/null 2>&1", log, bin, arg);
	CHECK(system(cmd) == 0);
	unlink("/tmp/test_grub_script.sh");
	out = grub_read_file(def);
	{
		char *l = grub_read_file(log);

		CHECK(l && strstr(l, "mkconfig -o " GRUB_CFG));
		free(l);
	}
	free(script);
	free(def);
	free(bin);
	free(log);
	return out;
}

static void
test_script(void)
{
	char *theme = tpath("boot/grub/themes/reactor/theme.txt"), *want, *out;

	/* replaces the line, keeps comments */
	out = run_script("# GRUB_THEME=/old/theme.txt\nGRUB_TIMEOUT=5\n"
			 "GRUB_THEME=/boot/grub/themes/xenlism/theme.txt\n", theme);
	want = malloc(strlen(theme) + 128);
	sprintf(want, "# GRUB_THEME=/old/theme.txt\nGRUB_TIMEOUT=5\nGRUB_THEME=\"%s\"\n", theme);
	CHECK(out && !strcmp(out, want));
	free(out);

	/* adds the line when only a comment names it */
	out = run_script("GRUB_TIMEOUT=5\n#GRUB_THEME=/old/theme.txt\n", theme);
	sprintf(want, "GRUB_TIMEOUT=5\n#GRUB_THEME=/old/theme.txt\nGRUB_THEME=\"%s\"\n", theme);
	CHECK(out && !strcmp(out, want));
	free(out);

	/* an empty $1 comments the theme out: GRUB's plain menu */
	out = run_script("GRUB_TIMEOUT=5\nGRUB_THEME=/boot/grub/themes/x/theme.txt\n", "");
	CHECK(out && !strcmp(out, "GRUB_TIMEOUT=5\n#GRUB_THEME=/boot/grub/themes/x/theme.txt\n"));
	free(out);
	free(want);
	free(theme);
}

int
main(void)
{
	char cmd[256];

	if (!mkdtemp(tmpdir)) {
		perror("mkdtemp");
		return 1;
	}
	test_defaults();
	test_blocker();
	test_paths();
	test_themes();
	test_current_and_pending();
	test_script();
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", tmpdir);
	if (system(cmd) != 0)
		failures++;
	if (failures) {
		fprintf(stderr, "test_grub: %d failed\n", failures);
		return 1;
	}
	puts("test_grub: ok");
	return 0;
}
