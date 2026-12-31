/* tests for src/bar.c: reading, reordering and writing a dwmblocks layout */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bar.h"

static int failures;

#define CHECK(cond)                                                              \
	do {                                                                     \
		if (!(cond)) {                                                   \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__,   \
				__LINE__, #cond);                                \
			failures++;                                              \
		}                                                                \
	} while (0)

static void
put(const char *dir, const char *name, const char *text)
{
	char path[512];
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "w");
	assert(f);
	fputs(text, f);
	fclose(f);
}

static char *
get(const char *dir, const char *name)
{
	static char buf[4096];
	char path[512];
	FILE *f;
	size_t n;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "r");
	if (!f)
		return NULL;
	n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = '\0';
	fclose(f);
	return buf;
}

static void
make_layout(char *dir)
{
	char sdir[512];

	assert(mkdtemp(dir));
	snprintf(sdir, sizeof(sdir), "%s/statusbar", dir);
	assert(mkdir(sdir, 0700) == 0);
	put(sdir, "pOS-clock.cfg", "{\ncmd = \"pOS-clock\";\ninterval = 60;\nsignal = 1;\n}\n");
	put(sdir, "pOS-battery.cfg", "{\ncmd = \"pOS-battery\";\ninterval = 5;\nsignal = 3;\n}\n");
	put(sdir, "pOS-memory.cfg",
	    "# memory\n{\n  cmd = \"pOS-memory\"; // used RAM\n  interval = 10;\n"
	    "  signal = 2;\n}\n");
	put(sdir, "pOS-recording.cfg",
	    "{\ncmd = \"cat /tmp/recordingicon 2>/dev/null\";\ninterval = 0;\nsignal = 9;\n}\n");
	put(sdir, "broken.cfg", "{\ncmd = \"x\";\n}\n");
	put(dir, "dwmblocks.cfg",
	    "blocks = (\n@include \"statusbar/pOS-clock.cfg\",\n"
	    "@include \"statusbar/pOS-memory.cfg\",\n"
	    "@include \"statusbar/gone.cfg\"\n);\n");
}

static void
test_parse_block(void)
{
	char *cmd;
	int interval = -1, signal = -1;

	CHECK(bar_parse_block("{ cmd = \"a \\\"b\\\"\"; interval = 0x10; signal = 4; }",
			      &cmd, &interval, &signal) == 0);
	CHECK(cmd && !strcmp(cmd, "a \"b\""));
	CHECK(interval == 16 && signal == 4);
	free(cmd);

	CHECK(bar_parse_block("{ cmd = \"a\"; signal = 4; }", &cmd, &interval, &signal) != 0);
	CHECK(cmd == NULL);
	CHECK(bar_parse_block("{ cmd = \"unterminated; interval = 1; signal = 1; }", &cmd,
			      &interval, &signal) != 0);
}

static void
test_format_round_trip(void)
{
	struct bar_block b = { .name = "x", .cmd = "echo \"hi\" \\ there", .interval = 7,
			       .signal = 12 };
	char *text = bar_format_block(&b), *cmd;
	int interval, signal;

	CHECK(bar_parse_block(text, &cmd, &interval, &signal) == 0);
	CHECK(cmd && !strcmp(cmd, b.cmd));
	CHECK(interval == 7 && signal == 12);
	free(cmd);
	free(text);
}

static void
test_load(void)
{
	char dir[] = "/tmp/physettings-test-XXXXXX";
	struct bar bar;

	make_layout(dir);
	CHECK(bar_load(&bar, dir) == 0);
	CHECK(bar.len == 4); /* broken.cfg is skipped */
	CHECK(!strcmp(bar.blocks[0].name, "pOS-clock") && bar.blocks[0].active);
	CHECK(!strcmp(bar.blocks[1].name, "pOS-memory") && bar.blocks[1].active);
	CHECK(!strcmp(bar.blocks[1].cmd, "pOS-memory"));
	CHECK(!bar.blocks[2].active && !bar.blocks[3].active);
	CHECK(!strcmp(bar.blocks[2].name, "pOS-battery"));
	CHECK(bar.nmissing == 1 && !strcmp(bar.missing[0], "statusbar/gone.cfg"));
	CHECK(!bar.has_inline);
	CHECK(bar_signal_clash(&bar, 0, 2) == 1);
	CHECK(bar_signal_clash(&bar, 1, 2) == -1);
	CHECK(bar_signal_clash(&bar, 0, 3) == -1); /* battery is not active */
	CHECK(bar_signal_clash(&bar, 0, 0) == -1);
	bar_free(&bar);
}

