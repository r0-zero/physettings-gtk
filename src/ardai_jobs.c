/*
 * ardai_jobs — see ardai_jobs.h.
 *
 * The value rules follow jobs_parse() in ardai's src/jobs.c (master): a line is trimmed, "#"
 * and ";" start comment lines, "[name]" starts a job, "key = value" sets something in the job
 * above it, and a "#" or ";" after a space ends every value but prompt=. A section with a bad
 * name is dropped by ardaid; the page leaves its lines alone and counts it in skipped.
 */
#include "ardai_jobs.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "conffile.h"

#define NEW_FILE_MODE 0644

static const char *const key_names[ARDAI_JOB_NKEYS] = {
	[ARDAI_JOB_AT] = "at",
	[ARDAI_JOB_EVERY] = "every",
	[ARDAI_JOB_DAYS] = "days",
	[ARDAI_JOB_MODEL] = "model",
	[ARDAI_JOB_PROMPT] = "prompt",
	[ARDAI_JOB_RUN] = "run",
	[ARDAI_JOB_ENABLED] = "enabled",
};

char *
ardai_jobs_default_path(void)
{
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	struct conffile_buf b = { 0 };

	if (xdg && *xdg)
		conffile_buf_printf(&b, "%s/phyos/ardai/jobs.conf", xdg);
	else if (home && *home)
		conffile_buf_printf(&b, "%s/.config/phyos/ardai/jobs.conf", home);
	else
		return NULL;
	return conffile_buf_take(&b);
}

/* --- value rules ------------------------------------------------------------- */

int
ardai_job_valid_name(const char *s)
{
	size_t n = s ? strlen(s) : 0;

	if (!n || n >= ARDAI_JOB_NAME_MAX)
		return 0;
	for (; *s; s++)
		if (!(isalnum((unsigned char)*s) || *s == '-' || *s == '_'))
			return 0;
	return 1;
}

int
ardai_job_parse_at(const char *v, int *minutes)
{
	const char *p = v;
	int n = 0;

	while (*p) {
		int h, m, used;

		while (*p == ' ' || *p == ',')
			p++;
		if (!*p)
			break;
		if (n >= ARDAI_JOB_AT_MAX || sscanf(p, "%d:%d%n", &h, &m, &used) != 2 || h < 0 ||
		    h > 23 || m < 0 || m > 59 || !isdigit((unsigned char)p[used - 1]))
			return -1;
		if (minutes)
			minutes[n] = h * 60 + m;
		n++;
		p += used;
		if (*p && *p != ',' && *p != ' ')
			return -1;
	}
	return n ? n : -1;
}

long
ardai_job_parse_every(const char *v)
{
	char *end, *copy, *unit;
	long n = strtol(v, &end, 10), mul;

	if (n <= 0 || end == v)
		return -1;
	copy = conffile_xstrdup(end);
	unit = conffile_trim(copy);
	if (!*unit || !strcmp(unit, "m"))
		mul = 60;
	else if (!strcmp(unit, "s"))
		mul = 1;
	else if (!strcmp(unit, "h"))
		mul = 3600;
	else if (!strcmp(unit, "d"))
		mul = 86400;
	else
		mul = -1;
	free(copy);
	if (mul < 0 || n > 366L * 86400 / mul)
		return -1; /* more than a year, like ardaid */
	return n * mul;
}

static int
day_index(const char *s, size_t n)
{
	static const char *names[] = { "sun", "mon", "tue", "wed", "thu", "fri", "sat" };
	int i;

	if (n < 3)
		return -1;
	for (i = 0; i < 7; i++)
		if (!strncasecmp(s, names[i], 3))
			return i;
	return -1;
}

