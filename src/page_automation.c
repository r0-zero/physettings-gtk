/*
 * page_automation — ardai's service watchdog and scheduled jobs.
 *
 * The page only reads and writes ardai's own config files; ardaid does the work:
 *   - the watchdog lines in ~/.config/phyos/ardai/ardai.conf (see ardai_watch.h), which
 *     ardaid reads when it starts, so Apply restarts ardai when they change;
 *   - ~/.config/phyos/ardai/jobs.conf (see ardai_jobs.h), which ardaid reads again by
 *     itself whenever the file changes.
 * Like the other pages, every edit changes a working copy and shows the apply bar; Apply
 * writes the files in place, Revert reads them again. While ardaid runs, the page asks it
 * every few seconds how the watched services and the jobs are doing ({"op":"units"} and
 * {"op":"jobs"}) and shows that under each row.
 */
#include "page_automation.h"

#include <adwaita.h>
#include <errno.h>
#include <string.h>

#include "ardai.h"
#include "ardai_jobs.h"
#include "ardai_status.h"
#include "ardai_watch.h"
#include "window.h"

#define SELF_WRITE_US (1500 * G_USEC_PER_SEC / 1000)
#define POLL_SECONDS 5
#define LOCAL_MODELS_MAX 16

/* days in the order the toggles show them, Monday first; values are ardai's bits */
static const struct {
	const char *label, *tip;
	int bit;
} week[] = {
	{ "M", "Monday", 1 },   { "T", "Tuesday", 2 },  { "W", "Wednesday", 3 },
	{ "T", "Thursday", 4 }, { "F", "Friday", 5 },   { "S", "Saturday", 6 },
	{ "S", "Sunday", 0 },
};

/* models every job can use besides the local_model= ones; NULL is "unset" */
static const struct {
	const char *value, *label;
} fixed_models[] = {
	{ NULL, "The model ardai uses now" },
	{ "default", "Claude Code default" },
	{ "opus", "Opus" },
	{ "sonnet", "Sonnet" },
	{ "haiku", "Haiku" },
};

struct page {
	GtkWidget *root;
	GtkWidget *stack; /* "prefs" or "error" */
	GtkWidget *error;
	GtkWidget *revealer;
	GtkWidget *apply_sub;
	GtkWidget *daemon_row;
	GtkWidget *watch_group;
	GtkWidget *watch_empty;
	GtkWidget *watch_bad;
	GtkWidget *interval_row;
	GtkWidget *max_row;
	GtkWidget *jobs_group;
	GtkWidget *jobs_empty;
	GtkWidget *jobs_bad;
	GPtrArray *unit_rows;
	GPtrArray *job_rows;
	GFileMonitor *watch_mon;
	GFileMonitor *jobs_mon;
	GCancellable *cancel;
	struct ardai_watch watch;
	struct ardai_jobs jobs;
	char *watch_path;
	char *jobs_path;
	gboolean loaded;
	gboolean syncing; /* widgets are being set from the model */
	gint64 saved_at;
	guint reload_id;
	guint poll_id;
	gulong ardai_handler;
	char local_models[LOCAL_MODELS_MAX][64];
	int n_local;
	struct ardai_unit_state live_units[ARDAI_WATCH_MAX];
	int n_live_units; /* -1: not known */
	struct ardai_job_state live_jobs[ARDAI_JOBS_MAX];
	int n_live_jobs;
};

static void rebuild(struct page *pg, int expand_unit, int expand_job);
static void refresh_subtitles(struct page *pg);

/* --- helpers -------------------------------------------------------------- */

static int
row_index(gpointer obj)
{
	return GPOINTER_TO_INT(g_object_get_data(G_OBJECT(obj), "ps-index"));
}

static void
set_row_index(gpointer obj, int i)
{
	g_object_set_data(G_OBJECT(obj), "ps-index", GINT_TO_POINTER(i));
}

/* the expander row a child widget belongs to */
static GtkWidget *
owner_row(gpointer obj)
{
	return g_object_get_data(G_OBJECT(obj), "ps-row");
}

static GtkWidget *
group_new(const char *title, const char *desc)
{
	GtkWidget *g = adw_preferences_group_new();

	if (title)
		adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), title);
	if (desc)
		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(g), desc);
	return g;
}

#define ADD(group, row) adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), (row))

static GtkWidget *
notice_row_new(const char *title, const char *subtitle, const char *icon)
{
	GtkWidget *row = adw_action_row_new();

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	if (subtitle)
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
	adw_action_row_add_prefix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name(icon));
	return row;
}

/* "13:30" today, "Tue 13:30" within a week, "Jan 4 13:30" further away */
static char *
when_text(long t)
{
	g_autoptr(GDateTime) dt = g_date_time_new_from_unix_local(t);
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	GTimeSpan diff;

	if (!dt || !now)
		return g_strdup("?");
	diff = g_date_time_difference(dt, now);
	if (g_date_time_get_year(dt) == g_date_time_get_year(now) &&
	    g_date_time_get_day_of_year(dt) == g_date_time_get_day_of_year(now))
		return g_date_time_format(dt, "%H:%M");
	if (diff > -6 * G_TIME_SPAN_DAY && diff < 6 * G_TIME_SPAN_DAY)
		return g_date_time_format(dt, "%a %H:%M");
	return g_date_time_format(dt, "%b %e %H:%M");
}

/* --- apply bar -------------------------------------------------------------- */

static gboolean
has_changes(struct page *pg)
{
	return pg->loaded &&
	       (ardai_watch_has_changes(&pg->watch) || ardai_jobs_has_changes(&pg->jobs));
}

static void
update_apply(struct page *pg)
{
	gboolean watch = pg->loaded && ardai_watch_has_changes(&pg->watch);

	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), has_changes(pg));
	gtk_label_set_text(GTK_LABEL(pg->apply_sub),
			   watch ? "ardai restarts to pick up the watchdog changes"
				 : "ardai reads the jobs again by itself");
}

static void
changed(struct page *pg)
{
	refresh_subtitles(pg);
	update_apply(pg);
}

/* --- live state from ardaid --------------------------------------------------- */

static const struct ardai_unit_state *
live_unit(struct page *pg, const char *name)
{
	int i;

	for (i = 0; i < pg->n_live_units; i++)
		if (!strcmp(pg->live_units[i].unit, name))
			return &pg->live_units[i];
	return NULL;
}

static const struct ardai_job_state *
live_job(struct page *pg, const char *name)
{
	int i;

	for (i = 0; i < pg->n_live_jobs; i++)
		if (!strcmp(pg->live_jobs[i].name, name))
			return &pg->live_jobs[i];
	return NULL;
}

static void
on_units_answer(const char *line, gpointer data)
{
	struct page *pg = data;
	int n = line ? ardai_units_parse(line, pg->live_units, ARDAI_WATCH_MAX) : -1;

	pg->n_live_units = n < 0 ? -1 : n;
	refresh_subtitles(pg);
}

