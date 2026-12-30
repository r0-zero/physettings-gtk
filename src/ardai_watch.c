/*
 * ardai_watch — see ardai_watch.h.
 *
 * Every rule here follows ardaid's config.c and watch_conf.c (ardai master): a line is
 * "key=value" after trimming, "#" starts a comment line, watch_unit takes "NAME" or
 * "NAME auto" (sscanf "%s %s", so anything after the flag is ignored; a comment right after
 * the name is read as the flag and the line is skipped), a repeated name is skipped, and the
 * last valid watch_interval (at least 5) and watch_max_restarts (atoi at least 0) win.
 */
#include "ardai_watch.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conffile.h"

#define NEW_FILE_MODE 0600

/* --- names ------------------------------------------------------------------ */

int
ardai_watch_valid_name(const char *u)
{
	if (!u || !*u || strlen(u) >= 128 || *u == '-')
		return 0;
	for (; *u; u++)
		if (!(isalnum((unsigned char)*u) || strchr("@._-:", *u)))
			return 0;
	return 1;
}

int
ardai_watch_normalize(const char *name, char *out, size_t n)
{
	char buf[160];

	if (!name)
		return -1;
	snprintf(buf, sizeof buf, "%s", name);
	if (!ardai_watch_valid_name(buf))
		return -1;
	/* "picom" means picom.service, like systemctl itself */
	if (!strchr(buf, '.') && strlen(buf) + 8 < 128)
		strcat(buf, ".service");
	if (strlen(buf) >= n)
		return -1;
	snprintf(out, n, "%s", buf);
	return 0;
}

char *
ardai_conf_default_path(void)
{
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	struct conffile_buf b = { 0 };

	if (xdg && *xdg)
		conffile_buf_printf(&b, "%s/phyos/ardai/ardai.conf", xdg);
	else if (home && *home)
		conffile_buf_printf(&b, "%s/.config/phyos/ardai/ardai.conf", home);
	else
		return NULL;
	return conffile_buf_take(&b);
}

/* --- parsing ---------------------------------------------------------------- */

int
ardai_conf_local_models(const char *text, char (*names)[64], int max)
{
	size_t *starts, n, i, end;
	int found = 0;

	n = conffile_lines(text ? text : "", &starts);
	for (i = 0; i < n && found < max; i++) {
		char *line, *l, *eq, name[64], url[256];

		end = i + 1 < n ? starts[i + 1] : strlen(text);
		line = conffile_xstrndup(text + starts[i], end - starts[i]);
		l = conffile_trim(line);
		if (*l != '#' && (eq = strchr(l, '='))) {
			*eq = '\0';
			if (!strcmp(conffile_trim(l), "local_model") &&
			    sscanf(conffile_trim(eq + 1), "%63s %255s", name, url) == 2 &&
			    (!strncmp(url, "http://", 7) || !strncmp(url, "https://", 8)))
				snprintf(names[found++], 64, "%s", name);
		}
		free(line);
	}
	free(starts);
	return found;
}

/* splits one line into key and value the way ardaid does; 0, or -1 for no "=" */
static int
split_kv(char *line, char **key, char **value)
{
	char *eq = strchr(line, '=');

	if (!eq)
		return -1;
	*eq = '\0';
	*key = conffile_trim(line);
	*value = conffile_trim(eq + 1);
	return 0;
}

/* a watch_unit value: 0 with name and auto set, or -1 when ardaid would skip it */
static int
parse_unit(const char *value, char *name, size_t n, int *auto_restart)
{
	char raw[160], flag[32] = "";
	int k = sscanf(value, "%159s %31s", raw, flag);

	if (k < 1 || (k == 2 && strcmp(flag, "auto")))
		return -1;
	if (ardai_watch_normalize(raw, name, n) != 0)
		return -1;
	*auto_restart = k == 2;
	return 0;
}

static void
add_parsed(struct ardai_watch *w, const char *name, int auto_restart, int enabled, int line)
{
	struct ardai_watch_unit *u;
	int i;

	/* ardaid keeps one watcher per unit: a repeated name is skipped and left alone */
	for (i = 0; i < w->n; i++)
		if (!strcmp(w->units[i].name, name)) {
			w->bad_lines += enabled;
			return;
		}
	if (w->n >= ARDAI_WATCH_MAX) {
		w->bad_lines++;
		return;
	}
	u = &w->units[w->n++];
	snprintf(u->name, sizeof u->name, "%s", name);
	u->auto_restart = u->orig_auto = auto_restart;
	u->enabled = u->orig_enabled = enabled;
	u->line = line;
}

