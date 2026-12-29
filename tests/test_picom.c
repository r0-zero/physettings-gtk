/* tests for src/picom.c: finding, changing and adding picom.conf settings in place */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "picom.h"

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

static const char sample[] =
	"# picom config\n"
	"backend = \"glx\";\n"
	"vsync = true;\n"
	"shadow = false;   # off for now\n"
	"shadow-radius = 12;\n"
	"animations: TRUE\n"
	"animation-stiffness-in-tag = 125.0;\n"
	"animation-for-open-window = \"zoom\";\n"
	"/* fading = true; is commented out */\n"
	"// animation-for-next-tag = \"fly-in\";\n"
	"wintypes:\n"
	"{\n"
	"  tooltip = { fade = true; shadow = true; };\n"
	"  dock = { shadow = false; }\n"
	"};\n"
	"rules = ( { match = \"class_g = 'x'\"; shadow = true; } );\n"
	"fading = false; enable-fading-next-tag = true;\n";

static void
test_parse(void)
{
	struct picom p;

	picom_parse(&p, sample);
	CHECK(STREQ(picom_get(&p, PICOM_BACKEND), "glx"));
	CHECK(picom_get_bool(&p, PICOM_VSYNC, 0) == 1);
	/* the top-level setting, not the ones inside wintypes or rules */
	CHECK(picom_get_bool(&p, PICOM_SHADOW, 1) == 0);
	CHECK(picom_get_number(&p, PICOM_SHADOW_RADIUS, 0) == 12);
	CHECK(picom_get_bool(&p, PICOM_ANIMATIONS, 0) == 1);
	CHECK(picom_get_number(&p, PICOM_STIFFNESS_IN_TAG, 0) == 125.0);
	CHECK(STREQ(picom_get(&p, PICOM_ANIM_OPEN), "zoom"));
	/* commented-out settings do not count, a later real one does */
	CHECK(picom_get(&p, PICOM_ANIM_NEXT_TAG) == NULL);
	CHECK(picom_get_bool(&p, PICOM_FADING, 1) == 0);
	CHECK(picom_get_bool(&p, PICOM_FADE_NEXT_TAG, 0) == 1);
	CHECK(picom_get(&p, PICOM_STIFFNESS_TAG_CHANGE) == NULL);
	CHECK(picom_dirty_count(&p) == 0);
	picom_free(&p);
}

static void
test_render_in_place(void)
{
	struct picom p;
	char *out;

	picom_parse(&p, sample);
	picom_set_bool(&p, PICOM_SHADOW, 1);
	picom_set_number(&p, PICOM_SHADOW_RADIUS, 20.4);
	picom_set(&p, PICOM_BACKEND, "xrender");
	picom_set_number(&p, PICOM_STIFFNESS_IN_TAG, 200);
	picom_set_bool(&p, PICOM_FADING, 1);
	CHECK(picom_dirty_count(&p) == 5);
	out = picom_render(&p);

	CHECK(strstr(out, "backend = \"xrender\";\n") != NULL);
	/* the trailing comment stays */
	CHECK(strstr(out, "shadow = true;   # off for now\n") != NULL);
	CHECK(strstr(out, "shadow-radius = 20;\n") != NULL);
	CHECK(strstr(out, "animation-stiffness-in-tag = 200.0;\n") != NULL);
	CHECK(strstr(out, "fading = true; enable-fading-next-tag = true;\n") != NULL);
	/* nested and commented settings are untouched */
	CHECK(strstr(out, "dock = { shadow = false; }") != NULL);
	CHECK(strstr(out, "/* fading = true; is commented out */") != NULL);
	CHECK(strstr(out, "added by physettings-gtk") == NULL);
	CHECK(strlen(out) == strlen(sample) + 2);
	free(out);
	picom_free(&p);
}

static void
test_set_same_value_is_clean(void)
{
	struct picom p;

	picom_parse(&p, sample);
	picom_set_bool(&p, PICOM_VSYNC, 1);
	picom_set(&p, PICOM_ANIM_OPEN, "zoom");
	picom_set_number(&p, PICOM_SHADOW_RADIUS, 12);
	CHECK(picom_dirty_count(&p) == 0);
	picom_free(&p);
}

