/* tests for src/keys.c: reading, editing and writing pdwm's keys file */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "keys.h"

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
STREQ(const char *a, const char *b)
{
	return a && b && !strcmp(a, b);
}

/* the layout pdwm ships in pdwmc/keys: one entry per line, comments allowed */
static const char shipped[] =
	"/* my keys */\n"
	"static const struct Key keys[] = {\n"
	"    /* sound */\n"
	"    { Win,           XK_F4,      spawn,      SHCMD(\"pavucontrol; kill -44 $(pidof dwmblocks)\") },\n"
	"    { Win,           XK_0,       view,       {.ui = ~0 } },\n"
	"    { Alt,          XK_1,       setlayout,  {.v = &layouts[0]} }, /* tile */\n"
	"    { Win|Alt,   XK_p,       spawn,      SHCMD(MAKETERM(TERMINAL, \" -e htop\")) },\n"
	"    { Win|Shift, XK_a,       spawn,          {.v = dmenucmd } },\n"
	"    { 0, XK_AudioMute,          spawn,      SHCMD(\"pamixer -t\") },\n"
	"    { Mod4Mask|Mod3Mask, XK_x, killclient, {0} },\n"
	"    // last one\n"
	"};\n";

/* the layout pdwmc -b writes: everything on one line, "Win | Alt" with spaces */
static const char from_pdwmc[] =
	"static const struct Key keys[] = {{Win, XK_F5, spawn, SHCMD(\"pOS-displayselect\")}, "
	"{Win | Alt, XK_p, spawn, SHCMD(MAKETERM(TERMINAL, \" -e htop\"))}, "
	"{Win, XK_q, killclient, {0}}, {0, XK_AudioPrev, spawn, SHCMD(\"mpc prev\")}};\n";

static void
test_shipped(void)
{
	struct keys k;
	char *err = NULL, *cmd = NULL, *s;

	CHECK(keys_parse(&k, shipped, &err) == 0);
	if (err) {
		fprintf(stderr, "parse: %s\n", err);
		free(err);
		return;
	}
	CHECK(k.len == 7);
	CHECK(STREQ(k.head, "/* my keys */\nstatic const struct Key keys[] = {"));
	CHECK(STREQ(k.tail, "};\n"));
	CHECK(STREQ(k.binds[0].comment, "/* sound */"));
	CHECK(STREQ(k.binds[2].trail, "/* tile */"));
	CHECK(k.binds[3].comment == NULL);
	CHECK(STREQ(k.end_comment, "// last one"));

	CHECK(k.binds[0].mods == KEY_MOD_WIN);
	CHECK(STREQ(k.binds[0].keysym, "XK_F4"));
	CHECK(keys_action(&k.binds[0], &cmd) == KEY_ACTION_COMMAND);
	CHECK(STREQ(cmd, "pavucontrol; kill -44 $(pidof dwmblocks)"));
	free(cmd);

	CHECK(keys_action(&k.binds[1], &cmd) == KEY_ACTION_FUNCTION && !cmd);
	CHECK(STREQ(k.binds[1].arg, "{.ui = ~0 }"));
	CHECK(STREQ(k.binds[2].arg, "{.v = &layouts[0]}"));

	CHECK(k.binds[3].mods == (KEY_MOD_WIN | KEY_MOD_ALT));
	CHECK(keys_action(&k.binds[3], &cmd) == KEY_ACTION_TERMINAL);
	CHECK(STREQ(cmd, "htop"));
	free(cmd);

	/* spawn without SHCMD is a plain function call */
	CHECK(keys_action(&k.binds[4], &cmd) == KEY_ACTION_FUNCTION);
	CHECK(k.binds[5].mods == 0 && STREQ(k.binds[5].keysym, "XK_AudioMute"));

	/* an unknown modifier word is kept */
	CHECK(k.binds[6].mods == KEY_MOD_WIN && STREQ(k.binds[6].mods_extra, "Mod3Mask"));

	s = keys_shortcut_label(&k.binds[4]);
	CHECK(STREQ(s, "Win + Shift + A"));
	free(s);
	s = keys_shortcut_label(&k.binds[6]);
	CHECK(STREQ(s, "Win + Mod3Mask + X"));
	free(s);
	k.binds[6].mods |= KEY_MOD_CONTROL;
	free(k.binds[6].keysym);
	k.binds[6].keysym = strdup("XK_Return");
	s = keys_shortcut_label(&k.binds[6]);
	CHECK(STREQ(s, "Win + Ctrl + Mod3Mask + Enter"));
	free(s);
	keys_free(&k);
}