static void
parse_line(struct ardai_watch *w, const char *start, size_t len, int idx)
{
	char *line = conffile_xstrndup(start, len), *s, *key, *value, name[128];
	int enabled = 1, auto_restart, v;

	s = conffile_trim(line);
	if (*s == '#') {
		/* only "# watch_unit=..." is ours; every other comment is the user's */
		s = conffile_trim(s + 1);
		enabled = 0;
	}
	if (!*s || split_kv(s, &key, &value) != 0)
		goto out;

	if (!strcmp(key, "watch_unit")) {
		if (parse_unit(value, name, sizeof name, &auto_restart) == 0)
			add_parsed(w, name, auto_restart, enabled, idx);
		else if (enabled)
			w->bad_lines++;
	} else if (!enabled) {
		goto out;
	} else if (!strcmp(key, "watch_interval")) {
		v = atoi(value);
		if (v >= ARDAI_WATCH_INTERVAL_MIN) {
			w->interval = w->orig_interval = v;
			w->interval_line = idx;
		} else {
			w->bad_lines++;
		}
	} else if (!strcmp(key, "watch_max_restarts")) {
		v = atoi(value);
		if (v >= 0) {
			w->max_restarts = w->orig_max = v;
			w->max_line = idx;
		} else {
			w->bad_lines++;
		}
	}
out:
	free(line);
}

void
ardai_watch_parse(struct ardai_watch *w, const char *text)
{
	size_t *starts, n, i, end;

	memset(w, 0, sizeof *w);
	w->text = conffile_xstrdup(text ? text : "");
	w->interval = w->orig_interval = ARDAI_WATCH_INTERVAL_DEFAULT;
	w->max_restarts = w->orig_max = ARDAI_WATCH_RESTARTS_DEFAULT;
	w->interval_line = w->max_line = -1;

	n = conffile_lines(w->text, &starts);
	for (i = 0; i < n; i++) {
		end = i + 1 < n ? starts[i + 1] : strlen(w->text);
		parse_line(w, w->text + starts[i], end - starts[i], (int)i);
	}
	free(starts);
}

int
ardai_watch_load(struct ardai_watch *w, const char *path)
{
	char *text = conffile_read(path);

	if (!text)
		return -1;
	ardai_watch_parse(w, text);
	free(text);
	w->path = conffile_xstrdup(path);
	return 0;
}

void
ardai_watch_free(struct ardai_watch *w)
{
	free(w->path);
	free(w->text);
	memset(w, 0, sizeof *w);
}

/* --- editing ---------------------------------------------------------------- */

int
ardai_watch_enabled_count(const struct ardai_watch *w)
{
	int i, n = 0;

	for (i = 0; i < w->n; i++)
		n += w->units[i].enabled;
	return n;
}

int
ardai_watch_add(struct ardai_watch *w, const char *name, int auto_restart)
{
	char norm[128];
	int i;

	if (ardai_watch_normalize(name, norm, sizeof norm) != 0)
		return -1;
	for (i = 0; i < w->n; i++)
		if (!strcmp(w->units[i].name, norm))
			return -3;
	if (w->n >= ARDAI_WATCH_MAX)
		return -2;
	add_parsed(w, norm, auto_restart, 1, -1);
	return w->n - 1;
}

void
ardai_watch_remove(struct ardai_watch *w, int i)
{
	if (i < 0 || i >= w->n)
		return;
	memmove(&w->units[i], &w->units[i + 1], (size_t)(w->n - i - 1) * sizeof w->units[0]);
	w->n--;
}

void
ardai_watch_set_enabled(struct ardai_watch *w, int i, int on)
{
	if (i >= 0 && i < w->n)
		w->units[i].enabled = !!on;
}

void
ardai_watch_set_auto(struct ardai_watch *w, int i, int on)
{
	if (i >= 0 && i < w->n)
		w->units[i].auto_restart = !!on;
}

void
ardai_watch_set_interval(struct ardai_watch *w, int seconds)
{
	w->interval = seconds < ARDAI_WATCH_INTERVAL_MIN ? ARDAI_WATCH_INTERVAL_MIN : seconds;
}

void
ardai_watch_set_max_restarts(struct ardai_watch *w, int n)
{
	w->max_restarts = n < 0 ? 0 : n;
}

/* --- writing ---------------------------------------------------------------- */

static void
put_unit(struct conffile_buf *b, const struct ardai_watch_unit *u)
{
	conffile_buf_printf(b, "%swatch_unit=%s%s\n", u->enabled ? "" : "# ", u->name,
			    u->auto_restart ? " auto" : "");
}