static void
test_append_missing(void)
{
	struct picom p;
	char *out;

	picom_parse(&p, "vsync = false;");
	picom_set(&p, PICOM_ANIM_NEXT_TAG, "fly-in");
	picom_set_number(&p, PICOM_STIFFNESS_TAG_CHANGE, 90);
	out = picom_render(&p);
	CHECK(STREQ(out, "vsync = false;\n"
			 "\n# added by physettings-gtk\n"
			 "animation-stiffness-tag-change = 90.0;\n"
			 "animation-for-next-tag = \"fly-in\";\n"));
	free(out);
	picom_free(&p);

	/* a new file starts with the marker, not a blank line */
	picom_parse(&p, "");
	picom_set_bool(&p, PICOM_VSYNC, 1);
	out = picom_render(&p);
	CHECK(STREQ(out, "# added by physettings-gtk\nvsync = true;\n"));
	free(out);
	picom_free(&p);
}

static void
test_string_escape(void)
{
	struct picom p;
	char *out;

	picom_parse(&p, "backend = \"g\\\"lx\";\n");
	CHECK(STREQ(picom_get(&p, PICOM_BACKEND), "g\"lx"));
	picom_set(&p, PICOM_BACKEND, "a\"b");
	out = picom_render(&p);
	CHECK(STREQ(out, "backend = \"a\\\"b\";\n"));
	free(out);
	picom_free(&p);
}

static void
test_save(void)
{
	char dir[] = "/tmp/test_picom.XXXXXX", path[512], bak[512];
	struct picom p, q;
	FILE *f;
	struct stat st;

	assert(mkdtemp(dir));
	snprintf(path, sizeof(path), "%s/picom.conf", dir);
	snprintf(bak, sizeof(bak), "%s/picom.conf.bak", dir);
	f = fopen(path, "w");
	assert(f);
	fputs(sample, f);
	fclose(f);
	chmod(path, 0600);

	CHECK(picom_load(&p, path) == 0);
	picom_set_bool(&p, PICOM_VSYNC, 0);
	picom_set(&p, PICOM_ANIM_UNMAP, "squeeze");
	CHECK(picom_save(&p) == 0);
	CHECK(picom_dirty_count(&p) == 0);
	CHECK(picom_get_bool(&p, PICOM_VSYNC, 1) == 0);

	CHECK(picom_load(&q, path) == 0);
	CHECK(picom_get_bool(&q, PICOM_VSYNC, 1) == 0);
	CHECK(STREQ(picom_get(&q, PICOM_ANIM_UNMAP), "squeeze"));
	CHECK(STREQ(picom_get(&q, PICOM_BACKEND), "glx"));
	CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
	picom_free(&q);

	CHECK(picom_load(&q, bak) == 0);
	CHECK(STREQ(q.text, sample));
	picom_free(&q);
	picom_free(&p);

	unlink(path);
	unlink(bak);
	rmdir(dir);
}

static void
test_default_path(void)
{
	char dir[] = "/tmp/test_picom_cfg.XXXXXX", flat[512], sub[512];
	char *path;
	FILE *f;

	assert(mkdtemp(dir));
	setenv("XDG_CONFIG_HOME", dir, 1);
	snprintf(flat, sizeof(flat), "%s/picom.conf", dir);
	snprintf(sub, sizeof(sub), "%s/picom", dir);

	path = picom_default_path();
	CHECK(path && strstr(path, "/picom/picom.conf"));
	free(path);

	f = fopen(flat, "w");
	assert(f);
	fclose(f);
	path = picom_default_path();
	CHECK(STREQ(path, flat));
	free(path);

	unlink(flat);
	rmdir(sub);
	rmdir(dir);
}

static void
test_choices(void)
{
	size_t n;
	const char *const *c = picom_choices(PICOM_ANIM_OPEN, &n);

	CHECK(c && n > 1 && !strcmp(c[0], "none"));
	CHECK(picom_choices(PICOM_VSYNC, &n) == NULL && n == 0);
	CHECK(picom_key_type(PICOM_SHADOW_RADIUS) == PICOM_INT);
	CHECK(STREQ(picom_key_name(PICOM_FADE_PREV_TAG), "enable-fading-prev-tag"));
}

int
main(void)
{
	test_parse();
	test_render_in_place();
	test_set_same_value_is_clean();
	test_append_missing();
	test_string_escape();
	test_save();
	test_default_path();
	test_choices();
	if (failures) {
		fprintf(stderr, "test_picom: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_picom: ok");
	return 0;
}