static void
on_jobs_answer(const char *line, gpointer data)
{
	struct page *pg = data;
	int n = line ? ardai_jobs_state_parse(line, pg->live_jobs, ARDAI_JOBS_MAX) : -1;

	pg->n_live_jobs = n < 0 ? -1 : n;
	refresh_subtitles(pg);
}

static void
poll_now(struct page *pg)
{
	if (ps_ardai_get_state(ps_ardai_get_default()) != PS_ARDAI_RUNNING) {
		pg->n_live_units = pg->n_live_jobs = -1;
		refresh_subtitles(pg);
		return;
	}
	ps_ardai_ask("{\"op\":\"units\"}", pg->cancel, on_units_answer, pg);
	ps_ardai_ask("{\"op\":\"jobs\"}", pg->cancel, on_jobs_answer, pg);
}

static gboolean
on_poll(gpointer data)
{
	poll_now(data);
	return G_SOURCE_CONTINUE;
}

static void
on_map(GtkWidget *w, gpointer data)
{
	struct page *pg = data;

	poll_now(pg);
	if (!pg->poll_id)
		pg->poll_id = g_timeout_add_seconds(POLL_SECONDS, on_poll, pg);
}

static void
on_unmap(GtkWidget *w, gpointer data)
{
	struct page *pg = data;

	g_clear_handle_id(&pg->poll_id, g_source_remove);
}

static void
on_ardai_changed(PsArdai *ardai, gpointer data)
{
	struct page *pg = data;
	const char *sub;

	switch (ps_ardai_get_state(ardai)) {
	case PS_ARDAI_RUNNING:
		sub = ps_ardai_get_busy(ardai) ? "Running, answering a question now" : "Running";
		break;
	case PS_ARDAI_STOPPED:
		sub = "Not running. Nothing here runs until you start it with "
		      "systemctl --user start ardai";
		break;
	default:
		sub = "Checking…";
		break;
	}
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->daemon_row), sub);
	if (gtk_widget_get_mapped(pg->root))
		poll_now(pg);
}

/* --- subtitles ----------------------------------------------------------------- */

static char *
unit_subtitle(struct page *pg, const struct ardai_watch_unit *u)
{
	const struct ardai_unit_state *st = pg->n_live_units >= 0 ? live_unit(pg, u->name) : NULL;
	const char *mode = u->auto_restart ? "Restarts it without asking"
					   : "Asks before restarting";
	g_autofree char *state = NULL;

	if (!u->enabled)
		return g_strdup("Off, ardai doesn't watch it");
	if (st && !strcmp(st->active, "failed") && st->asking)
		state = g_strdup("Failed, ardai is waiting for your approval to restart it");
	else if (st && !strcmp(st->active, "failed"))
		state = g_strdup_printf("Failed%s%s%s", st->result[0] ? " (" : "", st->result,
					st->result[0] ? ")" : "");
	else if (st && st->restarts > 0)
		state = g_strdup_printf("%s, restarted %d time%s this hour",
					!strcmp(st->active, "active") ? "Running" : st->active,
					st->restarts, st->restarts == 1 ? "" : "s");
	else if (st && !strcmp(st->active, "active"))
		state = g_strdup("Running");
	else if (st && !strcmp(st->active, "inactive"))
		state = g_strdup("Stopped by hand, ardai leaves it alone");
	else if (st && st->active[0])
		state = g_strdup(st->active);
	if (state)
		return g_strdup_printf("%s · %s", state, mode);
	return g_strdup(mode);
}

static char *
schedule_text(const struct ardai_job *j)
{
	GString *s = g_string_new(NULL);
	const char *days = j->val[ARDAI_JOB_DAYS];
	int mask = days ? ardai_job_parse_days(days) : ARDAI_JOB_ALL_DAYS;

	if (j->val[ARDAI_JOB_EVERY])
		g_string_append_printf(s, "Every %s", j->val[ARDAI_JOB_EVERY]);
	else if (j->val[ARDAI_JOB_AT])
		g_string_append_printf(s, "At %s", j->val[ARDAI_JOB_AT]);
	if (mask == 0x3e)
		g_string_append(s, " on weekdays");
	else if (mask == 0x41)
		g_string_append(s, " on weekends");
	else if (mask > 0 && mask != ARDAI_JOB_ALL_DAYS)
		g_string_append_printf(s, " on %s", ardai_job_days_text(mask));
	if (j->val[ARDAI_JOB_RUN])
		g_string_append(s, !strcmp(j->val[ARDAI_JOB_RUN], "maint --clean")
					   ? " · maintenance report and cleanup"
					   : " · maintenance report");
	else if (j->val[ARDAI_JOB_MODEL])
		g_string_append_printf(s, " · %s", j->val[ARDAI_JOB_MODEL]);
	return g_string_free(s, FALSE);
}

static char *
job_subtitle(struct page *pg, int i)
{
	const struct ardai_job *j = &pg->jobs.jobs[i];
	const char *problem = ardai_jobs_problem(&pg->jobs, i);
	const struct ardai_job_state *st;
	g_autofree char *sched = NULL, *when = NULL;

	if (problem)
		return g_strdup_printf("ardai skips this job: %s", problem);
	sched = schedule_text(j);
	if (!ardai_job_enabled(j))
		return g_strdup_printf("Off · %s", sched);
	st = pg->n_live_jobs >= 0 ? live_job(pg, j->name) : NULL;
	if (st && st->running)
		return g_strdup_printf("%s · running now", sched);
	if (st && st->next_run > 0) {
		when = when_text(st->next_run);
		return g_strdup_printf("%s · next %s", sched, when);
	}
	return g_steal_pointer(&sched);
}

static void
refresh_subtitles(struct page *pg)
{
	guint i;

	if (!pg->loaded)
		return;
	for (i = 0; i < pg->unit_rows->len; i++) {
		GtkWidget *row = g_ptr_array_index(pg->unit_rows, i);
		int k = row_index(row);
		g_autofree char *sub = NULL;

		if (k >= pg->watch.n)
			continue;
		sub = unit_subtitle(pg, &pg->watch.units[k]);
		adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(row), sub);
	}
	for (i = 0; i < pg->job_rows->len; i++) {
		GtkWidget *row = g_ptr_array_index(pg->job_rows, i), *run;
		const struct ardai_job *j;
		int k = row_index(row);
		g_autofree char *sub = NULL;
		gboolean problem;

		if (k >= pg->jobs.n)
			continue;
		j = &pg->jobs.jobs[k];
		problem = ardai_jobs_problem(&pg->jobs, k) != NULL;
		sub = job_subtitle(pg, k);
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), j->name);
		adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(row), sub);
		if (problem)
			gtk_widget_add_css_class(row, "job-problem");
		else
			gtk_widget_remove_css_class(row, "job-problem");
		/* "Run now" runs what ardaid has read: only a saved, unchanged job */
		run = g_object_get_data(G_OBJECT(row), "ps-run");
		if (run)
			gtk_widget_set_sensitive(run, !problem && j->header_line >= 0 &&
							      !ardai_jobs_has_changes(&pg->jobs) &&
							      pg->n_live_jobs >= 0);
	}
	gtk_widget_set_visible(pg->watch_empty, pg->watch.n == 0);
	gtk_widget_set_visible(pg->jobs_empty, pg->jobs.n == 0);
}

