#include <stdlib.h>
#include <string.h>

#include "conffile.h"
#include "powermenu_conf.h"

static const char *const canon[] = { "lock", "logout", "suspend", "hibernate",
				     "poweroff", "reboot", "renew", NULL };

char *
pmconf_default_path(void)
{
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	struct conffile_buf b = { 0 };

	if (xdg && *xdg)
		conffile_buf_printf(&b, "%s/phyos/powermenu/powermenu.conf", xdg);
	else if (home && *home)
		conffile_buf_printf(&b, "%s/.config/phyos/powermenu/powermenu.conf", home);
	else
		return NULL;
	return conffile_buf_take(&b);
}

/*
 * if line (len bytes, no newline) is "key = value", returns 1 and the offset and length of
 * the value (comment and spaces trimmed)
 */
static int
match(const char *line, size_t len, const char *key, size_t *voff, size_t *vlen)
{
	size_t klen = strlen(key), i = 0, e;

	while (i < len && (line[i] == ' ' || line[i] == '\t'))
		i++;
	if (len - i < klen || strncmp(line + i, key, klen))
		return 0;
	i += klen;
	while (i < len && (line[i] == ' ' || line[i] == '\t'))
		i++;
	if (i >= len || line[i] != '=')
		return 0;
	i++;
	while (i < len && (line[i] == ' ' || line[i] == '\t'))
		i++;
	e = i;
	while (e < len && line[e] != '#')
		e++;
	while (e > i && (line[e - 1] == ' ' || line[e - 1] == '\t' || line[e - 1] == '\r'))
		e--;
	*voff = i;
	*vlen = e - i;
	return 1;
}

/* the last line setting key: its start, and the value's place in the text; -1 when none */
static long
find_last(const char *text, const char *key, size_t *voff, size_t *vlen)
{
	size_t *starts = NULL, n, i, len, total = strlen(text), off, vl;
	long found = -1;

	n = conffile_lines(text, &starts);
	for (i = 0; i < n; i++) {
		len = (i + 1 < n ? starts[i + 1] : total) - starts[i];
		if (len && text[starts[i] + len - 1] == '\n')
			len--;
		if (match(text + starts[i], len, key, &off, &vl)) {
			found = (long)starts[i];
			*voff = starts[i] + off;
			*vlen = vl;
		}
	}
	free(starts);
	return found;
}

char *
pmconf_get(const char *text, const char *key)
{
	size_t off, len;

	if (!text || find_last(text, key, &off, &len) < 0)
		return NULL;
	return conffile_xstrndup(text + off, len);
}

char *
pmconf_set(const char *text, const char *key, const char *value)
{
	struct conffile_buf b = { 0 };
	size_t off, len, tlen;

	if (!text)
		text = "";
	tlen = strlen(text);
	if (find_last(text, key, &off, &len) >= 0) {
		conffile_buf_add(&b, text, off);
		conffile_buf_add(&b, value, strlen(value));
		conffile_buf_add(&b, text + off + len, tlen - off - len);
	} else {
		conffile_buf_add(&b, text, tlen);
		if (tlen && text[tlen - 1] != '\n')
			conffile_buf_add(&b, "\n", 1);
		conffile_buf_printf(&b, "%s = %s\n", key, value);
	}
	return conffile_buf_take(&b);
}

/* splits a "lock, logout poweroff" list into words; returns how many, at most max */
static size_t
words(const char *s, char **out, size_t max)
{
	size_t n = 0, l;

	while (s && *s && n < max) {
		s += strspn(s, " \t,");
		l = strcspn(s, " \t,");
		if (!l)
			break;
		out[n++] = conffile_xstrndup(s, l);
		s += l;
	}
	return n;
}

static int
canon_index(const char *id)
{
	int i;

	for (i = 0; canon[i]; i++)
		if (!strcmp(canon[i], id))
			return i;
	return 99;
}

int
pmconf_has_action(const char *actions, const char *id)
{
	char *w[32];
	size_t n = words(actions, w, 32), i;
	int has = 0;

	for (i = 0; i < n; i++) {
		has |= !strcmp(w[i], id);
		free(w[i]);
	}
	return has;
}

char *
pmconf_toggle_action(const char *actions, const char *id, int on)
{
	struct conffile_buf b = { 0 };
	char *w[32];
	size_t n = words(actions, w, 32), i;
	int placed = !on, ci = canon_index(id);

	for (i = 0; i < n; i++) {
		if (!strcmp(w[i], id)) {
			if (on && !placed) {
				conffile_buf_printf(&b, "%s%s", b.len ? " " : "", w[i]);
				placed = 1;
			}
			free(w[i]);
			continue;
		}
		if (!placed && canon_index(w[i]) > ci) {
			conffile_buf_printf(&b, "%s%s", b.len ? " " : "", id);
			placed = 1;
		}
		conffile_buf_printf(&b, "%s%s", b.len ? " " : "", w[i]);
		free(w[i]);
	}
	if (!placed)
		conffile_buf_printf(&b, "%s%s", b.len ? " " : "", id);
	return conffile_buf_take(&b);
}

int
pmconf_engine_is_gtk(const char *engine, int gtk_installed)
{
	if (engine && !strcmp(engine, "gtk"))
		return 1;
	if (engine && !strcmp(engine, "rofi"))
		return 0;
	return gtk_installed;
}