static void
test_pdwmc_layout(void)
{
	struct keys k;
	char *err = NULL, *cmd = NULL;

	CHECK(keys_parse(&k, from_pdwmc, &err) == 0);
	free(err);
	CHECK(k.len == 4);
	CHECK(k.binds[1].mods == (KEY_MOD_WIN | KEY_MOD_ALT) && !k.binds[1].mods_extra);
	CHECK(keys_action(&k.binds[1], &cmd) == KEY_ACTION_TERMINAL && STREQ(cmd, "htop"));
	free(cmd);
	CHECK(STREQ(k.binds[2].func, "killclient") && STREQ(k.binds[2].arg, "{0}"));
	CHECK(STREQ(k.tail, "};\n"));
	keys_free(&k);
}

/* format, parse again and compare */
static void
test_roundtrip(void)
{
	struct keys a, b;
	char *err = NULL, *text, *text2;
	size_t i;

	CHECK(keys_parse(&a, shipped, &err) == 0);
	free(err);
	text = keys_format(&a);
	CHECK(keys_parse(&b, text, &err) == 0);
	free(err);
	CHECK(a.len == b.len);
	for (i = 0; i < a.len && i < b.len; i++) {
		CHECK(a.binds[i].mods == b.binds[i].mods);
		CHECK(STREQ(a.binds[i].keysym, b.binds[i].keysym));
		CHECK(STREQ(a.binds[i].func, b.binds[i].func));
		CHECK(STREQ(a.binds[i].arg, b.binds[i].arg));
	}
	CHECK(STREQ(b.binds[0].comment, "/* sound */"));
	CHECK(STREQ(b.binds[2].trail, "/* tile */"));
	CHECK(STREQ(b.end_comment, "// last one"));
	/* a second pass does not change anything */
	text2 = keys_format(&b);
	CHECK(STREQ(text, text2));
	CHECK(strstr(text, "    { Win|Alt,      XK_p,                  spawn,") != NULL);
	CHECK(strstr(text, "    { 0,            XK_AudioMute,") != NULL);
	free(text);
	free(text2);
	keys_free(&a);
	keys_free(&b);
}

static void
test_edit(void)
{
	struct keys k, again;
	char *err = NULL, *cmd = NULL, *text;
	size_t i;

	CHECK(keys_parse(&k, from_pdwmc, &err) == 0);
	free(err);

	keys_set_command(&k.binds[0], "notify-send \"hi, there\" \\o/", 0);
	CHECK(STREQ(k.binds[0].arg, "SHCMD(\"notify-send \\\"hi, there\\\" \\\\o/\")"));
	CHECK(keys_action(&k.binds[0], &cmd) == KEY_ACTION_COMMAND);
	CHECK(STREQ(cmd, "notify-send \"hi, there\" \\o/"));
	free(cmd);

	keys_set_command(&k.binds[2], "lf", 1);
	CHECK(STREQ(k.binds[2].func, "spawn"));
	CHECK(STREQ(k.binds[2].arg, "SHCMD(MAKETERM(TERMINAL, \" -e lf\"))"));

	keys_set_function(&k.binds[3], "togglebar", "");
	CHECK(STREQ(k.binds[3].arg, "{0}"));

	i = keys_add(&k);
	CHECK(i == 4 && k.len == 5);
	CHECK(keys_action(&k.binds[i], &cmd) == KEY_ACTION_COMMAND && STREQ(cmd, ""));
	free(cmd);
	CHECK(keys_clash(&k, i) == -1); /* no key yet */
	free(k.binds[i].keysym);
	k.binds[i].keysym = strdup("XK_q");
	k.binds[i].mods = KEY_MOD_WIN;
	CHECK(keys_clash(&k, i) == 2);
	CHECK(keys_clash(&k, 2) == 4);
	k.binds[i].mods |= KEY_MOD_SHIFT;
	CHECK(keys_clash(&k, i) == -1);

	keys_remove(&k, 1);
	CHECK(k.len == 4 && STREQ(k.binds[1].keysym, "XK_q"));

	text = keys_format(&k);
	CHECK(keys_parse(&again, text, &err) == 0);
	free(err);
	CHECK(again.len == 4);
	CHECK(keys_action(&again.binds[0], &cmd) == KEY_ACTION_COMMAND);
	CHECK(STREQ(cmd, "notify-send \"hi, there\" \\o/"));
	free(cmd);
	free(text);
	keys_free(&again);
	keys_free(&k);
}