int
ardai_job_parse_days(const char *v)
{
	int mask = 0;
	const char *p = v;

	if (!*v || !strcasecmp(v, "daily") || !strcmp(v, "*"))
		return ARDAI_JOB_ALL_DAYS;
	while (*p) {
		size_t len;
		const char *dash;
		int a, b;

		while (*p == ' ' || *p == ',')
			p++;
		if (!*p)
			break;
		len = strcspn(p, ", ");
		dash = memchr(p, '-', len);
		if (dash) {
			a = day_index(p, (size_t)(dash - p));
			b = day_index(dash + 1, len - (size_t)(dash + 1 - p));
			if (a < 0 || b < 0)
				return -1;
			for (;;) {
				mask |= 1 << a;
				if (a == b)
					break;
				a = (a + 1) % 7;
			}
		} else {
			if ((a = day_index(p, len)) < 0 || len > 9)
				return -1;
			mask |= 1 << a;
		}
		p += len;
	}
	return mask ? mask : -1;
}

const char *
ardai_job_days_text(int mask)
{
	static const char *names[] = { "sun", "mon", "tue", "wed", "thu", "fri", "sat" };
	static char buf[40];
	size_t k = 0;
	int i, d;

	int count = 0, start = -1, run = 0;

	mask &= ARDAI_JOB_ALL_DAYS;
	if (mask == ARDAI_JOB_ALL_DAYS || mask == 0)
		return NULL;
	/* three or more days in a row, also across the weekend, as a range: "sun-fri" */
	for (d = 0; d < 7; d++) {
		count += (mask >> d) & 1;
		if (((mask >> d) & 1) && !((mask >> ((d + 6) % 7)) & 1))
			start = d;
	}
	if (count >= 3 && start >= 0) {
		for (d = start; (mask >> (d % 7)) & 1 && run < 7; d++)
			run++;
		if (run == count) {
			snprintf(buf, sizeof buf, "%s-%s", names[start],
				 names[(start + run - 1) % 7]);
			return buf;
		}
	}
	buf[0] = '\0';
	for (i = 1; i <= 7; i++) { /* Monday first, like ardai's listing */
		d = i % 7;
		if (mask & (1 << d))
			k += (size_t)snprintf(buf + k, sizeof buf - k, "%s%s", k ? "," : "",
					      names[d]);
	}
	return buf;
}

int
ardai_job_parse_bool(const char *v)
{
	if (!strcmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "yes") ||
	    !strcasecmp(v, "on"))
		return 1;
	if (!strcmp(v, "0") || !strcasecmp(v, "false") || !strcasecmp(v, "no") ||
	    !strcasecmp(v, "off"))
		return 0;
	return -1;
}

int
ardai_job_enabled(const struct ardai_job *j)
{
	return !j->val[ARDAI_JOB_ENABLED] || ardai_job_parse_bool(j->val[ARDAI_JOB_ENABLED]) != 0;
}

const char *
ardai_job_problem(const struct ardai_job *j)
{
	const char *at = j->val[ARDAI_JOB_AT], *every = j->val[ARDAI_JOB_EVERY];
	const char *days = j->val[ARDAI_JOB_DAYS], *prompt = j->val[ARDAI_JOB_PROMPT];
	const char *run = j->val[ARDAI_JOB_RUN], *on = j->val[ARDAI_JOB_ENABLED];

	if (!ardai_job_valid_name(j->name))
		return "Its name can only have letters, digits, - and _";
	if (at && ardai_job_parse_at(at, NULL) < 0)
		return "Times must look like 09:00, 13:30 (at most 8)";
	if (every && ardai_job_parse_every(every) < ARDAI_JOB_EVERY_MIN)
		return "The interval must look like 30m, 2h or 1d, at least 5 minutes";
	if (days && ardai_job_parse_days(days) < 0)
		return "Days must look like mon-fri, sat,sun or daily";
	if (run && strcmp(run, "maint") && strcmp(run, "maint --clean"))
		return "run= can only be maint or maint --clean";
	if (on && ardai_job_parse_bool(on) < 0)
		return "enabled= must be 1 or 0";
	if ((!prompt || !*prompt) && !run)
		return "It has no prompt";
	if (prompt && *prompt && run)
		return "It has both a prompt and run=";
	if (!at && !every)
		return "It needs times or an interval";
	if (at && every)
		return "It has both times and an interval";
	return NULL;
}

