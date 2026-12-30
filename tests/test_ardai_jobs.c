/* tests for src/ardai_jobs.c */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ardai_jobs.h"
#include "conffile.h"

static int failures;

#define CHECK(cond)                                                              \
	do {                                                                     \
		if (!(cond)) {                                                   \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__,   \
				__LINE__, #cond);                                \
			failures++;                                              \
		}                                                                \
	} while (0)

#define CHECK_TEXT(got, want)                                                    \
	do {                                                                     \
		if (strcmp((got), (want))) {                                     \
			fprintf(stderr, "%s:%d: text differs\n--- got\n%s--- want\n%s---\n", \
				__FILE__, __LINE__, (got), (want));              \
			failures++;                                              \
		}                                                                \
	} while (0)

static const char sample[] =
	"# my jobs\n"
	"[morning]\n"
	"at = 09:00, 13:30\n"
	"days = mon-fri\n"
	"prompt = What failed in the journal since yesterday?\n"
	"\n"
	"# disk space, every two hours\n"
	"[disk]\n"
	"every = 2h\n"
	"prompt = How full are / and /data?\n"
	"enabled = 0\n"
	"\n"
	"[bad name!]\n"
	"at = 10:00\n"
	"prompt = skipped by ardaid\n";

static void
test_rules(void)
{
	int m[8];

	CHECK(ardai_job_parse_at("09:00, 13:30", m) == 2 && m[0] == 540 && m[1] == 810);
	CHECK(ardai_job_parse_at("9:5", m) == 1 && m[0] == 545);
	CHECK(ardai_job_parse_at("24:00", m) == -1);
	CHECK(ardai_job_parse_at("09:00 # comment", m) == -1); /* the caller strips comments */
	CHECK(ardai_job_parse_at("9:00 10:00", m) == 2);
	CHECK(ardai_job_parse_at("", m) == -1);
	CHECK(ardai_job_parse_at("1:00,2:00,3:00,4:00,5:00,6:00,7:00,8:00,9:00", NULL) == -1);
	CHECK(ardai_job_parse_every("2h") == 7200);
	CHECK(ardai_job_parse_every("15") == 900);
	CHECK(ardai_job_parse_every("1d") == 86400);
	CHECK(ardai_job_parse_every("2h # c") == -1); /* the caller strips comments */
	CHECK(ardai_job_parse_every("366d") == 366L * 86400);
	CHECK(ardai_job_parse_every("367d") == -1);
	CHECK(ardai_job_parse_bool("Yes") == 1 && ardai_job_parse_bool("off") == 0);
	CHECK(ardai_job_parse_bool("2") == -1);
	CHECK(ardai_job_parse_every("x") == -1);
	CHECK(ardai_job_parse_days("") == ARDAI_JOB_ALL_DAYS);
	CHECK(ardai_job_parse_days("daily") == ARDAI_JOB_ALL_DAYS);
	CHECK(ardai_job_parse_days("mon-fri") == 0x3e);
	CHECK(ardai_job_parse_days("sat,sun") == 0x41);
	CHECK(ardai_job_parse_days("fri-mon") == 0x63);
	CHECK(ardai_job_parse_days("monday") == 0x02);
	CHECK(ardai_job_parse_days("mo") == -1);
	CHECK(ardai_job_days_text(ARDAI_JOB_ALL_DAYS) == NULL);
	CHECK(!strcmp(ardai_job_days_text(0x3e), "mon-fri"));
	CHECK(!strcmp(ardai_job_days_text(0x41), "sat,sun"));
	CHECK(!strcmp(ardai_job_days_text(0x2a), "mon,wed,fri"));
	CHECK(!strcmp(ardai_job_days_text(0x3f), "sun-fri"));
	CHECK(!strcmp(ardai_job_days_text(0x63), "fri-mon"));
	CHECK(!strcmp(ardai_job_days_text(0x0e), "mon-wed"));
	CHECK(!strcmp(ardai_job_days_text(0x02), "mon"));
	CHECK(!strcmp(ardai_job_days_text(0x2e), "mon,tue,wed,fri"));
	for (int m = 1; m < ARDAI_JOB_ALL_DAYS; m++)
		CHECK(ardai_job_parse_days(ardai_job_days_text(m)) == m);
	CHECK(ardai_job_valid_name("morning_2-b"));
	CHECK(!ardai_job_valid_name("a b"));
	CHECK(!ardai_job_valid_name(""));
}