/* --- watchdog rows --------------------------------------------------------------- */

static void
on_unit_enabled(GObject *sw, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;

	if (pg->syncing)
		return;
	ardai_watch_set_enabled(&pg->watch, row_index(owner_row(sw)),
				gtk_switch_get_active(GTK_SWITCH(sw)));
	changed(pg);
}

static void
on_unit_auto(GObject *row, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;

	if (pg->syncing)
		return;
	ardai_watch_set_auto(&pg->watch, row_index(owner_row(row)),
			     adw_switch_row_get_active(ADW_SWITCH_ROW(row)));
	changed(pg);
}

static void
on_unit_remove(GtkButton *btn, gpointer data)
{
	struct page *pg = data;

	ardai_watch_remove(&pg->watch, row_index(owner_row(btn)));
	rebuild(pg, -1, -1);
	update_apply(pg);
}

static GtkWidget *
trash_row_new(const char *title, GtkWidget *owner, GCallback cb, struct page *pg)
{
	GtkWidget *row = adw_action_row_new();
	GtkWidget *rm = gtk_button_new_from_icon_name("user-trash-symbolic");

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	gtk_widget_add_css_class(rm, "flat");
	gtk_widget_add_css_class(rm, "destructive-action");
	gtk_widget_set_valign(rm, GTK_ALIGN_CENTER);
	gtk_widget_set_tooltip_text(rm, "Remove");
	g_object_set_data(G_OBJECT(rm), "ps-row", owner);
	g_signal_connect(rm, "clicked", cb, pg);
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), rm);
	return row;
}

static GtkWidget *
unit_row_new(struct page *pg, int i)
{
	const struct ardai_watch_unit *u = &pg->watch.units[i];
	GtkWidget *row = adw_expander_row_new(), *sw, *auto_row;

	set_row_index(row, i);
	/* names and values come from the file: shown as text, never as markup */
	adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), u->name);
	adw_expander_row_set_subtitle_lines(ADW_EXPANDER_ROW(row), 2);

	sw = gtk_switch_new();
	gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
	gtk_switch_set_active(GTK_SWITCH(sw), u->enabled);
	gtk_widget_set_tooltip_text(sw, "Watch this service");
	g_object_set_data(G_OBJECT(sw), "ps-row", row);
	g_signal_connect(sw, "notify::active", G_CALLBACK(on_unit_enabled), pg);
	adw_expander_row_add_suffix(ADW_EXPANDER_ROW(row), sw);

	auto_row = adw_switch_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(auto_row), "Restart it without asking");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(auto_row),
				    "Up to the hourly limit below; after that ardai asks first");
	adw_switch_row_set_active(ADW_SWITCH_ROW(auto_row), u->auto_restart);
	g_object_set_data(G_OBJECT(auto_row), "ps-row", row);
	g_signal_connect(auto_row, "notify::active", G_CALLBACK(on_unit_auto), pg);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), auto_row);

	adw_expander_row_add_row(ADW_EXPANDER_ROW(row),
				 trash_row_new("Stop watching this service", row,
					       G_CALLBACK(on_unit_remove), pg));
	return row;
}

static void
on_interval(GObject *row, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;

	if (pg->syncing)
		return;
	ardai_watch_set_interval(&pg->watch, (int)adw_spin_row_get_value(ADW_SPIN_ROW(row)));
	changed(pg);
}

static void
on_max_restarts(GObject *row, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;

	if (pg->syncing)
		return;
	ardai_watch_set_max_restarts(&pg->watch, (int)adw_spin_row_get_value(ADW_SPIN_ROW(row)));
	changed(pg);
}

/* --- job rows ---------------------------------------------------------------------- */

static struct ardai_job *
job_of(struct page *pg, gpointer obj)
{
	int i = row_index(owner_row(obj));

	return i >= 0 && i < pg->jobs.n ? &pg->jobs.jobs[i] : NULL;
}

static void
on_job_enabled(GObject *sw, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;

	if (pg->syncing)
		return;
	ardai_jobs_set_enabled(&pg->jobs, row_index(owner_row(sw)),
			       gtk_switch_get_active(GTK_SWITCH(sw)));
	changed(pg);
}

static void
mark_entry(GtkWidget *e, gboolean ok)
{
	if (ok)
		gtk_widget_remove_css_class(e, "error");
	else
		gtk_widget_add_css_class(e, "error");
}

static void
on_job_name(AdwEntryRow *e, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = owner_row(e);
	const char *name = gtk_editable_get_text(GTK_EDITABLE(e));
	int rc = ardai_jobs_rename(&pg->jobs, row_index(row), name);

	if (rc == -1)
		ps_toast(pg->root, "A job name can only have letters, digits, - and _");
	else if (rc == -3)
		ps_toast(pg->root, "Another job already has that name");
	mark_entry(GTK_WIDGET(e), rc == 0);
	if (rc != 0)
		return;
	changed(pg);
}

static void
on_job_text(GtkEditable *e, gpointer data)
{
	struct page *pg = data;
	struct ardai_job *j = job_of(pg, e);
	enum ardai_job_key k =
		(enum ardai_job_key)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(e), "ps-key"));
	const char *v = gtk_editable_get_text(e);
	int i = row_index(owner_row(e));
	gboolean ok = TRUE;

	if (pg->syncing || !j)
		return;
	if (k == ARDAI_JOB_AT) {
		ok = ardai_job_parse_at(v, NULL) > 0;
		ardai_jobs_set_schedule(&pg->jobs, i, k, v);
	} else if (k == ARDAI_JOB_EVERY) {
		ok = ardai_job_parse_every(v) >= ARDAI_JOB_EVERY_MIN;
		ardai_jobs_set_schedule(&pg->jobs, i, k, v);
	} else {
		ok = *v != '\0';
		ardai_jobs_set(&pg->jobs, i, k, v);
	}
	mark_entry(GTK_WIDGET(e), ok);
	changed(pg);
}

static void
sync_schedule_rows(GtkWidget *row, gboolean every)
{
	gtk_widget_set_visible(g_object_get_data(G_OBJECT(row), "ps-at"), !every);
	gtk_widget_set_visible(g_object_get_data(G_OBJECT(row), "ps-every"), every);
}