const char *
ardai_jobs_problem(const struct ardai_jobs *js, int i)
{
	const char *p = ardai_job_problem(&js->jobs[i]);
	int k;

	if (p)
		return p;
	/* ardaid keeps the first of two jobs with one name */
	for (k = 0; k < i; k++)
		if (!strcmp(js->jobs[k].name, js->jobs[i].name))
			return "A job above has the same name";
	return NULL;
}

/* --- scanning ---------------------------------------------------------------- */

enum role { R_OTHER, R_BLANK, R_COMMENT, R_HEADER, R_KEY };

struct line_info {
	enum role role;
	int key;      /* R_KEY: enum ardai_job_key, -1 for keys ardaid does not know */
	int section;  /* index of the section the line is in, -1 before the first one */
	size_t start, len;
};

struct scan {
	size_t n;
	struct line_info *lines;
	int n_sections;
	int *headers;   /* line of each section's header */
	char **names;   /* trimmed name, NULL when ardaid drops the section */
};

static void
scan_free(struct scan *s)
{
	int i;

	for (i = 0; i < s->n_sections; i++)
		free(s->names[i]);
	free(s->names);
	free(s->headers);
	free(s->lines);
}

static void
scan_text(struct scan *s, const char *text)
{
	size_t *starts, i, end;
	int sec = -1;

	memset(s, 0, sizeof *s);
	s->n = conffile_lines(text, &starts);
	s->lines = conffile_xmalloc((s->n + 1) * sizeof *s->lines);
	s->headers = conffile_xmalloc((s->n + 1) * sizeof *s->headers);
	s->names = conffile_xmalloc((s->n + 1) * sizeof *s->names);
	for (i = 0; i < s->n; i++) {
		struct line_info *li = &s->lines[i];
		char *copy, *l, *close, *eq;
		int k;

		end = i + 1 < s->n ? starts[i + 1] : strlen(text);
		li->start = starts[i];
		li->len = end - starts[i];
		li->key = -1;
		copy = conffile_xstrndup(text + li->start, li->len);
		l = conffile_trim(copy);
		if (!*l) {
			li->role = R_BLANK;
		} else if (*l == '#' || *l == ';') {
			li->role = R_COMMENT;
		} else if (*l == '[') {
			li->role = R_HEADER;
			sec = s->n_sections++;
			s->headers[sec] = (int)i;
			s->names[sec] = NULL;
			if ((close = strchr(l, ']'))) {
				*close = '\0';
				if (ardai_job_valid_name(conffile_trim(l + 1)))
					s->names[sec] = conffile_xstrdup(conffile_trim(l + 1));
			}
		} else if ((eq = strchr(l, '='))) {
			*eq = '\0';
			li->role = R_KEY;
			for (k = 0; k < ARDAI_JOB_NKEYS; k++)
				if (!strcmp(conffile_trim(l), key_names[k]))
					li->key = k;
		} else {
			li->role = R_OTHER;
		}
		li->section = sec;
		free(copy);
	}
	free(starts);
}

/* "09:00   # morning" is "09:00": a # or ; at the start or after a space starts a comment */
static void
strip_comment(char *v)
{
	char *p;

	for (p = v; *p; p++)
		if ((*p == '#' || *p == ';') && (p == v || isspace((unsigned char)p[-1]))) {
			*p = '\0';
			break;
		}
}

/* the value of a key line, trimmed and without its comment (but for prompt=), malloc'd */
static char *
line_value(const char *text, const struct line_info *li)
{
	char *copy = conffile_xstrndup(text + li->start, li->len), *v;

	v = conffile_trim(strchr(copy, '=') + 1);
	if (li->key != ARDAI_JOB_PROMPT)
		strip_comment(v);
	v = conffile_xstrdup(conffile_trim(v));
	free(copy);
	return v;
}

