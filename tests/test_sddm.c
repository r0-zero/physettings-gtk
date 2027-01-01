/* tests for src/sddm.c: sddm.conf and its folders, the theme folders and the root script */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "conffile.h"
#include "sddm.h"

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
		fprintf(stderr, "  got [%s], want [%s]\n", got ? got : "(null)",
			want ? want : "(null)");
	free(got);
	return ok;
}

static char tmpdir[] = "/tmp/test_sddm.XXXXXX";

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
test_ini(void)
{
	const char *text = "# Current=commented\n"
			   "[General]\n"
			   "Current=not-theme-section\n"
			   "[Theme]\n"
			   "  Current = sugar-dark  \r\n"
			   "; Current=semicolon\n"
			   "CursorTheme=Adwaita\n"
			   "[Theme]\n"
			   "Current=later\n"
			   "[Users]\n"
			   "Current=users\n";

	CHECK(is(sddm_ini_get(text, "Theme", "Current"), "later"));
	CHECK(is(sddm_ini_get(text, "Theme", "CursorTheme"), "Adwaita"));
	CHECK(is(sddm_ini_get(text, "General", "Current"), "not-theme-section"));
	CHECK(is(sddm_ini_get(text, "Theme", "ThemeDir"), NULL));
	CHECK(is(sddm_ini_get("[Theme]\nCurrent=\n", "Theme", "Current"), ""));
	CHECK(is(sddm_ini_get("Current=x\n", "Theme", "Current"), NULL));
	CHECK(is(sddm_ini_get("[Theme]\nCurrentX=x\n", "Theme", "Current"), NULL));
	CHECK(is(sddm_ini_get("[Themes]\nCurrent=x\n", "Theme", "Current"), NULL));
	CHECK(is(sddm_ini_get(NULL, "Theme", "Current"), NULL));
}

static void
test_config(void)
{
	char *sys = tpath("usr/lib/sddm/sddm.conf.d"), *dir = tpath("etc/sddm.conf.d");
	char *conf = tpath("etc/sddm.conf"), *src = NULL, *want;

	/* nothing set anywhere */
	CHECK(is(sddm_config_get(sys, dir, conf, "Theme", "Current", &src), NULL));
	CHECK(src == NULL);

	put("usr/lib/sddm/sddm.conf.d/default.conf", "[Theme]\nCurrent=\nThemeDir=/x\n");
	CHECK(is(sddm_config_get(sys, dir, conf, "Theme", "Current", NULL), ""));

	/* /etc/sddm.conf.d wins over /usr/lib, and files go in name order */
	put("etc/sddm.conf.d/10-a.conf", "[Theme]\nCurrent=alpha\n");
	put("etc/sddm.conf.d/20-b.conf", "[Theme]\nCurrent=beta\n");
	put("etc/sddm.conf.d/30-c.conf", "[General]\nNumlock=on\n");
	put("etc/sddm.conf.d/40-d.conf.bak", "[Theme]\nCurrent=ignored\n");
	CHECK(is(sddm_config_get(sys, dir, conf, "Theme", "Current", &src), "beta"));
	want = tpath("etc/sddm.conf.d/20-b.conf");
	CHECK(is(src, want));
	free(want);

	/* /etc/sddm.conf is read last */
	put("etc/sddm.conf", "[Theme]\nCurrent=simplicity\n");
	CHECK(is(sddm_config_get(sys, dir, conf, "Theme", "Current", &src), "simplicity"));
	CHECK(is(src, conf));
	CHECK(is(sddm_config_get(sys, dir, conf, "Theme", "ThemeDir", NULL), "/x"));
	CHECK(is(sddm_config_get(NULL, NULL, NULL, "Theme", "Current", NULL), NULL));
	free(sys);
	free(dir);
	free(conf);
}

static void
test_ids(void)
{
	CHECK(sddm_id_ok(""));
	CHECK(sddm_id_ok("phyOS-sddm-simplicity-theme"));
	CHECK(sddm_id_ok("sugar_dark.v2+1"));
	CHECK(!sddm_id_ok(".hidden"));
	CHECK(!sddm_id_ok("-x"));
	CHECK(!sddm_id_ok("a b"));
	CHECK(!sddm_id_ok("a/b"));
	CHECK(!sddm_id_ok("x'$(id)"));
	CHECK(!sddm_id_ok(NULL));
}