static void
test_names(void)
{
	char *s;
	size_t n;
	const struct key_builtin *all = keys_builtins(&n), *b;

	s = keys_keysym_for_name("a");
	CHECK(STREQ(s, "XK_a"));
	free(s);
	s = keys_keysym_for_name("XF86AudioMute");
	CHECK(STREQ(s, "XK_AudioMute"));
	free(s);
	s = keys_keysym_for_name("XF86Calculator");
	CHECK(STREQ(s, "XF86XK_Calculator"));
	free(s);
	CHECK(STREQ(keys_key_name("XK_Return"), "Return"));
	CHECK(STREQ(keys_key_name("XF86XK_Calculator"), "Calculator"));

	s = keys_mods_string(KEY_MOD_SHIFT | KEY_MOD_WIN, NULL);
	CHECK(STREQ(s, "Win|Shift"));
	free(s);
	s = keys_mods_string(0, NULL);
	CHECK(STREQ(s, "0"));
	free(s);

	CHECK(n == 6 + 45 && all[0].keysym);
	b = keys_builtin_clash(KEY_MOD_WIN | KEY_MOD_SHIFT, NULL, "XK_3");
	CHECK(b && STREQ(b->what, "Move window to tag 3"));
	CHECK(keys_builtin_clash(KEY_MOD_WIN, NULL, "XK_j") != NULL);
	CHECK(keys_builtin_clash(KEY_MOD_ALT, NULL, "XK_1") == NULL);
	CHECK(keys_builtin_clash(KEY_MOD_WIN, "Mod3Mask", "XK_1") == NULL);
}

static void
test_errors(void)
{
	struct keys k;
	char *err = NULL;

	CHECK(keys_parse(&k, "int x = 1;\n", &err) == -1 && err);
	free(err);
	CHECK(keys_parse(&k, "static const struct Key keys[] = {\n  { Win, XK_a, spawn },\n};\n",
			 &err) == -1);
	CHECK(err && strstr(err, "line 2") && strstr(err, "3 fields"));
	free(err);
	CHECK(keys_parse(&k, "static const struct Key keys[] = {\n  { Win, XK_a, spawn, {0} },\n",
			 &err) == -1 && err);
	free(err);
	CHECK(keys_parse(&k, "static const struct Key keys[] = {\n#if 1\n};\n", &err) == -1);
	CHECK(err && strstr(err, "preprocessor"));
	free(err);
	/* an empty list is fine */
	CHECK(keys_parse(&k, "static const struct Key keys[] = {};\n", &err) == 0 && k.len == 0);
	free(err);
	keys_free(&k);
}

static void
test_save(void)
{
	char dir[] = "/tmp/test_keys.XXXXXX", path[256], bak[256], buf[4096];
	struct keys k;
	char *err = NULL;
	FILE *f;
	size_t n;

	if (!mkdtemp(dir)) {
		CHECK(0);
		return;
	}
	snprintf(path, sizeof(path), "%s/keys", dir);
	snprintf(bak, sizeof(bak), "%s/keys.bak", dir);
	f = fopen(path, "w");
	fputs(from_pdwmc, f);
	fclose(f);

	CHECK(keys_load(&k, path, &err) == 0);
	free(err);
	CHECK(STREQ(k.path, path));
	keys_remove(&k, 0);
	CHECK(keys_save_to(&k, path) == 0);

	f = fopen(bak, "r");
	CHECK(f != NULL);
	if (f) {
		n = fread(buf, 1, sizeof(buf) - 1, f);
		buf[n] = '\0';
		fclose(f);
		CHECK(STREQ(buf, from_pdwmc));
	}
	keys_free(&k);
	CHECK(keys_load(&k, path, &err) == 0 && k.len == 3);
	free(err);
	keys_free(&k);

	CHECK(keys_load(&k, "/nonexistent/keys", &err) == -1 && err);
	free(err);

	unlink(path);
	unlink(bak);
	rmdir(dir);
}

int
main(void)
{
	test_shipped();
	test_pdwmc_layout();
	test_roundtrip();
	test_edit();
	test_names();
	test_errors();
	test_save();
	if (failures) {
		fprintf(stderr, "test_keys: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_keys: ok");
	return 0;
}
