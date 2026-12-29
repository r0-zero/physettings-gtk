/* tests for src/ardai_status.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ardai_status.h"

static int failures;

#define CHECK(cond)                                                              \
	do {                                                                     \
		if (!(cond)) {                                                   \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__,   \
				__LINE__, #cond);                                \
			failures++;                                              \
		}                                                                \
	} while (0)

int
main(void)
{
	struct ardai_status st;
	char path[256];

	CHECK(ardai_status_parse("{\"type\":\"status\",\"busy\":true,\"req\":4,"
				 "\"stats\":\"cpu {1}\",\"pending\":[],\"root\":false}", &st) == 0);
	CHECK(st.busy == 1 && st.pending == 0 && st.root == 0);

	CHECK(ardai_status_parse("{\"type\":\"status\",\"busy\":false,\"stats\":\"\","
				 "\"pending\":[{\"id\":3,\"title\":\"a } [ b\",\"x\":{\"y\":1}},"
				 "{\"id\":4}],\"root\":true}", &st) == 0);
	CHECK(st.busy == 0 && st.pending == 2 && st.root == 1);

	CHECK(ardai_status_parse("{\"type\":\"ok\"}", &st) == -1);
	CHECK(ardai_status_parse("garbage", &st) == -1);

	setenv("XDG_RUNTIME_DIR", "/run/user/1000", 1);
	ardai_socket_path(path, sizeof(path));
	CHECK(!strcmp(path, "/run/user/1000/ardai.sock"));
	unsetenv("XDG_RUNTIME_DIR");
	ardai_socket_path(path, sizeof(path));
	CHECK(!strncmp(path, "/tmp/ardai-", 11));

	if (failures) {
		fprintf(stderr, "test_ardai_status: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_ardai_status: ok\n");
	return 0;
}