static void
on_job_kind(GObject *combo, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = owner_row(combo), *entry;
	gboolean every = adw_combo_row_get_selected(ADW_COMBO_ROW(combo)) == 1;

	sync_schedule_rows(row, every);
	if (pg->syncing)
		return;
	/* the visible entry's text becomes the schedule; the other kind is dropped */
	entry = g_object_get_data(G_OBJECT(row), every ? "ps-every" : "ps-at");
	on_job_text(GTK_EDITABLE(entry), pg);
}

static void
on_job_day(GtkToggleButton *btn, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = owner_row(btn);
	GtkWidget **days = g_object_get_data(G_OBJECT(row), "ps-days");
	int mask = 0;
	size_t d;

	if (pg->syncing)
		return;
	for (d = 0; d < G_N_ELEMENTS(week); d++)
		if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(days[d])))
			mask |= 1 << week[d].bit;
	if (mask == 0) {
		/* no day at all is not a schedule: keep this day on */
		pg->syncing = TRUE;
		gtk_toggle_button_set_active(btn, TRUE);
		pg->syncing = FALSE;
		return;
	}
	ardai_jobs_set(&pg->jobs, row_index(row), ARDAI_JOB_DAYS, ardai_job_days_text(mask));
	changed(pg);
}

static void
on_job_model(GObject *combo, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;
	GPtrArray *values = g_object_get_data(combo, "ps-values");
	guint sel = adw_combo_row_get_selected(ADW_COMBO_ROW(combo));

	if (pg->syncing || !values || sel >= values->len)
		return;
	ardai_jobs_set(&pg->jobs, row_index(owner_row(combo)), ARDAI_JOB_MODEL,
		       g_ptr_array_index(values, sel));
	changed(pg);
}

static void
on_job_remove(GtkButton *btn, gpointer data)
{
	struct page *pg = data;

	ardai_jobs_remove(&pg->jobs, row_index(owner_row(btn)));
	rebuild(pg, -1, -1);
	update_apply(pg);
}

struct run {
	struct page *pg;
	char *name;
};

static void
on_run_answer(const char *line, gpointer data)
{
	struct run *r = data;
	char msg[256] = "";
	g_autofree char *text = NULL;

	switch (line ? ardai_job_run_reply(line, msg, sizeof msg) : -1) {
	case 0:
		text = g_strdup_printf("ardai is running %s now. The answer shows in History",
				       r->name);
		break;
	case 1:
		text = g_strdup("ardai is busy with another question. Try again when it's done");
		break;
	case 2:
		text = g_strdup_printf("ardai didn't run it: %s", msg[0] ? msg : "unknown error");
		break;
	default:
		text = g_strdup("Couldn't reach ardai");
		break;
	}
	ps_toast(r->pg->root, text);
	poll_now(r->pg);
	g_free(r->name);
	g_free(r);
}

static void
on_job_run(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	struct ardai_job *j = job_of(pg, btn);
	g_autofree char *req = NULL;
	struct run *r;

	if (!j || !ardai_job_valid_name(j->name))
		return;
	/* the name is letters, digits, - and _ only, so it needs no JSON escaping */
	req = g_strdup_printf("{\"op\":\"job_run\",\"name\":\"%s\"}", j->name);
	r = g_new0(struct run, 1);
	r->pg = pg;
	r->name = g_strdup(j->name);
	ps_ardai_ask(req, pg->cancel, on_run_answer, r);
}

static GtkWidget *
job_entry_new(struct page *pg, GtkWidget *row, const char *title, enum ardai_job_key k,
	      const char *text)
{
	GtkWidget *e = adw_entry_row_new();

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(e), title);
	gtk_editable_set_text(GTK_EDITABLE(e), text ? text : "");
	g_object_set_data(G_OBJECT(e), "ps-row", row);
	g_object_set_data(G_OBJECT(e), "ps-key", GINT_TO_POINTER(k));
	g_signal_connect(e, "changed", G_CALLBACK(on_job_text), pg);
	return e;
}

static GtkWidget *
days_row_new(struct page *pg, GtkWidget *row, const struct ardai_job *j)
{
	GtkWidget *ar = adw_action_row_new(), *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	GtkWidget **days = g_new0(GtkWidget *, G_N_ELEMENTS(week));
	const char *v = j->val[ARDAI_JOB_DAYS];
	int mask = v ? ardai_job_parse_days(v) : ARDAI_JOB_ALL_DAYS;
	size_t d;

	if (mask < 0)
		mask = ARDAI_JOB_ALL_DAYS;
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ar), "Days");
	gtk_widget_add_css_class(box, "linked");
	gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
	for (d = 0; d < G_N_ELEMENTS(week); d++) {
		GtkWidget *b = gtk_toggle_button_new_with_label(week[d].label);

		gtk_widget_set_tooltip_text(b, week[d].tip);
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), (mask >> week[d].bit) & 1);
		g_object_set_data(G_OBJECT(b), "ps-row", row);
		g_signal_connect(b, "toggled", G_CALLBACK(on_job_day), pg);
		gtk_box_append(GTK_BOX(box), b);
		days[d] = b;
	}
	g_object_set_data_full(G_OBJECT(row), "ps-days", days, g_free);
	adw_action_row_add_suffix(ADW_ACTION_ROW(ar), box);
	return ar;
}

static GtkWidget *
model_row_new(struct page *pg, GtkWidget *row, const struct ardai_job *j)
{
	GtkWidget *combo = adw_combo_row_new();
	g_autoptr(GtkStringList) labels = gtk_string_list_new(NULL);
	GPtrArray *values = g_ptr_array_new_with_free_func(g_free);
	const char *cur = j->val[ARDAI_JOB_MODEL];
	guint sel = 0;
	gboolean known = FALSE;
	size_t i;
	int k;

	for (i = 0; i < G_N_ELEMENTS(fixed_models); i++) {
		gtk_string_list_append(labels, fixed_models[i].label);
		g_ptr_array_add(values, g_strdup(fixed_models[i].value));
		if ((!cur && !fixed_models[i].value) ||
		    (cur && fixed_models[i].value && !strcmp(cur, fixed_models[i].value))) {
			sel = values->len - 1;
			known = TRUE;
		}
	}
	for (k = 0; k < pg->n_local; k++) {
		g_autofree char *label = g_strdup_printf("%s (local)", pg->local_models[k]);

		gtk_string_list_append(labels, label);
		g_ptr_array_add(values, g_strdup(pg->local_models[k]));
		if (cur && !strcmp(cur, pg->local_models[k])) {
			sel = values->len - 1;
			known = TRUE;
		}
	}
	if (cur && !known) {
		g_autofree char *label = g_strdup_printf("%s (not in ardai.conf)", cur);

		gtk_string_list_append(labels, label);
		g_ptr_array_add(values, g_strdup(cur));
		sel = values->len - 1;
	}
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(combo), "Model");
	adw_combo_row_set_model(ADW_COMBO_ROW(combo), G_LIST_MODEL(labels));
	adw_combo_row_set_selected(ADW_COMBO_ROW(combo), sel);
	g_object_set_data_full(G_OBJECT(combo), "ps-values", values,
			       (GDestroyNotify)g_ptr_array_unref);
	g_object_set_data(G_OBJECT(combo), "ps-row", row);
	g_signal_connect(combo, "notify::selected", G_CALLBACK(on_job_model), pg);
	return combo;
}