static const struct ardai_watch_unit *
unit_from_line(const struct ardai_watch *w, int line)
{
	int i;

	for (i = 0; i < w->n; i++)
		if (w->units[i].line == line)
			return &w->units[i];
	return NULL;
}

/* what goes after the last watch line: units added here and values never set before */
static void
put_new(struct conffile_buf *b, const struct ardai_watch *w)
{
	int i;

	for (i = 0; i < w->n; i++)
		if (w->units[i].line < 0)
			put_unit(b, &w->units[i]);
	if (w->interval_line < 0 && w->interval != w->orig_interval)
		conffile_buf_printf(b, "watch_interval=%d\n", w->interval);
	if (w->max_line < 0 && w->max_restarts != w->orig_max)
		conffile_buf_printf(b, "watch_max_restarts=%d\n", w->max_restarts);
}

static int
has_new(const struct ardai_watch *w)
{
	struct conffile_buf b = { 0 };
	char *s;
	int any;

	put_new(&b, w);
	s = conffile_buf_take(&b);
	any = *s != '\0';
	free(s);
	return any;
}

char *
ardai_watch_render(const struct ardai_watch *w)
{
	struct conffile_buf b = { 0 };
	const struct ardai_watch_unit *u;
	struct ardai_watch fresh;
	size_t *starts, n, i, end, len;
	int anchor = -1, line, j, added = has_new(w);
	char *is_unit;

	n = conffile_lines(w->text, &starts);
	is_unit = conffile_xmalloc(n + 1);
	memset(is_unit, 0, n + 1);

	/* which lines were units, and the last line the watchdog owns: new lines go after it */
	ardai_watch_parse(&fresh, w->text);
	for (j = 0; j < fresh.n; j++) {
		is_unit[fresh.units[j].line] = 1;
		if (fresh.units[j].line > anchor)
			anchor = fresh.units[j].line;
	}
	if (fresh.interval_line > anchor)
		anchor = fresh.interval_line;
	if (fresh.max_line > anchor)
		anchor = fresh.max_line;
	ardai_watch_free(&fresh);

	for (i = 0; i < n; i++) {
		line = (int)i;
		end = i + 1 < n ? starts[i + 1] : strlen(w->text);
		len = end - starts[i];

		if (is_unit[i]) {
			u = unit_from_line(w, line);
			if (u && u->enabled == u->orig_enabled && u->auto_restart == u->orig_auto)
				conffile_buf_add(&b, w->text + starts[i], len);
			else if (u)
				put_unit(&b, u);
			/* a removed unit leaves no line */
		} else if (line == w->interval_line && w->interval != w->orig_interval) {
			conffile_buf_printf(&b, "watch_interval=%d\n", w->interval);
		} else if (line == w->max_line && w->max_restarts != w->orig_max) {
			conffile_buf_printf(&b, "watch_max_restarts=%d\n", w->max_restarts);
		} else {
			conffile_buf_add(&b, w->text + starts[i], len);
		}
		/* a last line without "\n" gets one before anything is written after it */
		if (added && b.len && b.s[b.len - 1] != '\n' &&
		    (line == anchor || (anchor < 0 && i + 1 == n)))
			conffile_buf_add(&b, "\n", 1);
		if (line == anchor)
			put_new(&b, w);
	}
	free(starts);
	free(is_unit);

	if (anchor < 0 && added) {
		if (b.len > 0)
			conffile_buf_add(&b, "\n", 1);
		conffile_buf_printf(&b, "# Service watchdog: restarts these user services when "
				    "they fail (\"auto\": without asking)\n");
		put_new(&b, w);
	}
	return conffile_buf_take(&b);
}

int
ardai_watch_has_changes(const struct ardai_watch *w)
{
	char *out = ardai_watch_render(w);
	int diff = strcmp(out, w->text) != 0;

	free(out);
	return diff;
}

int
ardai_watch_save(struct ardai_watch *w)
{
	char *text, *path;
	int e;

	if (!w->path) {
		errno = EINVAL;
		return -1;
	}
	text = ardai_watch_render(w);
	if (conffile_save(w->path, text, *w->text ? w->text : NULL, NEW_FILE_MODE) != 0) {
		e = errno;
		free(text);
		errno = e;
		return -1;
	}
	path = w->path;
	w->path = NULL;
	ardai_watch_free(w);
	ardai_watch_parse(w, text);
	w->path = path;
	free(text);
	return 0;
}
