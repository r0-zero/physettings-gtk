/* tests for src/ardai_watch.c */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ardai_watch.h"
#include "conffile.h"

static int failures;

#define CHECK(cond)                                                              \
	do {                                                                     \
		if (!(cond)) {                                                   \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__,   \
				__LINE__, #cond);                                \
			failures++;                                              \
		}                                                                \
	} while (0)

#define CHECK_TEXT(got, want)                                                    \
	do {                                                                     \
		if (strcmp((got), (want))) {                                     \
			fprintf(stderr, "%s:%d: text differs\n--- got\n%s--- want\n%s---\n", \
				__FILE__, __LINE__, (got), (want));              \
			failures++;                                              \
		}                                                                \
	} while (0)

static const char sample[] =
	"# ardai settings\n"
	"backend=claude\n"
	"watch_unit=ardai-llm.service auto   # restart without asking\n"
	"watch_unit=picom\n"
	"# watch_unit=dunst auto\n"
	"watch_unit=ardai-sync # ardaid reads \"#\" as the flag and skips this\n"
	"watch_unit=-bad\n"
	"watch_interval=3\n"
	"watch_interval=30\n"
	"claude_model=opus\n";

static void
test_names(void)
{
	char out[128];

	CHECK(ardai_watch_valid_name("ardai-llm.service"));
	CHECK(ardai_watch_valid_name("getty@tty1.service"));
	CHECK(!ardai_watch_valid_name("-x"));
	CHECK(!ardai_watch_valid_name("a b"));
	CHECK(!ardai_watch_valid_name("a;rm"));
	CHECK(!ardai_watch_valid_name(""));
	CHECK(ardai_watch_normalize("picom", out, sizeof out) == 0);
	CHECK(!strcmp(out, "picom.service"));
	CHECK(ardai_watch_normalize("backup.timer", out, sizeof out) == 0);
	CHECK(!strcmp(out, "backup.timer"));
	CHECK(ardai_watch_normalize("bad name", out, sizeof out) == -1);
}

static void
test_parse(void)
{
	struct ardai_watch w;

	ardai_watch_parse(&w, sample);
	CHECK(w.n == 3);
	CHECK(!strcmp(w.units[0].name, "ardai-llm.service") && w.units[0].auto_restart &&
	      w.units[0].enabled && w.units[0].line == 2);
	CHECK(!strcmp(w.units[1].name, "picom.service") && !w.units[1].auto_restart &&
	      w.units[1].enabled);
	CHECK(!strcmp(w.units[2].name, "dunst.service") && w.units[2].auto_restart &&
	      !w.units[2].enabled);
	CHECK(w.bad_lines == 3); /* ardai-sync with "#", -bad, interval 3 */
	CHECK(w.interval == 30 && w.interval_line == 8);
	CHECK(w.max_restarts == ARDAI_WATCH_RESTARTS_DEFAULT && w.max_line == -1);
	CHECK(ardai_watch_enabled_count(&w) == 2);
	CHECK(!ardai_watch_has_changes(&w));
	ardai_watch_free(&w);

	ardai_watch_parse(&w, "");
	CHECK(w.n == 0 && w.interval == ARDAI_WATCH_INTERVAL_DEFAULT);
	CHECK(!ardai_watch_has_changes(&w));
	ardai_watch_free(&w);
}

static void
test_edit(void)
{
	struct ardai_watch w;
	char *out;

	ardai_watch_parse(&w, sample);
	ardai_watch_set_enabled(&w, 2, 1);      /* dunst on */
	ardai_watch_set_auto(&w, 1, 1);         /* picom auto */
	ardai_watch_remove(&w, 0);              /* ardai-llm gone */
	CHECK(ardai_watch_add(&w, "picom", 0) == -3);
	CHECK(ardai_watch_add(&w, "x y", 0) == -1);
	CHECK(ardai_watch_add(&w, "redshift", 0) == 2);
	ardai_watch_set_interval(&w, 2);
	CHECK(w.interval == ARDAI_WATCH_INTERVAL_MIN);
	ardai_watch_set_max_restarts(&w, 5);
	out = ardai_watch_render(&w);
	CHECK_TEXT(out, "# ardai settings\n"
			"backend=claude\n"
			"watch_unit=picom.service auto\n"
			"watch_unit=dunst.service auto\n"
			"watch_unit=ardai-sync # ardaid reads \"#\" as the flag and skips this\n"
			"watch_unit=-bad\n"
			"watch_interval=3\n"
			"watch_interval=5\n"
			"watch_unit=redshift.service\n"
			"watch_max_restarts=5\n"
			"claude_model=opus\n");
	CHECK(ardai_watch_has_changes(&w));
	free(out);

	/* setting a value back to what was loaded gives the same text again */
	ardai_watch_free(&w);
	ardai_watch_parse(&w, sample);
	ardai_watch_set_auto(&w, 0, 0);
	ardai_watch_set_auto(&w, 0, 1);
	ardai_watch_set_interval(&w, 45);
	ardai_watch_set_interval(&w, 30);
	CHECK(!ardai_watch_has_changes(&w));
	ardai_watch_free(&w);

	/* a file with no watch lines and no newline at the end */
	ardai_watch_parse(&w, "backend=claude");
	CHECK(ardai_watch_add(&w, "picom.service", 1) == 0);
	out = ardai_watch_render(&w);
	CHECK_TEXT(out, "backend=claude\n"
			"\n"
			"# Service watchdog: restarts these user services when they fail "
			"(\"auto\": without asking)\n"
			"watch_unit=picom.service auto\n");
	free(out);
	ardai_watch_free(&w);

	/* the last watch line has no newline */
	ardai_watch_parse(&w, "watch_unit=picom");
	ardai_watch_add(&w, "dunst", 0);
	out = ardai_watch_render(&w);
	CHECK_TEXT(out, "watch_unit=picom\nwatch_unit=dunst.service\n");
	free(out);
	ardai_watch_free(&w);

	/* the list holds 16 units */
	ardai_watch_parse(&w, "");
	for (int i = 0; i < ARDAI_WATCH_MAX; i++) {
		char name[32];

		snprintf(name, sizeof name, "u%d", i);
		CHECK(ardai_watch_add(&w, name, 0) == i);
	}
	CHECK(ardai_watch_add(&w, "one-more", 0) == -2);
	ardai_watch_free(&w);
}

