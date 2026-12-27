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

#endif