static void
test_move(void)
{
	struct bar_block b[4] = { { .name = "a" }, { .name = "b" }, { .name = "c" },
				  { .name = "d" } };
	struct bar bar = { .blocks = b, .len = 4 };

	bar_move(&bar, 0, 2);
	CHECK(!strcmp(b[0].name, "b") && !strcmp(b[1].name, "c") && !strcmp(b[2].name, "a"));
	bar_move(&bar, 3, 0);
	CHECK(!strcmp(b[0].name, "d") && !strcmp(b[1].name, "b") && !strcmp(b[3].name, "a"));
	bar_move(&bar, 1, 9); /* out of range: nothing happens */
	CHECK(!strcmp(b[1].name, "b"));
}

static void
test_set_active(void)
{
	char dir[] = "/tmp/physettings-test-XXXXXX";
	struct bar bar;
	size_t i;

	make_layout(dir);
	CHECK(bar_load(&bar, dir) == 0);
	/* clock, memory | battery, recording */
	CHECK(bar_active_count(&bar) == 2);
	i = bar_set_active(&bar, 3, 1);
	CHECK(i == 2 && !strcmp(bar.blocks[2].name, "pOS-recording"));
	CHECK(bar_active_count(&bar) == 3);
	i = bar_set_active(&bar, 0, 0); /* clock off: sorts after battery */
	CHECK(bar_active_count(&bar) == 2);
	CHECK(!strcmp(bar.blocks[0].name, "pOS-memory"));
	CHECK(!strcmp(bar.blocks[1].name, "pOS-recording"));
	CHECK(!strcmp(bar.blocks[2].name, "pOS-battery"));
	CHECK(i == 3 && !strcmp(bar.blocks[3].name, "pOS-clock"));
	i = bar_set_active(&bar, 1, 0); /* recording off: sorts after clock */
	CHECK(i == 3 && !strcmp(bar.blocks[3].name, "pOS-recording"));
	CHECK(!strcmp(bar.blocks[1].name, "pOS-battery"));
	CHECK(bar_set_active(&bar, 0, 1) == 0); /* already on: nothing moves */
	bar_free(&bar);
}

static void
test_save(void)
{
	char dir[] = "/tmp/physettings-test-XXXXXX", sdir[512];
	struct bar bar;
	const char *text;

	make_layout(dir);
	CHECK(bar_load(&bar, dir) == 0);
	/* battery on, at the front; memory off; clock gets a new interval */
	bar.blocks[2].active = 1;
	bar_move(&bar, 2, 0);
	bar.blocks[2].active = 0;
	bar.blocks[1].interval = 30;
	bar.blocks[1].dirty = 1;
	CHECK(bar_save(&bar) == 0);
	CHECK(bar.nmissing == 0);

	text = get(dir, "dwmblocks.cfg");
	CHECK(text && !strcmp(text, "blocks = (\n@include \"statusbar/pOS-battery.cfg\",\n"
				    "@include \"statusbar/pOS-clock.cfg\"\n);\n"));
	text = get(dir, "dwmblocks.cfg.bak");
	CHECK(text && strstr(text, "gone.cfg"));
	snprintf(sdir, sizeof(sdir), "%s/statusbar", dir);
	text = get(sdir, "pOS-clock.cfg");
	CHECK(text && strstr(text, "interval = 30;"));
	text = get(sdir, "pOS-memory.cfg");
	CHECK(text && strstr(text, "// used RAM")); /* untouched block keeps its comments */
	bar_free(&bar);

	/* reload sees the saved order */
	CHECK(bar_load(&bar, dir) == 0);
	CHECK(!strcmp(bar.blocks[0].name, "pOS-battery") && bar.blocks[0].active);
	CHECK(!strcmp(bar.blocks[1].name, "pOS-clock") && bar.blocks[1].interval == 30);
	CHECK(!bar.blocks[2].active);

	/* nothing active still writes a valid, empty list */
	bar.blocks[0].active = bar.blocks[1].active = 0;
	CHECK(bar_save(&bar) == 0);
	text = get(dir, "dwmblocks.cfg");
	CHECK(text && !strcmp(text, "blocks = (\n);\n"));
	bar_free(&bar);
}

static void
test_inline_and_missing_dir(void)
{
	char dir[] = "/tmp/physettings-test-XXXXXX";
	struct bar bar;

	make_layout(dir);
	put(dir, "dwmblocks.cfg",
	    "blocks = (\n{ cmd = \"date\"; interval = 1; signal = 0; },\n"
	    "@include \"statusbar/pOS-clock.cfg\"\n);\n");
	CHECK(bar_load(&bar, dir) == 0);
	CHECK(bar.has_inline);
	CHECK(bar.blocks[0].active && !strcmp(bar.blocks[0].name, "pOS-clock"));
	bar_free(&bar);

	setenv("PHYOS_DWMBLOCKS_SYSTEM_DIR", "/nonexistent/system", 1);
	CHECK(bar_load(&bar, "/nonexistent/physettings") == -1);
}