static GtkWidget *
job_row_new(struct page *pg, int i)
{
	const struct ardai_job *j = &pg->jobs.jobs[i];
	GtkWidget *row = adw_expander_row_new(), *sw, *name, *kind, *at, *every, *prompt, *run_row,
		  *run;
	g_autoptr(GtkStringList) kinds = gtk_string_list_new(NULL);
	gboolean is_every = j->val[ARDAI_JOB_EVERY] != NULL;

	set_row_index(row, i);
	adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), j->name);
	adw_expander_row_set_subtitle_lines(ADW_EXPANDER_ROW(row), 2);

	sw = gtk_switch_new();
	gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
	gtk_switch_set_active(GTK_SWITCH(sw), ardai_job_enabled(j));
	gtk_widget_set_tooltip_text(sw, "Run this job");
	g_object_set_data(G_OBJECT(sw), "ps-row", row);
	g_signal_connect(sw, "notify::active", G_CALLBACK(on_job_enabled), pg);
	adw_expander_row_add_suffix(ADW_EXPANDER_ROW(row), sw);

	name = adw_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(name), "Name");
	gtk_editable_set_text(GTK_EDITABLE(name), j->name);
	adw_entry_row_set_show_apply_button(ADW_ENTRY_ROW(name), TRUE);
	g_object_set_data(G_OBJECT(name), "ps-row", row);
	g_signal_connect(name, "apply", G_CALLBACK(on_job_name), pg);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), name);

	if (j->val[ARDAI_JOB_RUN]) {
		/* a built-in job (run = maint) asks no question and ignores model= */
		prompt = adw_action_row_new();
		adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(prompt), FALSE);
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(prompt), "Built-in job");
		adw_action_row_set_subtitle(ADW_ACTION_ROW(prompt),
					    !strcmp(j->val[ARDAI_JOB_RUN], "maint --clean")
						    ? "ardai's maintenance report, then asks to clean up"
						    : "ardai's maintenance report");
	} else {
		prompt = job_entry_new(pg, row, "Prompt", ARDAI_JOB_PROMPT,
				       j->val[ARDAI_JOB_PROMPT]);
		mark_entry(prompt, j->val[ARDAI_JOB_PROMPT] != NULL);
	}
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), prompt);

	gtk_string_list_append(kinds, "At set times");
	gtk_string_list_append(kinds, "Every so often");
	kind = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(kind), "Runs");
	adw_combo_row_set_model(ADW_COMBO_ROW(kind), G_LIST_MODEL(kinds));
	adw_combo_row_set_selected(ADW_COMBO_ROW(kind), is_every ? 1 : 0);
	g_object_set_data(G_OBJECT(kind), "ps-row", row);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), kind);

	at = job_entry_new(pg, row, "Times, like 09:00, 13:30", ARDAI_JOB_AT,
			   j->val[ARDAI_JOB_AT] ? j->val[ARDAI_JOB_AT] : "09:00");
	every = job_entry_new(pg, row, "Every, like 30m, 2h or 1d", ARDAI_JOB_EVERY,
			      j->val[ARDAI_JOB_EVERY] ? j->val[ARDAI_JOB_EVERY] : "2h");
	gtk_widget_add_css_class(at, "monospace-entry");
	gtk_widget_add_css_class(every, "monospace-entry");
	g_object_set_data(G_OBJECT(row), "ps-at", at);
	g_object_set_data(G_OBJECT(row), "ps-every", every);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), at);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), every);
	sync_schedule_rows(row, is_every);
	if (is_every)
		mark_entry(every, ardai_job_parse_every(j->val[ARDAI_JOB_EVERY]) >=
					  ARDAI_JOB_EVERY_MIN);
	else if (j->val[ARDAI_JOB_AT])
		mark_entry(at, ardai_job_parse_at(j->val[ARDAI_JOB_AT], NULL) > 0);
	g_signal_connect(kind, "notify::selected", G_CALLBACK(on_job_kind), pg);

	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), days_row_new(pg, row, j));
	if (!j->val[ARDAI_JOB_RUN])
		adw_expander_row_add_row(ADW_EXPANDER_ROW(row), model_row_new(pg, row, j));

	run_row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(run_row), "Run it now");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(run_row),
				    "Works on a saved job while ardai is running and idle");
	run = gtk_button_new_from_icon_name("media-playback-start-symbolic");
	gtk_widget_add_css_class(run, "flat");
	gtk_widget_set_valign(run, GTK_ALIGN_CENTER);
	gtk_widget_set_tooltip_text(run, "Run now");
	g_object_set_data(G_OBJECT(run), "ps-row", row);
	g_signal_connect(run, "clicked", G_CALLBACK(on_job_run), pg);
	adw_action_row_add_suffix(ADW_ACTION_ROW(run_row), run);
	g_object_set_data(G_OBJECT(row), "ps-run", run);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), run_row);

	adw_expander_row_add_row(ADW_EXPANDER_ROW(row),
				 trash_row_new("Remove this job", row, G_CALLBACK(on_job_remove),
					       pg));
	return row;
}

/* --- rows ---------------------------------------------------------------------- */

static void
clear_rows(GtkWidget *group, GPtrArray *rows)
{
	guint i;

	for (i = 0; i < rows->len; i++)
		adw_preferences_group_remove(ADW_PREFERENCES_GROUP(group),
					     g_ptr_array_index(rows, i));
	g_ptr_array_set_size(rows, 0);
}