/* --- parsing ----------------------------------------------------------------- */

static void
job_free(struct ardai_job *j)
{
	int k;

	free(j->name);
	free(j->orig_name);
	for (k = 0; k < ARDAI_JOB_NKEYS; k++) {
		free(j->val[k]);
		free(j->orig[k]);
	}
	memset(j, 0, sizeof *j);
}

void
ardai_jobs_parse(struct ardai_jobs *js, const char *text)
{
	struct scan s;
	int *job_of, sec, k;
	size_t i;

	memset(js, 0, sizeof *js);
	js->text = conffile_xstrdup(text ? text : "");
	scan_text(&s, js->text);

	job_of = conffile_xmalloc(((size_t)s.n_sections + 1) * sizeof *job_of);
	for (sec = 0; sec < s.n_sections; sec++) {
		struct ardai_job *j;

		job_of[sec] = -1;
		if (!s.names[sec] || js->n >= ARDAI_JOBS_MAX) {
			js->skipped++;
			continue;
		}
		j = &js->jobs[js->n];
		j->name = conffile_xstrdup(s.names[sec]);
		j->orig_name = conffile_xstrdup(s.names[sec]);
		j->header_line = s.headers[sec];
		for (k = 0; k < ARDAI_JOB_NKEYS; k++)
			j->key_line[k] = -1;
		job_of[sec] = js->n++;
	}
	/* the last line of a key wins, as in ardaid */
	for (i = 0; i < s.n; i++) {
		struct line_info *li = &s.lines[i];
		struct ardai_job *j;

		if (li->role != R_KEY || li->key < 0 || li->section < 0 ||
		    job_of[li->section] < 0)
			continue;
		j = &js->jobs[job_of[li->section]];
		free(j->val[li->key]);
		free(j->orig[li->key]);
		j->val[li->key] = line_value(js->text, li);
		j->orig[li->key] = conffile_xstrdup(j->val[li->key]);
		j->key_line[li->key] = (int)i;
	}
	free(job_of);
	scan_free(&s);
}

int
ardai_jobs_load(struct ardai_jobs *js, const char *path)
{
	char *text = conffile_read(path);

	if (!text)
		return -1;
	ardai_jobs_parse(js, text);
	free(text);
	js->path = conffile_xstrdup(path);
	return 0;
}

void
ardai_jobs_free(struct ardai_jobs *js)
{
	int i;

	for (i = 0; i < js->n; i++)
		job_free(&js->jobs[i]);
	free(js->path);
	free(js->text);
	memset(js, 0, sizeof *js);
}

/* --- editing ----------------------------------------------------------------- */

int
ardai_jobs_find(const struct ardai_jobs *js, const char *name)
{
	int i;

	for (i = 0; i < js->n; i++)
		if (!strcmp(js->jobs[i].name, name))
			return i;
	return -1;
}

static int
check_name(const struct ardai_jobs *js, int self, const char *name)
{
	int other;

	if (!ardai_job_valid_name(name))
		return -1;
	other = ardai_jobs_find(js, name);
	if (other >= 0 && other != self)
		return -3;
	return 0;
}

int
ardai_jobs_add(struct ardai_jobs *js, const char *name)
{
	struct ardai_job *j;
	int rc = check_name(js, -1, name), k;

	if (rc)
		return rc;
	if (js->n >= ARDAI_JOBS_MAX)
		return -2;
	j = &js->jobs[js->n];
	memset(j, 0, sizeof *j);
	j->name = conffile_xstrdup(name);
	j->header_line = -1;
	for (k = 0; k < ARDAI_JOB_NKEYS; k++)
		j->key_line[k] = -1;
	j->val[ARDAI_JOB_AT] = conffile_xstrdup("09:00");
	return js->n++;
}

void
ardai_jobs_remove(struct ardai_jobs *js, int i)
{
	if (i < 0 || i >= js->n)
		return;
	job_free(&js->jobs[i]);
	memmove(&js->jobs[i], &js->jobs[i + 1], (size_t)(js->n - i - 1) * sizeof js->jobs[0]);
	js->n--;
	memset(&js->jobs[js->n], 0, sizeof js->jobs[0]);
}

