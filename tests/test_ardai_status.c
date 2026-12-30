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

	{
		struct ardai_unit_state u[4];
		struct ardai_job_state j[4];
		char msg[64];

		CHECK(ardai_units_parse("{\"type\":\"units\",\"items\":[{\"unit\":\"picom.service\","
					"\"auto\":true,\"active\":\"failed\",\"sub\":\"failed\","
					"\"result\":\"exit-code\",\"restarts\":2,\"asking\":true},"
					"{\"unit\":\"a\\\"b\",\"active\":\"active\",\"restarts\":0,"
					"\"asking\":false}]}", u, 4) == 2);
		CHECK(!strcmp(u[0].unit, "picom.service") && !strcmp(u[0].active, "failed"));
		CHECK(!strcmp(u[0].result, "exit-code") && u[0].restarts == 2 && u[0].asking);
		CHECK(!strcmp(u[1].unit, "a\"b") && !u[1].asking && !u[1].result[0]);
		CHECK(ardai_units_parse("{\"type\":\"units\",\"items\":[]}", u, 4) == 0);
		CHECK(ardai_units_parse("{\"type\":\"status\"}", u, 4) == -1);

		CHECK(ardai_jobs_state_parse("{\"type\":\"jobs\",\"items\":[{\"name\":\"sabah\","
					     "\"schedule\":\"at 09:00 {x}\",\"model\":\"\","
					     "\"enabled\":true,\"last_run\":1767000000,"
					     "\"next_run\":1767086400,\"running\":false},"
					     "{\"name\":\"disk\",\"running\":true}]}", j, 1) == 1);
		CHECK(!strcmp(j[0].name, "sabah") && j[0].last_run == 1767000000L &&
		      j[0].next_run == 1767086400L && !j[0].running);

		CHECK(ardai_job_run_reply("{\"type\":\"accepted\",\"req\":7}", msg, sizeof msg) == 0);
		CHECK(ardai_job_run_reply("{\"type\":\"busy\"}", msg, sizeof msg) == 1);
		CHECK(ardai_job_run_reply("{\"type\":\"ok\"}", msg, sizeof msg) == 0);
		CHECK(ardai_job_run_reply("{\"type\":\"error\",\"msg\":\"there is no such job\"}",
					  msg, sizeof msg) == 2);
		CHECK(!strcmp(msg, "there is no such job"));
		CHECK(ardai_job_run_reply("{\"type\":\"text\"}", msg, sizeof msg) == -1);
	}

	if (failures) {
		fprintf(stderr, "test_ardai_status: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_ardai_status: ok\n");
	return 0;
}
