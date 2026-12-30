/* tests for src/plymouth.c: theme folders, plymouthd.conf, mkinitcpio hooks, the boot check */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "plymouth.h"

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

/* frees got after comparing it with want (NULL = not set) */
static int
is(char *got, const char *want)
{
	int ok = want ? str_eq(got, want) : got == NULL;

	if (!ok)
		fprintf(stderr, "  got %s, want %s\n", got ? got : "(null)",
			want ? want : "(null)");
	free(got);
	return ok;
}

static char tmpdir[] = "/tmp/test_plymouth.XXXXXX";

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
	char *p = tpath(rel), cmd[4096], *s;
	FILE *f;

	snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", p);
	s = strrchr(cmd, '/');
	strcpy(s, "'");
	if (system(cmd) != 0)
		abort();
	f = fopen(p, "w");
	if (!f)
		abort();
	fputs(text, f);
	fclose(f);
	free(p);
}

static int
ends_with(const char *s, const char *tail)
{
	size_t a = s ? strlen(s) : 0, b = strlen(tail);

	return s && a >= b && !strcmp(s + a - b, tail);
}

static void
test_ini(void)
{
	static const char text[] =
		"# comment\n"
		"[Plymouth Theme]\n"
		"Name = Vortex Plymouth Theme  \n"
		"Name[tr]=Girdap\n"
		"ModuleName=script\r\n"
		"\n"
		"[script]\n"
		"ImageDir=/usr/share/plymouth/themes/vortex\n"
		"Name=not this one\n"
		"[Daemon]\n"
		"Theme=spinner\n"
		"; other comment\n"
		"Theme=vortex\n";

	CHECK(is(ply_ini_get(text, "Plymouth Theme", "Name"), "Vortex Plymouth Theme"));
	CHECK(is(ply_ini_get(text, "Plymouth Theme", "ModuleName"), "script"));
	CHECK(is(ply_ini_get(text, "script", "ImageDir"), "/usr/share/plymouth/themes/vortex"));
	CHECK(is(ply_ini_get(text, "Daemon", "Theme"), "vortex"));   /* the last one wins */
	CHECK(is(ply_ini_get(text, "Daemon", "ShowDelay"), NULL));
	CHECK(is(ply_ini_get(text, "Missing", "Theme"), NULL));
	CHECK(is(ply_ini_get(text, "Plymouth", "Name"), NULL));      /* not a prefix match */
	CHECK(is(ply_ini_get(NULL, "Daemon", "Theme"), NULL));
}

static void
test_ids(void)
{
	CHECK(ply_id_ok("vortex"));
	CHECK(ply_id_ok("phyOS-cyanide_2.1+x"));
	CHECK(!ply_id_ok(""));
	CHECK(!ply_id_ok(NULL));
	CHECK(!ply_id_ok(".."));
	CHECK(!ply_id_ok(".hidden"));
	CHECK(!ply_id_ok("-R"));
	CHECK(!ply_id_ok("a b"));
	CHECK(!ply_id_ok("a/b"));
	CHECK(!ply_id_ok("a;rm"));
	CHECK(!ply_id_ok("$(x)"));
}

