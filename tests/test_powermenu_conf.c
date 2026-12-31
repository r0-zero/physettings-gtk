#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "powermenu_conf.h"

static int fails;

#define CHECK(c)                                                                     \
	do {                                                                         \
		if (!(c)) {                                                          \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c);       \
			fails++;                                                     \
		}                                                                    \
	} while (0)
#define STREQ(a, b) ((a) && (b) && !strcmp((a), (b)))

static void
check_set(const char *text, const char *key, const char *value, const char *want)
{
	char *got = pmconf_set(text, key, value);

	if (!STREQ(got, want)) {
		fprintf(stderr, "set %s=%s:\n--- got\n%s--- want\n%s---\n", key, value, got, want);
		fails++;
	}
	free(got);
}

static void
check_toggle(const char *actions, const char *id, int on, const char *want)
{
	char *got = pmconf_toggle_action(actions, id, on);

	if (!STREQ(got, want)) {
		fprintf(stderr, "toggle '%s' %s %d: got '%s', want '%s'\n", actions ? actions : "(null)",
			id, on, got, want);
		fails++;
	}
	free(got);
}

int
main(void)
{
	const char *text = "# my menu\nselect = lock   # small\n  countdown=3\n"
			   "lock_cmd = i3lock # keeps\nselect = poweroff\n";
	char *v;

	v = pmconf_get(text, "select");
	CHECK(STREQ(v, "poweroff"));	/* the last line wins */
	free(v);
	v = pmconf_get(text, "countdown");
	CHECK(STREQ(v, "3"));
	free(v);
	CHECK(pmconf_get(text, "actions") == NULL);
	CHECK(pmconf_get(text, "lay") == NULL);
	CHECK(pmconf_get(NULL, "select") == NULL);
	v = pmconf_get("selectx = 1\n", "select");
	CHECK(v == NULL);
	free(v);

	/* the value of the last line is replaced in place; everything else stays */
	check_set(text, "select", "lock",
		  "# my menu\nselect = lock   # small\n  countdown=3\n"
		  "lock_cmd = i3lock # keeps\nselect = lock\n");
	check_set("select = poweroff # big\n", "select", "lock", "select = lock # big\n");
	check_set(text, "countdown", "0",
		  "# my menu\nselect = lock   # small\n  countdown=0\n"
		  "lock_cmd = i3lock # keeps\nselect = poweroff\n");
	/* a missing key goes at the end, after a newline if the file lacks one */
	check_set("grab = no", "actions", "lock poweroff", "grab = no\nactions = lock poweroff\n");
	check_set(NULL, "select", "lock", "select = lock\n");
	check_set("", "select", "lock", "select = lock\n");

	CHECK(pmconf_has_action("lock logout, suspend", "suspend"));
	CHECK(!pmconf_has_action("lock logout", "suspend"));
	CHECK(!pmconf_has_action(NULL, "lock"));

	check_toggle(PMCONF_DEFAULT_ACTIONS, "suspend", 1, "lock logout suspend poweroff reboot renew");
	check_toggle("lock suspend poweroff", "suspend", 0, "lock poweroff");
	check_toggle("lock suspend poweroff", "suspend", 1, "lock suspend poweroff");
	check_toggle("renew lock", "suspend", 1, "suspend renew lock");
	check_toggle("lock logout", "suspend", 1, "lock logout suspend");
	check_toggle("poweroff lock", "suspend", 1, "suspend poweroff lock");
	check_toggle("", "suspend", 1, "suspend");
	check_toggle(NULL, "hibernate", 1, "hibernate");
	check_toggle("lock, logout", "logout", 0, "lock");

	CHECK(pmconf_engine_is_gtk("gtk", 0));
	CHECK(!pmconf_engine_is_gtk("rofi", 1));
	CHECK(pmconf_engine_is_gtk(NULL, 1));
	CHECK(!pmconf_engine_is_gtk(NULL, 0));
	CHECK(pmconf_engine_is_gtk("", 1));

	if (fails)
		fprintf(stderr, "test_powermenu_conf: %d failed\n", fails);
	else
		printf("test_powermenu_conf: ok\n");
	return fails != 0;
}