static void
test_save(void)
{
	char dir[] = "/tmp/test_ardai_watch.XXXXXX", path[256], bak[300], *text;
	struct ardai_watch w;
	struct stat st;

	CHECK(mkdtemp(dir) != NULL);
	snprintf(path, sizeof path, "%s/phyos/ardai/ardai.conf", dir);
	snprintf(bak, sizeof bak, "%s.bak", path);

	CHECK(ardai_watch_load(&w, path) == -1 && errno == ENOENT);
	ardai_watch_parse(&w, "");
	w.path = strdup(path);
	ardai_watch_add(&w, "picom", 0);
	CHECK(ardai_watch_save(&w) == 0);
	CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
	CHECK(access(bak, F_OK) != 0); /* nothing to keep the first time */
	CHECK(w.n == 1 && w.units[0].line >= 0 && !ardai_watch_has_changes(&w));
	ardai_watch_free(&w);

	chmod(path, 0640);
	CHECK(ardai_watch_load(&w, path) == 0);
	ardai_watch_set_auto(&w, 0, 1);
	CHECK(ardai_watch_save(&w) == 0);
	CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0640);
	text = conffile_read(bak);
	CHECK(text && strstr(text, "watch_unit=picom.service\n"));
	free(text);
	text = conffile_read(path);
	CHECK(text && strstr(text, "watch_unit=picom.service auto\n"));
	free(text);
	ardai_watch_free(&w);

	unlink(path);
	unlink(bak);
}

static void
test_default_path(void)
{
	char *p;

	setenv("XDG_CONFIG_HOME", "/x/cfg", 1);
	p = ardai_conf_default_path();
	CHECK(p && !strcmp(p, "/x/cfg/phyos/ardai/ardai.conf"));
	free(p);
	unsetenv("XDG_CONFIG_HOME");
	setenv("HOME", "/home/u", 1);
	p = ardai_conf_default_path();
	CHECK(p && !strcmp(p, "/home/u/.config/phyos/ardai/ardai.conf"));
	free(p);
}

static void
test_repeated(void)
{
	struct ardai_watch w;
	char *out;

	/* ardaid skips the second picom line; the page leaves it alone too */
	ardai_watch_parse(&w, "watch_unit=picom\nwatch_unit=picom.service auto\n");
	CHECK(w.n == 1 && !w.units[0].auto_restart && w.bad_lines == 1);
	ardai_watch_set_auto(&w, 0, 1);
	out = ardai_watch_render(&w);
	CHECK(!strcmp(out, "watch_unit=picom.service auto\nwatch_unit=picom.service auto\n"));
	free(out);
	ardai_watch_free(&w);
}

static void
test_local_models(void)
{
	char names[4][64];

	CHECK(ardai_conf_local_models("local_model=qwen3 http://127.0.0.1:4000\n"
				      "# local_model=old http://x\n"
				      "local_model = nemotron   https://h:8080  # note\n"
				      "local_model=nourl\n"
				      "local_model=ftp ftp://x\n", names, 4) == 2);
	CHECK(!strcmp(names[0], "qwen3") && !strcmp(names[1], "nemotron"));
	CHECK(ardai_conf_local_models("", names, 4) == 0);
}

int
main(void)
{
	test_local_models();
	test_repeated();
	test_names();
	test_parse();
	test_edit();
	test_save();
	test_default_path();
	if (failures) {
		fprintf(stderr, "test_ardai_watch: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_ardai_watch: ok\n");
	return 0;
}