static void
test_themes(void)
{
	struct ply_themes t;
	char *dir = tpath("themes"), *imgdir = tpath("images");
	char conf[4096];
	int i;

	snprintf(conf, sizeof conf,
		 "[Plymouth Theme]\nName=Vortex\nDescription=phyOS logo\nModuleName=script\n"
		 "[script]\nImageDir=%s\nScriptFile=x.script\n", imgdir);
	put("themes/vortex/vortex.plymouth", conf);
	put("images/bg.png", "x");
	put("images/logo.png", "x");
	put("themes/spinner/spinner.plymouth",
	    "[Plymouth Theme]\nName=Spinner\nModuleName=two-step\n"
	    "[two-step]\nImageDir=/nonexistent\n");
	put("themes/spinner/watermark.png", "x");
	put("themes/spinner/background-tile.png", "x");
	put("themes/spinner/preview.png", "x");
	put("themes/details/details.plymouth", "[Plymouth Theme]\nModuleName=details\n");
	put("themes/broken/other.plymouth", "[Plymouth Theme]\nName=Broken\n");   /* wrong name */
	put("themes/.hidden/.hidden.plymouth", "[Plymouth Theme]\nName=Hidden\n");
	put("themes/README", "not a theme");

	ply_themes_load(&t, dir);
	CHECK(t.n == 3);
	CHECK(t.n == 3 && str_eq(t.v[0].id, "details") && str_eq(t.v[1].id, "spinner") &&
	      str_eq(t.v[2].id, "vortex"));
	i = ply_themes_find(&t, "vortex");
	CHECK(i == 2);
	if (i == 2) {
		CHECK(str_eq(t.v[i].name, "Vortex"));
		CHECK(str_eq(t.v[i].description, "phyOS logo"));
		CHECK(str_eq(t.v[i].module, "script"));
		CHECK(t.v[i].preview == NULL);
		CHECK(ends_with(t.v[i].background, "/images/bg.png"));
		CHECK(ends_with(t.v[i].logo, "/images/logo.png"));
	}
	i = ply_themes_find(&t, "spinner");
	if (i >= 0) {
		CHECK(ends_with(t.v[i].preview, "/spinner/preview.png"));
		CHECK(ends_with(t.v[i].background, "/spinner/background-tile.png"));
		CHECK(ends_with(t.v[i].logo, "/spinner/watermark.png"));
		CHECK(t.v[i].description == NULL);
	}
	i = ply_themes_find(&t, "details");
	if (i >= 0) {
		CHECK(str_eq(t.v[i].name, "details"));   /* no Name= falls back to the id */
		CHECK(!t.v[i].background && !t.v[i].logo && !t.v[i].preview);
	}
	CHECK(ply_themes_find(&t, "broken") == -1);
	CHECK(ply_themes_find(&t, NULL) == -1);
	ply_themes_free(&t);
	CHECK(t.n == 0 && t.v == NULL);

	ply_themes_load(&t, "/nonexistent/themes");
	CHECK(t.n == 0);
	ply_themes_free(&t);
	free(dir);
	free(imgdir);
}

static void
test_current(void)
{
	char *conf = tpath("etc/plymouthd.conf"), *def = tpath("share/plymouthd.defaults");

	put("share/plymouthd.defaults", "[Daemon]\nTheme=spinner\nShowDelay=0\n");
	CHECK(is(ply_current_theme(conf, def), "spinner"));   /* conf missing */
	put("etc/plymouthd.conf", "# Set your plymouth configuration here.\n[Daemon]\n");
	CHECK(is(ply_current_theme(conf, def), "spinner"));   /* conf sets no theme */
	put("etc/plymouthd.conf", "[Daemon]\nTheme=\n");
	CHECK(is(ply_current_theme(conf, def), "spinner"));   /* empty counts as unset */
	put("etc/plymouthd.conf", "[Daemon]\nTheme=vortex\nShowDelay=0\nDeviceTimeout=5\n");
	CHECK(is(ply_current_theme(conf, def), "vortex"));
	CHECK(is(ply_current_theme(NULL, def), "spinner"));
	CHECK(is(ply_current_theme(NULL, NULL), NULL));
	free(conf);
	free(def);
}