static void
test_parse(void)
{
	struct ardai_jobs js;
	const struct ardai_job *j;

	ardai_jobs_parse(&js, sample);
	CHECK(js.n == 2 && js.skipped == 1);
	j = &js.jobs[0];
	CHECK(!strcmp(j->name, "morning") && j->header_line == 1);
	CHECK(!strcmp(j->val[ARDAI_JOB_AT], "09:00, 13:30") && !j->val[ARDAI_JOB_EVERY]);
	CHECK(!strcmp(j->val[ARDAI_JOB_DAYS], "mon-fri") && !j->val[ARDAI_JOB_MODEL]);
	CHECK(ardai_job_enabled(j) && ardai_job_problem(j) == NULL);
	j = &js.jobs[1];
	CHECK(!strcmp(j->name, "disk") && !strcmp(j->val[ARDAI_JOB_EVERY], "2h"));
	CHECK(!ardai_job_enabled(j) && ardai_job_problem(j) == NULL);
	CHECK(ardai_jobs_find(&js, "disk") == 1 && ardai_jobs_find(&js, "x") == -1);
	CHECK(!ardai_jobs_has_changes(&js));
	ardai_jobs_free(&js);
}

static void
test_problems(void)
{
	struct ardai_jobs js;

	ardai_jobs_parse(&js, "[a]\nat = 09:00\n[b]\nprompt = x\n[c]\nat = 9:00\nevery = 1h\n"
			      "prompt = x\n[d]\nevery = 2m\nprompt = x\n[e]\nat = 09:00 # c\n"
			      "prompt = x\n");
	CHECK(js.n == 5);
	CHECK(!strcmp(ardai_job_problem(&js.jobs[0]), "It has no prompt"));
	CHECK(!strcmp(ardai_job_problem(&js.jobs[1]), "It needs times or an interval"));
	CHECK(!strcmp(ardai_job_problem(&js.jobs[2]), "It has both times and an interval"));
	CHECK(strstr(ardai_job_problem(&js.jobs[3]), "at least 5 minutes") != NULL);
	/* ardaid takes "# c" as a comment: the job is fine */
	CHECK(ardai_job_problem(&js.jobs[4]) == NULL);
	CHECK(!strcmp(js.jobs[4].val[ARDAI_JOB_AT], "09:00"));
	ardai_jobs_free(&js);
}

static void
test_master_rules(void)
{
	struct ardai_jobs js;
	char *out;

	ardai_jobs_parse(&js, "[a]\n"
			      "at = 09:00, 13:30   # morning and lunch\n"
			      "days = mon-fri ; weekdays\n"
			      "prompt = Is / over 90% full? # keep this\n"
			      "enabled = yes\n"
			      "[bakim]\n"
			      "every = 7d\n"
			      "run = maint --clean\n"
			      "[a]\n"
			      "at = 10:00\n"
			      "prompt = second a\n"
			      "[c]\n"
			      "at = 10:00\n"
			      "run = maint\n"
			      "prompt = both\n"
			      "enabled = maybe\n");
	CHECK(js.n == 4);
	CHECK(!strcmp(js.jobs[0].val[ARDAI_JOB_AT], "09:00, 13:30"));
	CHECK(!strcmp(js.jobs[0].val[ARDAI_JOB_DAYS], "mon-fri"));
	CHECK(!strcmp(js.jobs[0].val[ARDAI_JOB_PROMPT], "Is / over 90% full? # keep this"));
	CHECK(ardai_job_enabled(&js.jobs[0]) && ardai_jobs_problem(&js, 0) == NULL);
	CHECK(ardai_jobs_problem(&js, 1) == NULL);
	CHECK(!strcmp(ardai_jobs_problem(&js, 2), "A job above has the same name"));
	CHECK(!strcmp(ardai_jobs_problem(&js, 3), "enabled= must be 1 or 0"));
	ardai_jobs_set(&js, 3, ARDAI_JOB_ENABLED, NULL);
	CHECK(!strcmp(ardai_jobs_problem(&js, 3), "It has both a prompt and run="));

	/* an unchanged line keeps its comment; turning a "yes" job off writes enabled = 0 */
	ardai_jobs_set_enabled(&js, 0, 0);
	out = ardai_jobs_render(&js);
	CHECK(strstr(out, "at = 09:00, 13:30   # morning and lunch\n") != NULL);
	CHECK(strstr(out, "enabled = 0\n") != NULL && !strstr(out, "enabled = yes"));
	free(out);
	ardai_jobs_set_enabled(&js, 0, 1);
	CHECK(!strcmp(js.jobs[0].val[ARDAI_JOB_ENABLED], "yes")); /* on again: as loaded */
	ardai_jobs_free(&js);
}