static void
rebuild(struct page *pg, int expand_unit, int expand_job)
{
	g_autofree char *bad_watch = NULL, *bad_jobs = NULL;
	int i;

	pg->syncing = TRUE;
	clear_rows(pg->watch_group, pg->unit_rows);
	clear_rows(pg->jobs_group, pg->job_rows);
	for (i = 0; i < pg->watch.n; i++) {
		GtkWidget *row = unit_row_new(pg, i);

		ADD(pg->watch_group, row);
		g_ptr_array_add(pg->unit_rows, row);
		if (i == expand_unit)
			adw_expander_row_set_expanded(ADW_EXPANDER_ROW(row), TRUE);
	}
	for (i = 0; i < pg->jobs.n; i++) {
		GtkWidget *row = job_row_new(pg, i);

		ADD(pg->jobs_group, row);
		g_ptr_array_add(pg->job_rows, row);
		if (i == expand_job)
			adw_expander_row_set_expanded(ADW_EXPANDER_ROW(row), TRUE);
	}
	adw_spin_row_set_value(ADW_SPIN_ROW(pg->interval_row), pg->watch.interval);
	adw_spin_row_set_value(ADW_SPIN_ROW(pg->max_row), pg->watch.max_restarts);

	gtk_widget_set_visible(pg->watch_bad, pg->watch.bad_lines > 0);
	if (pg->watch.bad_lines > 0) {
		bad_watch = g_strdup_printf("ardai skips %d watch line%s in ardai.conf",
					    pg->watch.bad_lines, pg->watch.bad_lines == 1 ? "" : "s");
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->watch_bad), bad_watch);
	}
	gtk_widget_set_visible(pg->jobs_bad, pg->jobs.skipped > 0);
	if (pg->jobs.skipped > 0) {
		bad_jobs = g_strdup_printf("ardai skips %d section%s in jobs.conf with a bad name",
					   pg->jobs.skipped, pg->jobs.skipped == 1 ? "" : "s");
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->jobs_bad), bad_jobs);
	}
	pg->syncing = FALSE;
	refresh_subtitles(pg);
}

/* --- adding ---------------------------------------------------------------------- */

struct add {
	struct page *pg;
	gboolean job; /* FALSE: a service */
	GtkWidget *entry;
	GtkWidget *hint;
	AdwAlertDialog *dialog;
};

static gboolean
add_check(struct add *a)
{
	const char *v = gtk_editable_get_text(GTK_EDITABLE(a->entry));
	char norm[128];
	const char *hint;
	gboolean ok;
	int i;

	if (!*v) {
		hint = " ";
		ok = FALSE;
	} else if (a->job) {
		ok = ardai_job_valid_name(v) && ardai_jobs_find(&a->pg->jobs, v) < 0;
		hint = !ardai_job_valid_name(v) ? "Letters, digits, - and _ only"
		       : ok			 ? " "
						 : "Another job already has that name";
	} else {
		ok = ardai_watch_normalize(v, norm, sizeof norm) == 0;
		hint = ok ? " " : "Letters, digits and @ . _ - : only";
		for (i = 0; ok && i < a->pg->watch.n; i++)
			if (!strcmp(a->pg->watch.units[i].name, norm)) {
				ok = FALSE;
				hint = "ardai already watches it";
			}
	}
	gtk_label_set_text(GTK_LABEL(a->hint), hint);
	adw_alert_dialog_set_response_enabled(a->dialog, "add", ok);
	return ok;
}

static void
on_add_changed(GtkEditable *e, gpointer data)
{
	add_check(data);
}

static void
on_add_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	struct add *a = data;
	struct page *pg = a->pg;
	const char *v = gtk_editable_get_text(GTK_EDITABLE(a->entry));
	int i;

	if (strcmp(response, "add") || !add_check(a))
		return;
	if (a->job) {
		i = ardai_jobs_add(&pg->jobs, v);
		if (i >= 0)
			rebuild(pg, -1, i);
	} else {
		i = ardai_watch_add(&pg->watch, v, 0);
		if (i >= 0)
			rebuild(pg, i, -1);
	}
	if (i == -2)
		ps_toast(pg->root, a->job ? "ardai runs at most 32 jobs"
					  : "ardai watches at most 16 services");
	update_apply(pg);
}

static void
on_add_activate(GtkEntry *e, gpointer data)
{
	struct add *a = data;

	if (add_check(a)) {
		on_add_response(a->dialog, "add", a);
		adw_dialog_close(ADW_DIALOG(a->dialog));
	}
}

static void
open_add(struct page *pg, gboolean job)
{
	struct add *a = g_new0(struct add, 1);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);

	a->pg = pg;
	a->job = job;
	a->dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(
		job ? "New job" : "Watch a service",
		job ? "A name for the job. You set when it runs and what ardai asks after this."
		    : "A systemd user service, like ardai-llm.service or picom. ardai restarts "
		      "it when it fails, after asking you."));
	g_object_set_data_full(G_OBJECT(a->dialog), "ps-add", a, g_free);
	adw_alert_dialog_add_responses(a->dialog, "cancel", "_Cancel", "add", "_Add", NULL);
	adw_alert_dialog_set_response_appearance(a->dialog, "add", ADW_RESPONSE_SUGGESTED);
	adw_alert_dialog_set_default_response(a->dialog, "add");
	adw_alert_dialog_set_close_response(a->dialog, "cancel");
	adw_alert_dialog_set_response_enabled(a->dialog, "add", FALSE);

	a->entry = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(a->entry), job ? "morning" : "picom.service");
	gtk_entry_set_activates_default(GTK_ENTRY(a->entry), FALSE);
	g_signal_connect(a->entry, "changed", G_CALLBACK(on_add_changed), a);
	g_signal_connect(a->entry, "activate", G_CALLBACK(on_add_activate), a);
	a->hint = gtk_label_new(" ");
	gtk_label_set_xalign(GTK_LABEL(a->hint), 0);
	gtk_widget_add_css_class(a->hint, "dim-label-small");
	gtk_box_append(GTK_BOX(box), a->entry);
	gtk_box_append(GTK_BOX(box), a->hint);
	adw_alert_dialog_set_extra_child(a->dialog, box);
	g_signal_connect(a->dialog, "response", G_CALLBACK(on_add_response), a);
	adw_dialog_present(ADW_DIALOG(a->dialog), pg->root);
	gtk_widget_grab_focus(a->entry);
}

static void
on_add_unit(GtkButton *btn, gpointer data)
{
	open_add(data, FALSE);
}

static void
on_add_job(GtkButton *btn, gpointer data)
{
	open_add(data, TRUE);
}

/* --- loading and saving ------------------------------------------------------------ */

static void
show_error(struct page *pg, const char *title, const char *desc)
{
	adw_status_page_set_title(ADW_STATUS_PAGE(pg->error), title);
	adw_status_page_set_description(ADW_STATUS_PAGE(pg->error), desc);
	gtk_stack_set_visible_child_name(GTK_STACK(pg->stack), "error");
	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), FALSE);
}

/* reads one file; a missing file is an empty one. FALSE with the error shown otherwise */
static gboolean
load_watch(struct page *pg)
{
	if (ardai_watch_load(&pg->watch, pg->watch_path) == 0)
		return TRUE;
	if (errno == ENOENT) {
		ardai_watch_parse(&pg->watch, "");
		pg->watch.path = g_strdup(pg->watch_path);
		return TRUE;
	}
	{
		g_autofree char *desc = g_strdup_printf("%s: %s", pg->watch_path, g_strerror(errno));

		show_error(pg, "Can't read ardai.conf", desc);
	}
	return FALSE;
}

