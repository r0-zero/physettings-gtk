/* tests for src/rules.c: reading, editing and writing pdwm's window rules file */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rules.h"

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

/* the layout pdwm ships in pdwmc/rules, with comments and a macro added */
static const char shipped[] =
	"/* my rules */\n"
	"static struct Rule rules[] = {\n"
	"{ NULL,       \"pavucontrol\", NULL,             0,            1,           0,         1,         1,         1,         -1 },\n"
	"    /* network */\n"
	"{ NULL,       NULL,           \"nmtui\",         0,            1,           1,         1,         0,         0,         -1 }, /* tui */\n"
	"{ TERMCLASS, NULL, NULL, 1 << 8, 0, 1, 0, 0, 0, 1 },\n"
	"{ \"Fire\" \"fox\", NULL, \"say \\\"hi\\\", \\\\ok\", SPTAG(0), True, False, 0, 0, 0, -1 },\n"
	"};\n";

/* the layout pdwmc -b writes: everything on one line */
static const char from_pdwmc[] =
	"static struct Rule rules[] = {{NULL, \"pavucontrol\", NULL, 0, 1, 0, 1, 1, 1, -1}, "
	"{\"Gimp\", NULL, NULL, (1 << 2) | (1 << 3), 0, 0, 0, 0, 0, -1}};\n";

static void
test_shipped(void)
{
	struct rules r;
	char *err = NULL, *text, *label;
	struct rules again;

	CHECK(rules_parse(&r, shipped, &err) == 0);
	if (err) {
		fprintf(stderr, "parse: %s\n", err);
		free(err);
		return;
	}
	CHECK(r.len == 4);
	CHECK(!r.rules[0].match[RULE_CLASS]);
	CHECK(STREQ(r.rules[0].match[RULE_INSTANCE], "pavucontrol"));
	CHECK(r.rules[0].flags[RULE_FLOATING] == 1);
	CHECK(r.rules[0].flags[RULE_TERMINAL] == 0);
	CHECK(r.rules[0].flags[RULE_CENTERED] == 1);
	CHECK(r.rules[0].flags[RULE_NOSWALLOW] == 1);
	CHECK(r.rules[0].flags[RULE_MANAGEDSIZE] == 1);
	CHECK(r.rules[0].monitor == -1);
	CHECK(STREQ(r.rules[1].match[RULE_TITLE], "nmtui"));
	CHECK(STREQ(r.rules[1].comment, "/* network */"));
	CHECK(STREQ(r.rules[1].trail, "/* tui */"));
	CHECK(STREQ(r.rules[2].match_raw[RULE_CLASS], "TERMCLASS"));
	CHECK(!r.rules[2].match[RULE_CLASS]);
	CHECK(STREQ(r.rules[2].tags, "1 << 8"));
	CHECK(r.rules[2].monitor == 1);
	CHECK(STREQ(r.rules[3].match[RULE_CLASS], "Firefox"));
	CHECK(STREQ(r.rules[3].match[RULE_TITLE], "say \"hi\", \\ok"));
	CHECK(STREQ(r.rules[3].tags, "SPTAG(0)"));
	CHECK(r.rules[3].flags[RULE_FLOATING] == 1);
	CHECK(r.rules[3].flags[RULE_TERMINAL] == 0);

	label = rules_match_label(&r.rules[0]);
	CHECK(STREQ(label, "pavucontrol"));
	free(label);
	label = rules_match_label(&r.rules[1]);
	CHECK(STREQ(label, "title \u201cnmtui\u201d"));
	free(label);
	label = rules_match_label(&r.rules[3]);
	CHECK(STREQ(label, "class Firefox, title \u201csay \"hi\", \\ok\u201d"));
	free(label);

	/* written back, it reads the same and keeps the text around the list */
	text = rules_format(&r);
	CHECK(!strncmp(text, "/* my rules */\nstatic struct Rule rules[] = {\n", 46));
	CHECK(strstr(text, "    /* network */\n") != NULL);
	CHECK(strstr(text, "/* tui */\n") != NULL);
	CHECK(strstr(text, "TERMCLASS,") != NULL);
	CHECK(strstr(text, "\"say \\\"hi\\\", \\\\ok\",") != NULL);
	CHECK(strstr(text, "};\n") != NULL);
	CHECK(rules_parse(&again, text, &err) == 0);
	CHECK(again.len == 4);
	CHECK(STREQ(again.rules[3].match[RULE_TITLE], "say \"hi\", \\ok"));
	CHECK(STREQ(again.rules[2].match_raw[RULE_CLASS], "TERMCLASS"));
	CHECK(again.rules[0].flags[RULE_MANAGEDSIZE] == 1);
	{
		/* a second round trip does not add the column names twice */
		char *twice = rules_format(&again), *first = strstr(twice, "class, instance");

		CHECK(first && !strstr(first + 1, "class, instance"));
		CHECK(STREQ(text, twice));
		free(twice);
	}
	rules_free(&again);
	free(text);
	rules_free(&r);
}

static void
test_pdwmc(void)
{
	struct rules r;
	char *err = NULL;

	CHECK(rules_parse(&r, from_pdwmc, &err) == 0);
	CHECK(!err);
	CHECK(r.len == 2);
	CHECK(STREQ(r.rules[1].match[RULE_CLASS], "Gimp"));
	CHECK(rules_tag_mask(r.rules[1].tags) == ((1 << 2) | (1 << 3)));
	rules_free(&r);
}

