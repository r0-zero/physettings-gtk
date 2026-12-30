/*
 * ardai_status — GTK-free helpers for talking to ardaid's client socket.
 * The socket and its line protocol are documented in r0-zero/ardai's README.
 */
#ifndef ARDAI_STATUS_H
#define ARDAI_STATUS_H

#include <stddef.h>

struct ardai_status {
	int busy;    /* ardaid is answering a question right now */
	int pending; /* approvals waiting for an answer */
	int root;    /* root helper is available */
};

/* path of ardaid's socket, same rule as ardai's config.c; writes at most n bytes */
void ardai_socket_path(char *out, size_t n);

/* parses one {"type":"status",...} reply line; returns 0, or -1 for any other line */
int ardai_status_parse(const char *line, struct ardai_status *st);

/* one item of the {"op":"units"} reply (service watchdog) */
struct ardai_unit_state {
	char unit[128];
	char active[24];  /* active, failed, inactive, activating, ... */
	char result[32];  /* success, exit-code, signal, core-dump, ... */
	int restarts;     /* automatic restarts in the last hour */
	int asking;       /* an approval to restart it is waiting */
};

/* one item of the {"op":"jobs"} reply (scheduled jobs) */
struct ardai_job_state {
	char name[48];
	long last_run;    /* unix seconds, 0 never */
	long next_run;    /* 0 when off */
	int running;
};

/*
 * parses a {"type":"units","items":[...]} line into at most max items; returns the number of
 * items, or -1 for any other line
 */
int ardai_units_parse(const char *line, struct ardai_unit_state *out, int max);

/* the same for {"type":"jobs","items":[...]} */
int ardai_jobs_state_parse(const char *line, struct ardai_job_state *out, int max);

/*
 * the reply to {"op":"job_run"}: 0 for "accepted" or "ok" (a run= job), 1 for "busy",
 * 2 for "error" (with its "msg" copied into msg when there is one), -1 for anything else
 */
int ardai_job_run_reply(const char *line, char *msg, size_t n);

#endif
