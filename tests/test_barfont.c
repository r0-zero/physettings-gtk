/* tests for src/barfont.c: pdwmbar's font block in style.css and its height in pdwmbar.conf */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "barfont.h"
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

static const char user_css[] =
	"/* my rules */\n"
	".island.left { background: red; }\n";

static void
test_roundtrip(void)
{
	struct barfont f = { NULL, 17 }, back;
	char *css, *again, *gone;

	barfont_parse(&back, user_css);
	CHECK(back.family == NULL && back.size == BARFONT_DEFAULT_SIZE);

	f.family = strdup("Iosevka \"Term\"");
	css = barfont_apply(user_css, &f);
	CHECK(!strncmp(css, user_css, strlen(user_css)));
	CHECK(strstr(css, "font-size: 17px;") != NULL);
	CHECK(strstr(css, "\"Iosevka \\\"Term\\\"\", \"Symbols Nerd Font\", monospace") != NULL);
	barfont_parse(&back, css);
	CHECK(STREQ(back.family, "Iosevka \"Term\"") && back.size == 17);
	barfont_free(&back);

	/* replaced in place, rules after the block kept */
	{
		char *more = malloc(strlen(css) + 64);
		struct barfont g = { NULL, 12 };

		sprintf(more, "%s.tag { color: blue; }\n", css);
		again = barfont_apply(more, &g);
		CHECK(strstr(again, ".tag { color: blue; }\n") != NULL);
		CHECK(strstr(again, ".island.left") != NULL);
		CHECK(strstr(again, "Iosevka") == NULL);
		CHECK(strstr(again, "font-family: monospace, \"Symbols Nerd Font\";") != NULL);
		barfont_parse(&back, again);
		CHECK(back.family == NULL && back.size == 12);
		free(more);
	}

	/* back to the defaults: the block goes away and the user's file is as it was */
	{
		struct barfont d = { NULL, BARFONT_DEFAULT_SIZE };

		gone = barfont_apply(css, &d);
		CHECK(STREQ(gone, user_css));
		free(gone);
		gone = barfont_apply(NULL, &d);
		CHECK(STREQ(gone, ""));
		free(gone);
	}

	/* no file yet */
	free(again);
	again = barfont_apply(NULL, &f);
	CHECK(!strncmp(again, "/* physettings: bar font (begin) */\n", 36));
	free(again);
	free(css);
	barfont_free(&f);
}

static void
test_conf(void)
{
	static const char conf[] = "# pdwmbar\n[bar]\nheight = 40\nstyle=~/my/bar.css\n";
	char *p, *out;

	CHECK(barfont_height(conf) == 40);
	CHECK(barfont_height(NULL) == BARFONT_DEFAULT_HEIGHT);
	CHECK(barfont_height("[bar]\nheight=5\n") == BARFONT_DEFAULT_HEIGHT);
	CHECK(barfont_height("[other]\nheight=50\n") == BARFONT_DEFAULT_HEIGHT);

	setenv("HOME", "/home/u", 1);
	p = barfont_style_path("/c/phyos/pdwmbar", conf);
	CHECK(STREQ(p, "/home/u/my/bar.css"));
	free(p);
	p = barfont_style_path("/c/phyos/pdwmbar", NULL);
	CHECK(STREQ(p, "/c/phyos/pdwmbar/style.css"));
	free(p);
	unsetenv("XDG_CONFIG_HOME");
	p = barfont_config_dir();
	CHECK(STREQ(p, "/home/u/.config/phyos/pdwmbar"));
	free(p);

	out = ini_set(conf, "bar", "height", "44");
	CHECK(STREQ(out, "# pdwmbar\n[bar]\nheight=44\nstyle=~/my/bar.css\n"));
	free(out);
	out = ini_set(NULL, "bar", "height", "44");
	CHECK(STREQ(out, "[bar]\nheight=44\n"));
	free(out);

	CHECK(barfont_min_height(14) == 36);
	CHECK(barfont_min_height(20) == 52);
	CHECK(barfont_min_height(10) == 26);
}

int
main(void)
{
	test_roundtrip();
	test_conf();
	if (failures) {
		fprintf(stderr, "test_barfont: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_barfont: ok\n");
	return 0;
}
