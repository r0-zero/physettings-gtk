/*
 * ardai_status — see ardai_status.h.
 *
 * The status reply is small and flat, so it is read with plain string matching instead of a
 * JSON library: only the "type", "busy", "root" and "pending" keys are looked at.
 */
#include "ardai_status.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void
ardai_socket_path(char *out, size_t n)
{
	const char *run = getenv("XDG_RUNTIME_DIR");

	if (run && *run)
		snprintf(out, n, "%s/ardai.sock", run);
	else
		snprintf(out, n, "/tmp/ardai-%u.sock", (unsigned)getuid());
}

/* pointer just past "key": and any spaces, or NULL */
static const char *
value_of(const char *line, const char *key)
{
	char pat[64];
	const char *p;

	snprintf(pat, sizeof(pat), "\"%s\"", key);
	p = strstr(line, pat);
	if (!p)
		return NULL;
	p += strlen(pat);
	while (*p == ' ')
		p++;
	if (*p != ':')
		return NULL;
	p++;
	while (*p == ' ')
		p++;
	return p;
}

static int
bool_of(const char *line, const char *key)
{
	const char *v = value_of(line, key);

	return v && !strncmp(v, "true", 4);
}

/* number of objects in the "pending" array; strings are skipped so braces inside them do
 * not count */
static int
count_pending(const char *line)
{
	const char *p = value_of(line, "pending");
	int depth = 0, n = 0, in_str = 0;

	if (!p || *p != '[')
		return 0;
	for (p++; *p; p++) {
		if (in_str) {
			if (*p == '\\' && p[1])
				p++;
			else if (*p == '"')
				in_str = 0;
			continue;
		}
		if (*p == '"') {
			in_str = 1;
		} else if (*p == '{' || *p == '[') {
			if (depth++ == 0 && *p == '{')
				n++;
		} else if (*p == '}' || *p == ']') {
			if (depth-- == 0)
				break;
		}
	}
	return n;
}

int
ardai_status_parse(const char *line, struct ardai_status *st)
{
	const char *t = value_of(line, "type");

	if (!t || strncmp(t, "\"status\"", 8) != 0)
		return -1;
	st->busy = bool_of(line, "busy");
	st->root = bool_of(line, "root");
	st->pending = count_pending(line);
	return 0;
}