int
ardai_jobs_rename(struct ardai_jobs *js, int i, const char *name)
{
	int rc;

	if (i < 0 || i >= js->n)
		return -1;
	if ((rc = check_name(js, i, name)))
		return rc;
	free(js->jobs[i].name);
	js->jobs[i].name = conffile_xstrdup(name);
	return 0;
}

void
ardai_jobs_set(struct ardai_jobs *js, int i, enum ardai_job_key k, const char *value)
{
	struct ardai_job *j;
	char *v, *p;

	if (i < 0 || i >= js->n || k < 0 || k >= ARDAI_JOB_NKEYS)
		return;
	j = &js->jobs[i];
	free(j->val[k]);
	j->val[k] = NULL;
	if (!value)
		return;
	v = conffile_xstrdup(value);
	for (p = v; *p; p++)
		if (*p == '\n' || *p == '\r' || *p == '\t')
			*p = ' ';
	if (strlen(v) > ARDAI_JOB_PROMPT_MAX)
		v[ARDAI_JOB_PROMPT_MAX] = '\0';
	p = conffile_trim(v);
	if (*p)
		j->val[k] = conffile_xstrdup(p);
	free(v);
}

void
ardai_jobs_set_enabled(struct ardai_jobs *js, int i, int on)
{
	struct ardai_job *j;
	const char *orig;

	if (i < 0 || i >= js->n)
		return;
	j = &js->jobs[i];
	orig = j->orig[ARDAI_JOB_ENABLED];
	/* going back to the loaded state leaves the line as it was */
	if (on && (!orig || ardai_job_parse_bool(orig) == 1))
		ardai_jobs_set(js, i, ARDAI_JOB_ENABLED, orig);
	else if (!on && orig && ardai_job_parse_bool(orig) == 0)
		ardai_jobs_set(js, i, ARDAI_JOB_ENABLED, orig);
	else
		ardai_jobs_set(js, i, ARDAI_JOB_ENABLED, on ? "1" : "0");
}

void
ardai_jobs_set_schedule(struct ardai_jobs *js, int i, enum ardai_job_key k, const char *value)
{
	if (k != ARDAI_JOB_AT && k != ARDAI_JOB_EVERY)
		return;
	ardai_jobs_set(js, i, k, value);
	ardai_jobs_set(js, i, k == ARDAI_JOB_AT ? ARDAI_JOB_EVERY : ARDAI_JOB_AT, NULL);
}

/* --- writing ----------------------------------------------------------------- */

static int
same(const char *a, const char *b)
{
	return (!a && !b) || (a && b && !strcmp(a, b));
}

static const struct ardai_job *
job_at_header(const struct ardai_jobs *js, int line)
{
	int i;

	for (i = 0; i < js->n; i++)
		if (js->jobs[i].header_line == line)
			return &js->jobs[i];
	return NULL;
}

static void
put_key(struct conffile_buf *b, int k, const char *v)
{
	conffile_buf_printf(b, "%s = %s\n", key_names[k], v);
}

/* settings the job has that no line holds yet, in a fixed order */
static void
put_new_keys(struct conffile_buf *b, const struct ardai_job *j)
{
	static const int order[] = { ARDAI_JOB_AT,     ARDAI_JOB_EVERY,  ARDAI_JOB_DAYS,
				     ARDAI_JOB_MODEL,  ARDAI_JOB_PROMPT, ARDAI_JOB_RUN,
				     ARDAI_JOB_ENABLED };
	size_t i;

	for (i = 0; i < sizeof order / sizeof order[0]; i++)
		if (j->val[order[i]] && j->key_line[order[i]] < 0)
			put_key(b, order[i], j->val[order[i]]);
}

static void
end_line(struct conffile_buf *b)
{
	if (b->len && b->s[b->len - 1] != '\n')
		conffile_buf_add(b, "\n", 1);
}