static gboolean
load_jobs(struct page *pg)
{
	if (ardai_jobs_load(&pg->jobs, pg->jobs_path) == 0)
		return TRUE;
	if (errno == ENOENT) {
		ardai_jobs_parse(&pg->jobs, "");
		pg->jobs.path = g_strdup(pg->jobs_path);
		return TRUE;
	}
	{
		g_autofree char *desc = g_strdup_printf("%s: %s", pg->jobs_path, g_strerror(errno));

		show_error(pg, "Can't read jobs.conf", desc);
	}
	return FALSE;
}

static void
unload(struct page *pg)
{
	if (!pg->loaded)
		return;
	ardai_watch_free(&pg->watch);
	ardai_jobs_free(&pg->jobs);
	pg->loaded = FALSE;
}

static void
load(struct page *pg)
{
	unload(pg);
	if (!pg->watch_path || !pg->jobs_path) {
		show_error(pg, "Can't find ardai's settings", "Neither XDG_CONFIG_HOME nor HOME is set.");
		return;
	}
	if (!load_watch(pg))
		return;
	if (!load_jobs(pg)) {
		ardai_watch_free(&pg->watch);
		return;
	}
	pg->loaded = TRUE;
	pg->n_local = ardai_conf_local_models(pg->watch.text, pg->local_models, LOCAL_MODELS_MAX);
	rebuild(pg, -1, -1);
	gtk_stack_set_visible_child_name(GTK_STACK(pg->stack), "prefs");
	update_apply(pg);
}

/* the file on disk is still the one the page loaded; "" stands for a missing file */
static gboolean
unchanged_on_disk(const char *path, const char *loaded)
{
	g_autofree char *now = NULL;

	if (!g_file_get_contents(path, &now, NULL, NULL))
		return *loaded == '\0';
	return strcmp(now, loaded) == 0;
}

static void
on_restarted(GObject *src, GAsyncResult *res, gpointer data)
{
	struct page *pg = data;
	g_autoptr(GError) err = NULL;

	if (!g_subprocess_wait_check_finish(G_SUBPROCESS(src), res, &err)) {
		if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
			ps_toast(pg->root, "Saved, but ardai didn't restart. Run "
					   "systemctl --user restart ardai");
		return;
	}
	ps_toast(pg->root, "Saved. ardai restarted with the new watchdog settings");
	ps_ardai_refresh(ps_ardai_get_default());
}

/* ardaid reads the watchdog lines when it starts */
static void
restart_ardai(struct page *pg)
{
	PsArdai *ardai = ps_ardai_get_default();
	g_autoptr(GSubprocess) p = NULL;
	g_autoptr(GError) err = NULL;

	if (ps_ardai_get_state(ardai) != PS_ARDAI_RUNNING) {
		ps_toast(pg->root, "Saved. ardai uses it when it starts");
		return;
	}
	if (ps_ardai_get_busy(ardai) || ps_ardai_get_pending(ardai) > 0) {
		/* a restart now would cut off an answer or drop the approvals waiting */
		ps_toast(pg->root, "Saved. ardai is busy, so the watchdog changes start the next "
				   "time it restarts");
		return;
	}
	p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
			     &err, "systemctl", "--user", "try-restart", "ardai.service", NULL);
	if (!p) {
		ps_toast(pg->root, "Saved. Restart ardai to use the watchdog changes");
		return;
	}
	g_subprocess_wait_check_async(p, pg->cancel, on_restarted, pg);
}

static void
on_apply(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	gboolean watch, jobs;

	if (!pg->loaded)
		return;
	watch = ardai_watch_has_changes(&pg->watch);
	jobs = ardai_jobs_has_changes(&pg->jobs);
	/* never write over something ardai or a text editor changed meanwhile */
	if ((watch && !unchanged_on_disk(pg->watch_path, pg->watch.text)) ||
	    (jobs && !unchanged_on_disk(pg->jobs_path, pg->jobs.text))) {
		ps_toast(pg->root, "The file changed outside this page. Revert to load it, then "
				   "make your changes again");
		return;
	}
	pg->saved_at = g_get_monotonic_time();
	if (jobs && ardai_jobs_save(&pg->jobs) != 0) {
		g_autofree char *msg = g_strdup_printf("Couldn't save jobs.conf: %s",
						       g_strerror(errno));

		ps_toast(pg->root, msg);
		return;
	}
	if (watch && ardai_watch_save(&pg->watch) != 0) {
		g_autofree char *msg = g_strdup_printf("Couldn't save ardai.conf: %s",
						       g_strerror(errno));

		ps_toast(pg->root, msg);
		rebuild(pg, -1, -1);
		update_apply(pg);
		return;
	}
	rebuild(pg, -1, -1);
	update_apply(pg);
	if (watch)
		restart_ardai(pg);
	else if (jobs)
		ps_toast(pg->root, "Jobs saved. ardai picks them up by itself");
	poll_now(pg);
}

static void
on_revert(GtkButton *btn, gpointer data)
{
	load(data);
}

static gboolean
reload_cb(gpointer data)
{
	struct page *pg = data;

	pg->reload_id = 0;
	if (!has_changes(pg))
		load(pg);
	return G_SOURCE_REMOVE;
}

static void
on_monitor(GFileMonitor *m, GFile *file, GFile *other, GFileMonitorEvent ev, gpointer data)
{
	struct page *pg = data;

	if (g_get_monotonic_time() - pg->saved_at < SELF_WRITE_US)
		return;
	if (ev != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT && ev != G_FILE_MONITOR_EVENT_CREATED &&
	    ev != G_FILE_MONITOR_EVENT_DELETED && ev != G_FILE_MONITOR_EVENT_RENAMED &&
	    ev != G_FILE_MONITOR_EVENT_MOVED_IN)
		return;
	if (!pg->reload_id)
		pg->reload_id = g_timeout_add(300, reload_cb, pg);
}