/* blocks shipped in the system folder are listed and copied to the user's when on */
static void
test_system_blocks(void)
{
	char sys[] = "/tmp/physettings-sys-XXXXXX", dir[] = "/tmp/physettings-test-XXXXXX";
	char ssub[512], fresh[600], path[700];
	struct bar bar;
	long gpu;
	size_t i;
	char *text;

	make_layout(sys);
	snprintf(ssub, sizeof(ssub), "%s/statusbar", sys);
	put(ssub, "pOS-clock.cfg", "{ cmd = \"pOS-clock\"; interval = 60; signal = 1; }\n");
	put(ssub, "pOS-gpu.cfg", "{ cmd = \"pOS-gpu\"; interval = 5; signal = 12; }\n");
	put(ssub, "pOS-odd.cfg", "{ cmd = \"pOS-odd\"; interval = 5; signal = 0; }\n");
	setenv("PHYOS_DWMBLOCKS_SYSTEM_DIR", sys, 1);

	make_layout(dir);
	put(dir, "statusbar/pOS-clock.cfg", "{ cmd = \"pOS-clock\"; interval = 30; signal = 1; }\n");
	put(dir, "statusbar/pOS-odd.cfg", "my own odd file\n"); /* does not parse */
	put(dir, "dwmblocks.cfg",
	    "blocks = (\n@include \"statusbar/pOS-clock.cfg\",\n"
	    "@include \"statusbar/pOS-gpu.cfg\"\n);\n");
	CHECK(bar_load(&bar, dir) == 0);
	CHECK(bar.len == 5); /* the user's four + pOS-gpu; pOS-odd and broken stay the user's */
	CHECK(bar.nmissing == 0);
	CHECK(!strcmp(bar.blocks[0].name, "pOS-clock") && bar.blocks[0].interval == 30 &&
	      !bar.blocks[0].system && bar.blocks[0].active);
	gpu = -1;
	for (i = 0; i < bar.len; i++)
		if (!strcmp(bar.blocks[i].name, "pOS-gpu"))
			gpu = (long)i;
	CHECK(gpu >= 0 && bar.blocks[gpu].system && bar.blocks[gpu].active);
	CHECK(get(dir, "statusbar/pOS-gpu.cfg") == NULL);
	CHECK(bar_save(&bar) == 0);
	text = get(dir, "statusbar/pOS-gpu.cfg");
	CHECK(text && strstr(text, "pOS-gpu") && strstr(text, "signal = 12;"));
	text = get(dir, "statusbar/pOS-odd.cfg");
	CHECK(text && !strcmp(text, "my own odd file\n"));
	bar_free(&bar);

	/* a fresh home: no folder of its own at all */
	snprintf(fresh, sizeof(fresh), "%s/home/.config/phyos/dwmblocks", dir);
	CHECK(bar_load(&bar, fresh) == 0);
	CHECK(bar.len == 6 && bar_active_count(&bar) == 0);
	for (i = 0; i < bar.len; i++)
		if (!strcmp(bar.blocks[i].name, "pOS-clock"))
			bar_set_active(&bar, i, 1);
	CHECK(bar_save(&bar) == 0);
	snprintf(path, sizeof(path), "%s/statusbar", fresh);
	text = get(path, "pOS-clock.cfg");
	CHECK(text && strstr(text, "interval = 60;"));
	CHECK(get(path, "pOS-gpu.cfg") == NULL); /* only blocks that are on are copied */
	text = get(fresh, "dwmblocks.cfg");
	CHECK(text && strstr(text, "@include \"statusbar/pOS-clock.cfg\""));
	bar_free(&bar);
	setenv("PHYOS_DWMBLOCKS_SYSTEM_DIR", "/nonexistent/system", 1);
}

int
main(void)
{
	/* the PC running the tests may have phyOS's own block files */
	setenv("PHYOS_DWMBLOCKS_SYSTEM_DIR", "/nonexistent/system", 1);
	test_parse_block();
	test_format_round_trip();
	test_load();
	test_move();
	test_set_active();
	test_save();
	test_inline_and_missing_dir();
	test_system_blocks();
	if (failures) {
		fprintf(stderr, "test_bar: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_bar: ok\n");
	return 0;
}