char *
ardai_jobs_render(const struct ardai_jobs *js)
{
	struct conffile_buf b = { 0 };
	struct scan s;
	const struct ardai_job *j;
	int *last_line, *drop_until, sec, i;
	size_t li;

	scan_text(&s, js->text);
	/* per section: its last setting line (new settings go after it), and for a removed job
	 * the line up to which it goes: its settings and the blank lines after them, while
	 * comments just above the next job stay with that job */
	last_line = conffile_xmalloc(((size_t)s.n_sections + 1) * sizeof *last_line);
	drop_until = conffile_xmalloc(((size_t)s.n_sections + 1) * sizeof *drop_until);
	for (sec = 0; sec < s.n_sections; sec++)
		last_line[sec] = drop_until[sec] = s.headers[sec];
	for (li = 0; li < s.n; li++) {
		sec = s.lines[li].section;
		if (sec < 0)
			continue;
		if (s.lines[li].role == R_KEY || s.lines[li].role == R_OTHER)
			last_line[sec] = drop_until[sec] = (int)li;
		else if (s.lines[li].role == R_BLANK && drop_until[sec] == (int)li - 1)
			drop_until[sec] = (int)li;
	}

	for (li = 0; li < s.n; li++) {
		const struct line_info *l = &s.lines[li];
		const char *src = js->text + l->start;

		sec = l->section;
		j = sec >= 0 && s.names[sec] ? job_at_header(js, s.headers[sec]) : NULL;
		if (sec >= 0 && s.names[sec] && !j) {
			/* a removed job */
			if ((int)li <= drop_until[sec])
				continue;
			conffile_buf_add(&b, src, l->len);
			continue;
		}
		if (!j) {
			conffile_buf_add(&b, src, l->len);
			continue;
		}
		if (l->role == R_HEADER && strcmp(j->name, j->orig_name)) {
			conffile_buf_printf(&b, "[%s]\n", j->name);
		} else if (l->role == R_KEY && l->key >= 0 &&
			   !same(j->val[l->key], j->orig[l->key])) {
			/* a changed setting: its last line gets the new value, others go */
			if (j->key_line[l->key] == (int)li && j->val[l->key])
				put_key(&b, l->key, j->val[l->key]);
		} else {
			conffile_buf_add(&b, src, l->len);
		}
		if ((int)li == last_line[sec]) {
			struct conffile_buf extra = { 0 };
			char *x;

			put_new_keys(&extra, j);
			x = conffile_buf_take(&extra);
			if (*x) {
				end_line(&b);
				conffile_buf_add(&b, x, strlen(x));
			}
			free(x);
		}
	}

	/* jobs added here */
	for (i = 0; i < js->n; i++) {
		j = &js->jobs[i];
		if (j->header_line >= 0)
			continue;
		end_line(&b);
		if (b.len)
			conffile_buf_add(&b, "\n", 1);
		conffile_buf_printf(&b, "[%s]\n", j->name);
		put_new_keys(&b, j);
	}
	free(last_line);
	free(drop_until);
	scan_free(&s);
	return conffile_buf_take(&b);
}

int
ardai_jobs_has_changes(const struct ardai_jobs *js)
{
	char *out = ardai_jobs_render(js);
	int diff = strcmp(out, js->text) != 0;

	free(out);
	return diff;
}

int
ardai_jobs_save(struct ardai_jobs *js)
{
	char *text, *path;
	int e;

	if (!js->path) {
		errno = EINVAL;
		return -1;
	}
	text = ardai_jobs_render(js);
	if (conffile_save(js->path, text, *js->text ? js->text : NULL, NEW_FILE_MODE) != 0) {
		e = errno;
		free(text);
		errno = e;
		return -1;
	}
	path = js->path;
	js->path = NULL;
	ardai_jobs_free(js);
	ardai_jobs_parse(js, text);
	js->path = path;
	free(text);
	return 0;
}
