/*
 * ardai_jobs — ardai's scheduled jobs in ~/.config/phyos/ardai/jobs.conf, for the Automation
 * page.
 *
 * ardaid (r0-zero/ardai master) reads the file again whenever it changes, so
 * nothing has to be restarted. Each INI section is a job:
 *
 *   [morning]
 *   at = 09:00, 13:30     local times, at most 8; or instead:
 *   every = 2h            s m h d, at least 5 minutes
 *   days = mon-fri        optional: mon,wed,fri | sat,sun | fri-mon | daily (the default)
 *   model = nemotron      optional: a local_model= name from ardai.conf, opus, sonnet,
 *                         haiku or default; unset runs on the model ardai uses now
 *   prompt = One line, the question ardai asks itself.
 *   run = maint           instead of prompt=: a built-in job ("maint" or "maint --clean")
 *   enabled = 0           optional: 0/1, no/yes, false/true, off/on
 *
 * A job needs a prompt or a run, and exactly one of at= or every=, or ardaid skips it; so it
 * does a second job with the same name. Values are read the way ardaid reads them: a "#" or
 * ";" after a space starts a comment, except in prompt=, which is taken whole.
 *
 * The file is the user's, so it is edited in place: lines of unchanged settings, comments and
 * blank lines stay as they are; a changed setting replaces its line, a new one goes after the
 * job's last setting, a new job goes at the end. This module does not depend on GTK.
 */
#ifndef ARDAI_JOBS_H
#define ARDAI_JOBS_H

#include <stddef.h>

#define ARDAI_JOBS_MAX 32          /* what ardaid runs; the page lists no more */
#define ARDAI_JOB_NAME_MAX 48
#define ARDAI_JOB_AT_MAX 8
#define ARDAI_JOB_EVERY_MIN 300    /* seconds */
#define ARDAI_JOB_PROMPT_MAX 2047
#define ARDAI_JOB_ALL_DAYS 0x7f    /* bit 0 Sunday ... bit 6 Saturday */

enum ardai_job_key {
	ARDAI_JOB_AT,
	ARDAI_JOB_EVERY,
	ARDAI_JOB_DAYS,
	ARDAI_JOB_MODEL,
	ARDAI_JOB_PROMPT,
	ARDAI_JOB_RUN,
	ARDAI_JOB_ENABLED,
	ARDAI_JOB_NKEYS
};

struct ardai_job {
	char *name;
	char *val[ARDAI_JOB_NKEYS];  /* value without comment, NULL when the job does not set it */
	/* as loaded; for a job added here every orig is NULL and header_line is -1 */
	char *orig_name;
	char *orig[ARDAI_JOB_NKEYS];
	int header_line;
	int key_line[ARDAI_JOB_NKEYS]; /* the line ardaid takes the value from, or -1 */
};

struct ardai_jobs {
	char *path;
	char *text;      /* file as loaded or last saved, "" when it did not exist */
	int n;
	struct ardai_job jobs[ARDAI_JOBS_MAX];
	int skipped;     /* sections the page cannot show: bad names, or more than 32 */
};

/* $XDG_CONFIG_HOME/phyos/ardai/jobs.conf (~/.config when unset), malloc'd; NULL with no HOME */
char *ardai_jobs_default_path(void);

/* --- value rules, the same as ardaid's -------------------------------------- */

/* letters, digits, - and _, shorter than 48 */
int ardai_job_valid_name(const char *name);
/* "09:00, 13:30": fills minutes after midnight (at most 8); count, or -1 */
int ardai_job_parse_at(const char *v, int *minutes);
/* "15m", "2h", "1d", "90s", a bare number is minutes, at most a year: seconds, or -1 */
long ardai_job_parse_every(const char *v);
/* "mon-fri", "sat,sun", "daily", "*", "": day mask, or -1 */
int ardai_job_parse_days(const char *v);
/* the shortest way to write a mask: NULL for every day, else a static string */
const char *ardai_job_days_text(int mask);
/* 1 / 0 for 1 true yes on / 0 false no off (any case), -1 for anything else */
int ardai_job_parse_bool(const char *v);
/* what ardaid says about the job alone, or NULL when it runs it ("has no prompt", ...) */
const char *ardai_job_problem(const struct ardai_job *j);
/* the same for job i in the list, which also catches a name used by a job above it */
const char *ardai_jobs_problem(const struct ardai_jobs *js, int i);
/* 1 when the job is on (enabled= unset or a true value) */
int ardai_job_enabled(const struct ardai_job *j);

/* --- file ------------------------------------------------------------------- */

void ardai_jobs_parse(struct ardai_jobs *js, const char *text);
/* 0, or -1 with errno set (ENOENT: no jobs.conf yet) */
int ardai_jobs_load(struct ardai_jobs *js, const char *path);
void ardai_jobs_free(struct ardai_jobs *js);

/* index of the job called name, or -1 */
int ardai_jobs_find(const struct ardai_jobs *js, const char *name);

/*
 * adds a job that runs at 09:00 every day, turned on, with an empty prompt; returns its
 * index, -1 for a bad name, -2 when the list is full, -3 when the name is taken
 */
int ardai_jobs_add(struct ardai_jobs *js, const char *name);
void ardai_jobs_remove(struct ardai_jobs *js, int i);
/* 0, or the same errors as ardai_jobs_add */
int ardai_jobs_rename(struct ardai_jobs *js, int i, const char *name);

/*
 * sets a value; NULL or "" removes the setting (days and model then fall back to every day
 * and the current model). Newlines in a prompt become spaces, since a prompt is one line.
 */
void ardai_jobs_set(struct ardai_jobs *js, int i, enum ardai_job_key k, const char *value);
/* turns the job on or off through enabled= */
void ardai_jobs_set_enabled(struct ardai_jobs *js, int i, int on);
/* switches between "at" and "every": the other one is removed */
void ardai_jobs_set_schedule(struct ardai_jobs *js, int i, enum ardai_job_key k,
			     const char *value);

/* the file's text with every change applied, malloc'd */
char *ardai_jobs_render(const struct ardai_jobs *js);
int ardai_jobs_has_changes(const struct ardai_jobs *js);
/* writes atomically (jobs.conf.bak keeps the old file), then reparses. 0, or -1 with errno */
int ardai_jobs_save(struct ardai_jobs *js);

#endif