static void
test_errors(void)
{
	struct rules r;
	char *err = NULL;

	CHECK(rules_parse(&r, "int x;\n", &err) == -1);
	CHECK(err && strstr(err, "no \"rules[]"));
	free(err);
	err = NULL;
	CHECK(rules_parse(&r, "static struct Rule rules[] = {\n{ NULL, NULL },\n};\n", &err) == -1);
	CHECK(err && strstr(err, "line 2") && strstr(err, "2 fields"));
	free(err);
	err = NULL;
	CHECK(rules_parse(&r,
			  "static struct Rule rules[] = {\n"
			  "{ NULL, NULL, NULL, 0, yes, 0, 0, 0, 0, -1 },\n};\n",
			  &err) == -1);
	CHECK(err && strstr(err, "isfloating"));
	free(err);
	err = NULL;
	CHECK(rules_parse(&r, "static struct Rule rules[] = {\n#if 1\n#endif\n};\n", &err) == -1);
	CHECK(err && strstr(err, "preprocessor"));
	free(err);
	err = NULL;
	CHECK(rules_parse(&r, "static struct Rule rules[] = {\n{ NULL, \"x\n", &err) == -1);
	free(err);
}

static void
test_editing(void)
{
	struct rules r;
	char *err = NULL;
	size_t i;

	CHECK(rules_parse(&r, "static struct Rule rules[] = {\n};\n", &err) == 0);
	CHECK(r.len == 0);
	i = rules_add(&r);
	CHECK(i == 0 && r.len == 1);
	CHECK(rules_matches_every_window(&r.rules[0]));
	CHECK(STREQ(r.rules[0].tags, "0"));
	CHECK(r.rules[0].monitor == -1);
	rules_set_match(&r.rules[0], RULE_CLASS, "mpv");
	CHECK(!rules_matches_every_window(&r.rules[0]));
	i = rules_add(&r);
	rules_set_match(&r.rules[i], RULE_CLASS, "mpv");
	CHECK(rules_same_match(&r, 0) == 1);
	CHECK(rules_same_match(&r, 1) == 0);
	rules_set_match(&r.rules[i], RULE_TITLE, "pip");
	CHECK(rules_same_match(&r, 0) == -1);
	rules_set_match(&r.rules[i], RULE_TITLE, "");
	CHECK(!r.rules[i].match[RULE_TITLE]);

	i = rules_add(&r);
	rules_set_match(&r.rules[i], RULE_INSTANCE, "third");
	CHECK(rules_move(&r, 2, -1) == 1);
	CHECK(STREQ(r.rules[1].match[RULE_INSTANCE], "third"));
	CHECK(rules_move(&r, 0, -1) == 0);
	CHECK(rules_move(&r, 2, +1) == 2);
	rules_remove(&r, 1);
	CHECK(r.len == 2);
	CHECK(!r.rules[1].match[RULE_INSTANCE]);
	rules_free(&r);
}

static void
test_tags(void)
{
	char *s;

	CHECK(rules_tag_mask("0") == 0);
	CHECK(rules_tag_mask("256") == 256);
	CHECK(rules_tag_mask("0x100") == 256);
	CHECK(rules_tag_mask("1 << 8") == 256);
	CHECK(rules_tag_mask("1U<<8") == 256);
	CHECK(rules_tag_mask("(1 << 2) | (1 << 3)") == 12);
	CHECK(rules_tag_mask("1 << 0 | 1 << 3") == 9);
	CHECK(rules_tag_mask("SPTAG(0)") == -1);
	CHECK(rules_tag_mask("1 << 99") == -1);
	CHECK(rules_tag_mask("~0") == -1);
	CHECK(rules_tag_mask("1 || 2") == -1);
	CHECK(rules_tag_mask("") == -1);
	s = rules_tags_string(0);
	CHECK(STREQ(s, "0"));
	free(s);
	s = rules_tags_string(1 << 4);
	CHECK(STREQ(s, "1 << 4"));
	CHECK(rules_tag_mask(s) == 16);
	free(s);
	s = rules_tags_string(9);
	CHECK(STREQ(s, "1 << 0 | 1 << 3"));
	free(s);
}

static void
test_xprop(void)
{
	char *c, *i, *t;

	CHECK(rules_parse_xprop("WM_CLASS(STRING) = \"st-256color\", \"St\"\n"
				"_NET_WM_NAME(UTF8_STRING) = \"lf \\\"docs\\\"\"\n"
				"WM_NAME(STRING) = \"lf\"\n",
				&c, &i, &t) == 0);
	CHECK(STREQ(c, "St"));
	CHECK(STREQ(i, "st-256color"));
	CHECK(STREQ(t, "lf \"docs\""));
	free(c);
	free(i);
	free(t);

	CHECK(rules_parse_xprop("WM_CLASS(STRING) = \"mpv\", \"mpv\"\n"
				"_NET_WM_NAME:  not found.\n"
				"WM_NAME(STRING) = \"video.mkv - mpv\"\n",
				&c, &i, &t) == 0);
	CHECK(STREQ(t, "video.mkv - mpv"));
	free(c);
	free(i);
	free(t);

	CHECK(rules_parse_xprop("WM_CLASS:  not found.\n", &c, &i, &t) == -1);
	CHECK(!c && !i && !t);
}

int
main(void)
{
	test_shipped();
	test_pdwmc();
	test_errors();
	test_editing();
	test_tags();
	test_xprop();
	if (failures) {
		fprintf(stderr, "test_rules: %d failed\n", failures);
		return 1;
	}
	printf("test_rules: ok\n");
	return 0;
}