static void
test_themes(void)
{
	struct sddm_themes t = { 0 };
	char *dir = tpath("usr/share/sddm/themes"), *want;
	int i;

	put("usr/share/sddm/themes/simplicity/metadata.desktop",
	    "[SddmGreeterTheme]\nName=Simplicity\nDescription=A clean login\n"
	    "Screenshot=preview.png\nMainScript=Main.qml\nQtVersion=6\n");
	put("usr/share/sddm/themes/simplicity/preview.png", "png");
	put("usr/share/sddm/themes/simplicity/theme.conf", "[General]\nbackground=bg.jpg\n");
	put("usr/share/sddm/themes/simplicity/bg.jpg", "jpg");
	/* no name, a missing screenshot, its own config file */
	put("usr/share/sddm/themes/ittu/metadata.desktop",
	    "[SddmGreeterTheme]\nScreenshot=missing.png\nConfigFile=ittu.conf\n");
	put("usr/share/sddm/themes/ittu/ittu.conf", "[General]\nbackground=../../etc/shadow\n");
	/* a background outside the folder and a Screenshot path that climbs out are skipped */
	put("usr/share/sddm/themes/aurora/metadata.desktop",
	    "[SddmGreeterTheme]\nName=aurora\nScreenshot=../simplicity/preview.png\n");
	/* not a theme: no metadata.desktop, and a name the script refuses */
	put("usr/share/sddm/themes/empty/Main.qml", "x");
	put("usr/share/sddm/themes/bad name/metadata.desktop", "[SddmGreeterTheme]\nName=Bad\n");

	sddm_themes_add(&t, dir, SDDM_THEMES);
	CHECK(t.n == 3);
	if (t.n == 3) {
		/* sorted by name, case ignored */
		CHECK(!strcmp(t.v[0].id, "aurora"));
		CHECK(!strcmp(t.v[1].id, "ittu"));
		CHECK(!strcmp(t.v[2].id, "simplicity"));

		CHECK(!strcmp(t.v[2].name, "Simplicity"));
		CHECK(t.v[2].description && !strcmp(t.v[2].description, "A clean login"));
		CHECK(!strcmp(t.v[2].dir, SDDM_THEMES "/simplicity"));
		want = tpath("usr/share/sddm/themes/simplicity/preview.png");
		CHECK(t.v[2].preview && !strcmp(t.v[2].preview, want));
		free(want);
		want = tpath("usr/share/sddm/themes/simplicity/bg.jpg");
		CHECK(t.v[2].background && !strcmp(t.v[2].background, want));
		free(want);

		CHECK(!strcmp(t.v[1].name, "ittu"));
		CHECK(t.v[1].description == NULL);
		CHECK(t.v[1].preview == NULL);
		CHECK(t.v[1].background == NULL);
		CHECK(t.v[0].preview == NULL);
		CHECK(t.v[2].qt6 && !t.v[1].qt6);
	}
	i = sddm_themes_find(&t, "ittu");
	CHECK(i == 1);
	CHECK(sddm_themes_find(&t, "nope") == -1);
	CHECK(sddm_themes_find(&t, NULL) == -1);

	/* the same folder again adds nothing */
	sddm_themes_add(&t, dir, SDDM_THEMES);
	CHECK(t.n == 3);
	sddm_themes_free(&t);
	CHECK(t.n == 0 && t.v == NULL);

	sddm_themes_add(&t, "/nonexistent/sddm/themes", SDDM_THEMES);
	CHECK(t.n == 0);
	free(dir);
}

static void
test_display_manager(void)
{
	char *link = tpath("display-manager.service"), *other = NULL;

	CHECK(sddm_is_display_manager(link, &other) == -1);
	CHECK(other == NULL);
	CHECK(symlink("/usr/lib/systemd/system/sddm.service", link) == 0);
	CHECK(sddm_is_display_manager(link, &other) == 1);
	CHECK(other == NULL);
	unlink(link);
	CHECK(symlink("/usr/lib/systemd/system/lightdm.service", link) == 0);
	CHECK(sddm_is_display_manager(link, &other) == 0);
	CHECK(is(other, "lightdm.service"));
	CHECK(sddm_is_display_manager(link, NULL) == 0);
	unlink(link);
	free(link);
}

