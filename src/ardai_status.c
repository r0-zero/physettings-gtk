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

/* copies the string value of key in obj into out (JSON escapes read, \u as '?'); "" when
 * the key is missing or not a string */
static void
string_of(const char *obj, const char *key, char *out, size_t n)
{
	const char *p = value_of(obj, key);
	size_t k = 0;

	if (n)
		out[0] = '\0';
	if (!p || *p != '"' || !n)
		return;
	for (p++; *p && *p != '"'; p++) {
		char c = *p;

		if (c == '\\' && p[1]) {
			p++;
			switch (*p) {
			case 'n': c = ' '; break;
			case 't': c = ' '; break;
			case 'u':
				c = '?';
				for (int i = 0; i < 4 && p[1]; i++)
					p++;
				break;
			default: c = *p; break;
			}
		}
		if (k + 1 < n)
			out[k++] = c;
	}
	out[k] = '\0';
}

static long
number_of(const char *obj, const char *key)
{
	const char *p = value_of(obj, key);

	return p ? (long)strtod(p, NULL) : 0;
}

/*
 * calls fn for each object of the "items" array with that object's text (NUL-terminated
 * copy, nested objects included); returns the number of objects, or -1 when the reply's
 * type is not type
 */
static int
each_item(const char *line, const char *type, void (*fn)(const char *obj, int i, void *ud),
	  void *ud)
{
	const char *t = value_of(line, "type"), *p = value_of(line, "items"), *start = NULL;
	char want[40];
	int depth = 0, n = 0, in_str = 0;

	snprintf(want, sizeof want, "\"%s\"", type);
	if (!t || strncmp(t, want, strlen(want)) != 0)
		return -1;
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
			if (depth++ == 0)
				start = p;
		} else if (*p == '}' || *p == ']') {
			if (depth-- == 0)
				break;
			if (depth == 0 && start && *start == '{') {
				size_t len = (size_t)(p - start) + 1;
				char *obj = malloc(len + 1);

				if (!obj)
					abort();
				memcpy(obj, start, len);
				obj[len] = '\0';
				fn(obj, n++, ud);
				free(obj);
			}
		}
	}
	return n;
}

struct units_ctx {
	struct ardai_unit_state *out;
	int max;
};

static void
unit_item(const char *obj, int i, void *ud)
{
	struct units_ctx *c = ud;
	struct ardai_unit_state *u;

	if (i >= c->max)
		return;
	u = &c->out[i];
	string_of(obj, "unit", u->unit, sizeof u->unit);
	string_of(obj, "active", u->active, sizeof u->active);
	string_of(obj, "result", u->result, sizeof u->result);
	u->restarts = (int)number_of(obj, "restarts");
	u->asking = bool_of(obj, "asking");
}

int
ardai_units_parse(const char *line, struct ardai_unit_state *out, int max)
{
	struct units_ctx c = { out, max };
	int n = each_item(line, "units", unit_item, &c);

	return n > max ? max : n;
}

struct jobs_ctx {
	struct ardai_job_state *out;
	int max;
};

static void
job_item(const char *obj, int i, void *ud)
{
	struct jobs_ctx *c = ud;
	struct ardai_job_state *j;

	if (i >= c->max)
		return;
	j = &c->out[i];
	string_of(obj, "name", j->name, sizeof j->name);
	j->last_run = number_of(obj, "last_run");
	j->next_run = number_of(obj, "next_run");
	j->running = bool_of(obj, "running");
}

int
ardai_jobs_state_parse(const char *line, struct ardai_job_state *out, int max)
{
	struct jobs_ctx c = { out, max };
	int n = each_item(line, "jobs", job_item, &c);

	return n > max ? max : n;
}

int
ardai_job_run_reply(const char *line, char *msg, size_t n)
{
	const char *t = value_of(line, "type");

	if (msg && n)
		msg[0] = '\0';
	if (!t)
		return -1;
	/* "ok" answers a built-in (run=) job, which starts on its own thread */
	if (!strncmp(t, "\"accepted\"", 10) || !strncmp(t, "\"ok\"", 4))
		return 0;
	if (!strncmp(t, "\"busy\"", 6))
		return 1;
	if (!strncmp(t, "\"error\"", 7)) {
		if (msg && n)
			string_of(line, "msg", msg, n);
		return 2;
	}
	return -1;
}