static void
test_hooks(void)
{
	char *conf = tpath("mk/mkinitcpio.conf"), *dd = tpath("mk/conf.d");

	/* the user's own line, in the old quoted form */
	put("mk/mkinitcpio.conf",
	    "MODULES=(nvidia nvidia_modeset nvidia_uvm nvidia_drm)\n"
	    "#HOOKS=(base udev)\n"
	    "HOOKS=\"base udev plymouth phy-ply-encrypt autodetect keyboard keymap consolefont "
	    "modconf block lvm2 filesystems fsck\"\n");
	CHECK(ply_hook_enabled(conf, NULL) == 1);
	put("mk/mkinitcpio.conf",
	    "HOOKS=(base udev autodetect\n"
	    "       # plymouth is off for now\n"
	    "       modconf block filesystems fsck)\n");
	CHECK(ply_hook_enabled(conf, NULL) == 0);
	put("mk/mkinitcpio.conf", "HOOKS=(base systemd sd-plymouth autodetect)\n");
	CHECK(ply_hook_enabled(conf, NULL) == 1);
	put("mk/mkinitcpio.conf", "HOOKS=(base udev plymouth-encrypt)\n");   /* not the hook */
	CHECK(ply_hook_enabled(conf, NULL) == 0);
	put("mk/mkinitcpio.conf", "MODULES=()\n");
	CHECK(ply_hook_enabled(conf, NULL) == -1);
	CHECK(ply_hook_enabled(NULL, NULL) == -1);

	/* drop-ins are read after the main file, in name order */
	put("mk/mkinitcpio.conf", "HOOKS=(base udev filesystems)\n");
	put("mk/conf.d/10-splash.conf", "HOOKS+=(plymouth)\n");
	CHECK(ply_hook_enabled(conf, dd) == 1);
	put("mk/conf.d/20-reset.conf", "HOOKS=(base udev)\n");
	CHECK(ply_hook_enabled(conf, dd) == 0);
	put("mk/conf.d/20-reset.conf.bak", "HOOKS=(base udev plymouth)\n");   /* not .conf */
	put("mk/conf.d/30-again.conf", "HOOKS=('base' 'plymouth')\n");
	CHECK(ply_hook_enabled(conf, dd) == 1);
	free(conf);
	free(dd);
}

static void
test_cmdline(void)
{
	CHECK(ply_cmdline_has_splash("BOOT_IMAGE=/vmlinuz-linux root=/dev/x rw quiet splash\n"));
	CHECK(ply_cmdline_has_splash("splash quiet"));
	CHECK(!ply_cmdline_has_splash("quiet loglevel=3 nosplash"));
	CHECK(!ply_cmdline_has_splash("splash=silent"));
	CHECK(ply_cmdline_has_splash("root=/dev/x rhgb"));
	CHECK(ply_cmdline_has_splash("plymouth.force-splash quiet"));
	CHECK(!ply_cmdline_has_splash("plymouth.force-splashy"));
	CHECK(!ply_cmdline_has_splash(""));
	CHECK(!ply_cmdline_has_splash(NULL));
}

static void
set_mtime(const char *rel, long sec)
{
	char *p = tpath(rel);
	struct timeval tv[2] = { { sec, 0 }, { sec, 0 } };

	if (utimes(p, tv) != 0)
		abort();
	free(p);
}

static void
test_pending(void)
{
	char *conf = tpath("pend/plymouthd.conf"), *boot = tpath("boot");

	put("pend/plymouthd.conf", "[Daemon]\nTheme=vortex\n");
	CHECK(ply_rebuild_pending(conf, boot) == -1);   /* no boot folder */
	put("boot/vmlinuz-linux", "x");
	CHECK(ply_rebuild_pending(conf, boot) == -1);   /* no images */
	put("boot/initramfs-linux.img", "x");
	put("boot/initramfs-linux-fallback.img", "x");
	set_mtime("pend/plymouthd.conf", 2000);
	set_mtime("boot/initramfs-linux.img", 1000);
	set_mtime("boot/initramfs-linux-fallback.img", 1000);
	CHECK(ply_rebuild_pending(conf, boot) == 1);
	set_mtime("boot/initramfs-linux.img", 3000);
	CHECK(ply_rebuild_pending(conf, boot) == 0);
	set_mtime("boot/initramfs-linux.img", 2000);    /* same second counts as rebuilt */
	CHECK(ply_rebuild_pending(conf, boot) == 0);
	CHECK(ply_rebuild_pending("/nonexistent/plymouthd.conf", boot) == -1);
	free(conf);
	free(boot);
}

static void
test_script(void)
{
	const char *s = ply_apply_script();

	CHECK(strstr(s, "plymouth-set-default-theme \"$1\""));
	CHECK(strstr(s, "&& mkinitcpio -P"));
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
	test_ids();
	test_themes();
	test_current();
	test_hooks();
	test_cmdline();
	test_pending();
	test_script();
	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmpdir);
	if (system(cmd) != 0)
		fprintf(stderr, "could not remove %s\n", tmpdir);
	if (failures) {
		fprintf(stderr, "test_plymouth: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_plymouth: ok\n");
	return 0;
}