static void
test_edit(void)
{
	struct ardai_jobs js;
	char *out;

	ardai_jobs_parse(&js, sample);
	ardai_jobs_set_enabled(&js, 1, 1);                         /* disk on: enabled = 1 */
	ardai_jobs_set(&js, 0, ARDAI_JOB_DAYS, NULL);              /* morning: every day */
	ardai_jobs_set(&js, 0, ARDAI_JOB_MODEL, "nemotron");       /* new setting */
	ardai_jobs_set(&js, 0, ARDAI_JOB_PROMPT, "Two\nlines ");   /* one line */
	CHECK(ardai_jobs_rename(&js, 1, "morning") == -3);
	CHECK(ardai_jobs_rename(&js, 1, "bad name") == -1);
	CHECK(ardai_jobs_rename(&js, 1, "space") == 0);
	CHECK(ardai_jobs_add(&js, "space") == -3);
	CHECK(ardai_jobs_add(&js, "evening") == 2);
	ardai_jobs_set(&js, 2, ARDAI_JOB_PROMPT, "Good night");
	ardai_jobs_set_schedule(&js, 2, ARDAI_JOB_EVERY, "6h");
	out = ardai_jobs_render(&js);
	CHECK_TEXT(out, "# my jobs\n"
			"[morning]\n"
			"at = 09:00, 13:30\n"
			"prompt = Two lines\n"
			"model = nemotron\n"
			"\n"
			"# disk space, every two hours\n"
			"[space]\n"
			"every = 2h\n"
			"prompt = How full are / and /data?\n"
			"enabled = 1\n"
			"\n"
			"[bad name!]\n"
			"at = 10:00\n"
			"prompt = skipped by ardaid\n"
			"\n"
			"[evening]\n"
			"every = 6h\n"
			"prompt = Good night\n");
	free(out);

	/* back to how it was loaded: nothing changes */
	ardai_jobs_free(&js);
	ardai_jobs_parse(&js, sample);
	ardai_jobs_set_enabled(&js, 1, 1);
	ardai_jobs_set_enabled(&js, 1, 0);
	ardai_jobs_set(&js, 0, ARDAI_JOB_DAYS, "mon-fri");
	CHECK(!ardai_jobs_has_changes(&js));

	/* removing a job keeps the comment that belongs to the next one */
	ardai_jobs_remove(&js, 0);
	out = ardai_jobs_render(&js);
	CHECK_TEXT(out, "# my jobs\n"
			"# disk space, every two hours\n"
			"[disk]\n"
			"every = 2h\n"
			"prompt = How full are / and /data?\n"
			"enabled = 0\n"
			"\n"
			"[bad name!]\n"
			"at = 10:00\n"
			"prompt = skipped by ardaid\n");
	free(out);
	ardai_jobs_free(&js);

	/* switching at to every, in a file without a final newline; duplicate keys collapse */
	ardai_jobs_parse(&js, "[a]\nat = 08:00\nat = 09:00\nprompt = x");
	ardai_jobs_set_schedule(&js, 0, ARDAI_JOB_EVERY, "1h");
	out = ardai_jobs_render(&js);
	CHECK_TEXT(out, "[a]\nprompt = x\nevery = 1h\n");
	free(out);
	ardai_jobs_free(&js);

	/* a new file */
	ardai_jobs_parse(&js, "");
	CHECK(ardai_jobs_add(&js, "a") == 0);
	ardai_jobs_set(&js, 0, ARDAI_JOB_PROMPT, "hi");
	out = ardai_jobs_render(&js);
	CHECK_TEXT(out, "[a]\nat = 09:00\nprompt = hi\n");
	free(out);
	ardai_jobs_free(&js);
}

static void
test_save(void)
{
	char dir[] = "/tmp/test_ardai_jobs.XXXXXX", path[256], bak[300], *text;
	struct ardai_jobs js;

	CHECK(mkdtemp(dir) != NULL);
	snprintf(path, sizeof path, "%s/phyos/ardai/jobs.conf", dir);
	snprintf(bak, sizeof bak, "%s.bak", path);
	CHECK(ardai_jobs_load(&js, path) == -1 && errno == ENOENT);
	ardai_jobs_parse(&js, "");
	js.path = strdup(path);
	ardai_jobs_add(&js, "a");
	ardai_jobs_set(&js, 0, ARDAI_JOB_PROMPT, "hi");
	CHECK(ardai_jobs_save(&js) == 0);
	CHECK(js.n == 1 && js.jobs[0].header_line == 0 && !ardai_jobs_has_changes(&js));
	ardai_jobs_free(&js);

	CHECK(ardai_jobs_load(&js, path) == 0);
	ardai_jobs_set_enabled(&js, 0, 0);
	CHECK(ardai_jobs_save(&js) == 0);
	text = conffile_read(bak);
	CHECK(text && !strcmp(text, "[a]\nat = 09:00\nprompt = hi\n"));
	free(text);
	text = conffile_read(path);
	CHECK(text && !strcmp(text, "[a]\nat = 09:00\nprompt = hi\nenabled = 0\n"));
	free(text);
	ardai_jobs_free(&js);
	unlink(path);
	unlink(bak);
}

int
main(void)
{
	test_rules();
	test_parse();
	test_problems();
	test_master_rules();
	test_edit();
	test_save();
	if (failures) {
		fprintf(stderr, "test_ardai_jobs: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_ardai_jobs: ok\n");
	return 0;
}