/* runs the root script on rel with id, returns its exit status */
static int
run_script(const char *id, const char *rel)
{
	char *path = tpath(rel);
	pid_t pid = fork();
	int st = -1;

	if (pid == 0) {
		int fd = fileno(fopen("/dev/null", "w"));

		dup2(fd, 1);
		execl("/bin/sh", "sh", "-c", sddm_apply_script(), "physettings-sddm", id, path,
		      (char *)NULL);
		_exit(127);
	}
	if (pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st))
		st = WEXITSTATUS(st);
	free(path);
	return st;
}

static char *
slurp(const char *rel)
{
	char *p = tpath(rel), *text = conffile_read(p);

	free(p);
	return text;
}

static void
test_script(void)
{
	char *bak = tpath("s/edit.conf.bak");
	struct stat st;

	/* a Current= line in [Theme] is changed in place, the rest stays */
	put("s/edit.conf", "# sddm.conf\n[General]\nNumlock=on\n\n[Theme]\n# Current=old\n"
			   "Current=old\nCursorTheme=Adwaita\n\n[Users]\nMaximumUid=60000\n");
	CHECK(run_script("simplicity", "s/edit.conf") == 0);
	CHECK(is(slurp("s/edit.conf"),
		 "# sddm.conf\n[General]\nNumlock=on\n\n[Theme]\n# Current=old\n"
		 "Current=simplicity\nCursorTheme=Adwaita\n\n[Users]\nMaximumUid=60000\n"));
	CHECK(is(slurp("s/edit.conf.bak"),
		 "# sddm.conf\n[General]\nNumlock=on\n\n[Theme]\n# Current=old\n"
		 "Current=old\nCursorTheme=Adwaita\n\n[Users]\nMaximumUid=60000\n"));
	CHECK(stat(bak, &st) == 0);

	/* a [Theme] section without Current= gets it under its header */
	put("s/nocur.conf", "[Theme]\nCursorTheme=Adwaita\n[Users]\nCurrent=users\n");
	CHECK(run_script("ittu", "s/nocur.conf") == 0);
	CHECK(is(slurp("s/nocur.conf"),
		 "[Theme]\nCurrent=ittu\nCursorTheme=Adwaita\n[Users]\nCurrent=users\n"));

	/* a file without [Theme] gets the section at the end */
	put("s/nosec.conf", "[General]\nNumlock=on\n");
	CHECK(run_script("ittu", "s/nosec.conf") == 0);
	CHECK(is(slurp("s/nosec.conf"), "[General]\nNumlock=on\n\n[Theme]\nCurrent=ittu\n"));

	/* the old pOS-sddm-choose-theme file */
	put("s/old.conf", "[Theme]\nCurrent=phyOS-sddm-ittu-theme\n");
	CHECK(run_script("", "s/old.conf") == 0);
	CHECK(is(slurp("s/old.conf"), "[Theme]\nCurrent=\n"));

	/* a missing file is created, mode 644 */
	CHECK(run_script("simplicity", "s/new.conf") == 0);
	CHECK(is(slurp("s/new.conf"), "[Theme]\nCurrent=simplicity\n"));
	{
		char *p = tpath("s/new.conf"), *b = tpath("s/new.conf.bak");

		CHECK(stat(p, &st) == 0 && (st.st_mode & 0777) == 0644);
		CHECK(stat(b, &st) < 0);
		free(p);
		free(b);
	}

	/* a name the script must not take leaves the file alone */
	put("s/evil.conf", "[Theme]\nCurrent=old\n");
	CHECK(run_script("x'; touch /tmp/pwn; '", "s/evil.conf") != 0);
	CHECK(run_script("../etc", "s/evil.conf") != 0);
	CHECK(run_script("-n", "s/evil.conf") != 0);
	CHECK(is(slurp("s/evil.conf"), "[Theme]\nCurrent=old\n"));
	free(bak);
}

int
main(void)
{
	char cmd[256];

	if (!mkdtemp(tmpdir)) {
		perror("mkdtemp");
		return 1;
	}
	test_ini();
	test_config();
	test_ids();
	test_themes();
	test_display_manager();
	test_script();

	snprintf(cmd, sizeof cmd, "rm -rf '%s'", tmpdir);
	if (system(cmd) != 0)
		failures++;
	if (failures) {
		fprintf(stderr, "test_sddm: %d failed\n", failures);
		return 1;
	}
	puts("test_sddm: ok");
	return 0;
}