static GFileMonitor *
monitor_new(struct page *pg, const char *path)
{
	g_autoptr(GFile) f = NULL;
	GFileMonitor *m;

	if (!path)
		return NULL;
	f = g_file_new_for_path(path);
	m = g_file_monitor_file(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (m)
		g_signal_connect(m, "changed", G_CALLBACK(on_monitor), pg);
	return m;
}

/* --- building -------------------------------------------------------------------- */

static GtkWidget *
apply_bar_new(struct page *pg)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), *text, *title, *revert, *apply;

	gtk_widget_add_css_class(box, "apply-bar");
	text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_hexpand(text, TRUE);
	gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
	title = gtk_label_new("Unsaved changes");
	gtk_widget_add_css_class(title, "title");
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	pg->apply_sub = gtk_label_new(NULL);
	gtk_widget_add_css_class(pg->apply_sub, "dim-label-small");
	gtk_label_set_xalign(GTK_LABEL(pg->apply_sub), 0);
	gtk_label_set_wrap(GTK_LABEL(pg->apply_sub), TRUE);
	gtk_box_append(GTK_BOX(text), title);
	gtk_box_append(GTK_BOX(text), pg->apply_sub);

	revert = gtk_button_new_with_mnemonic("_Revert");
	gtk_widget_set_valign(revert, GTK_ALIGN_CENTER);
	g_signal_connect(revert, "clicked", G_CALLBACK(on_revert), pg);
	apply = gtk_button_new_with_mnemonic("_Apply");
	gtk_widget_add_css_class(apply, "suggested-action");
	gtk_widget_add_css_class(apply, "pill");
	gtk_widget_set_valign(apply, GTK_ALIGN_CENTER);
	g_signal_connect(apply, "clicked", G_CALLBACK(on_apply), pg);

	gtk_box_append(GTK_BOX(box), text);
	gtk_box_append(GTK_BOX(box), revert);
	gtk_box_append(GTK_BOX(box), apply);

	pg->revealer = gtk_revealer_new();
	gtk_revealer_set_transition_type(GTK_REVEALER(pg->revealer),
					 GTK_REVEALER_TRANSITION_TYPE_SLIDE_UP);
	gtk_revealer_set_transition_duration(GTK_REVEALER(pg->revealer), 240);
	gtk_revealer_set_child(GTK_REVEALER(pg->revealer), box);
	return pg->revealer;
}

static GtkWidget *
add_button_new(const char *label, GCallback cb, struct page *pg)
{
	GtkWidget *btn = gtk_button_new(), *content = adw_button_content_new();

	adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(content), "list-add-symbolic");
	adw_button_content_set_label(ADW_BUTTON_CONTENT(content), label);
	gtk_button_set_child(GTK_BUTTON(btn), content);
	gtk_widget_add_css_class(btn, "flat");
	gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
	g_signal_connect(btn, "clicked", cb, pg);
	return btn;
}

static void
page_free(gpointer data)
{
	struct page *pg = data;

	g_cancellable_cancel(pg->cancel);
	g_clear_object(&pg->cancel);
	g_clear_handle_id(&pg->reload_id, g_source_remove);
	g_clear_handle_id(&pg->poll_id, g_source_remove);
	g_clear_signal_handler(&pg->ardai_handler, ps_ardai_get_default());
	if (pg->watch_mon)
		g_signal_handlers_disconnect_by_data(pg->watch_mon, pg);
	if (pg->jobs_mon)
		g_signal_handlers_disconnect_by_data(pg->jobs_mon, pg);
	g_clear_object(&pg->watch_mon);
	g_clear_object(&pg->jobs_mon);
	unload(pg);
	g_ptr_array_unref(pg->unit_rows);
	g_ptr_array_unref(pg->job_rows);
	g_free(pg->watch_path);
	g_free(pg->jobs_path);
	g_free(pg);
}

GtkWidget *
page_automation_new(void)
{
	struct page *pg = g_new0(struct page, 1);
	GtkWidget *prefs, *status, *settings, *row;
	PsArdai *ardai = ps_ardai_get_default();

	pg->watch_path = ardai_conf_default_path();
	pg->jobs_path = ardai_jobs_default_path();
	pg->unit_rows = g_ptr_array_new();
	pg->job_rows = g_ptr_array_new();
	pg->cancel = g_cancellable_new();
	pg->n_live_units = pg->n_live_jobs = -1;
	pg->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set_data_full(G_OBJECT(pg->root), "ps-page", pg, page_free);

	prefs = adw_preferences_page_new();
	gtk_widget_set_vexpand(prefs, TRUE);

	status = group_new(NULL, NULL);
	pg->daemon_row = notice_row_new("ardaid", NULL, "ps-ardai-symbolic");
	ADD(status, pg->daemon_row);

	pg->watch_group = group_new("Service watchdog",
				    "ardai looks at these user services and restarts the ones "
				    "that fail. A service you stopped yourself is left alone.");
	adw_preferences_group_set_header_suffix(
		ADW_PREFERENCES_GROUP(pg->watch_group),
		add_button_new("Add service", G_CALLBACK(on_add_unit), pg));
	pg->watch_empty = notice_row_new("No services watched", "The watchdog runs once one is on",
					 "dialog-information-symbolic");
	pg->watch_bad = notice_row_new("", "You can fix this by hand in ardai.conf",
				       "dialog-warning-symbolic");
	ADD(pg->watch_group, pg->watch_empty);
	ADD(pg->watch_group, pg->watch_bad);

	settings = group_new(NULL, NULL);
	pg->interval_row = row = adw_spin_row_new_with_range(ARDAI_WATCH_INTERVAL_MIN, 86400, 5);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "Check every");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), "Seconds between looks");
	g_signal_connect(row, "notify::value", G_CALLBACK(on_interval), pg);
	ADD(settings, row);
	pg->max_row = row = adw_spin_row_new_with_range(0, 60, 1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "Restarts without asking");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row),
				    "Per service and hour; after that ardai asks first");
	g_signal_connect(row, "notify::value", G_CALLBACK(on_max_restarts), pg);
	ADD(settings, row);

	pg->jobs_group = group_new("Scheduled jobs",
				   "Questions ardai asks itself at set times, each in a "
				   "conversation of its own. The answer shows in History with a "
				   "notification, and anything a job wants to change still waits "
				   "for your approval.");
	adw_preferences_group_set_header_suffix(ADW_PREFERENCES_GROUP(pg->jobs_group),
						add_button_new("Add job", G_CALLBACK(on_add_job), pg));
	pg->jobs_empty = notice_row_new("No jobs yet", NULL, "dialog-information-symbolic");
	pg->jobs_bad = notice_row_new("", "You can fix this by hand in jobs.conf",
				      "dialog-warning-symbolic");
	ADD(pg->jobs_group, pg->jobs_empty);
	ADD(pg->jobs_group, pg->jobs_bad);

	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(status));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(pg->watch_group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(settings));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(pg->jobs_group));

	pg->error = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(pg->error), "ps-automation-symbolic");

	pg->stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(pg->stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
	gtk_stack_add_named(GTK_STACK(pg->stack), prefs, "prefs");
	gtk_stack_add_named(GTK_STACK(pg->stack), pg->error, "error");
	gtk_widget_set_vexpand(pg->stack, TRUE);

	gtk_box_append(GTK_BOX(pg->root), pg->stack);
	gtk_box_append(GTK_BOX(pg->root), apply_bar_new(pg));

	pg->ardai_handler = g_signal_connect(ardai, "changed", G_CALLBACK(on_ardai_changed), pg);
	on_ardai_changed(ardai, pg);
	g_signal_connect(pg->root, "map", G_CALLBACK(on_map), pg);
	g_signal_connect(pg->root, "unmap", G_CALLBACK(on_unmap), pg);

	load(pg);
	pg->watch_mon = monitor_new(pg, pg->watch_path);
	pg->jobs_mon = monitor_new(pg, pg->jobs_path);
	return pg->root;
}
