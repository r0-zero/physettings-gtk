/*
 * rules — reads and writes pdwm's window rules file. See rules.h.
 *
 * Only what a Rule initializer holds is understood: comments, string literals and brackets,
 * so a comma inside "a, b" or SPTAG(0) does not split an entry. Both layouts are read: the
 * one-entry-per-line file pdwm ships and the single-line file pdwmc -b writes. Entries are
 * written back one per line.
 */
#include "rules.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conffile.h"

#define xstrdup conffile_xstrdup
#define xstrndup conffile_xstrndup

/* the column names rules_format() writes above the entries */
#define COLUMNS_COMMENT                                                                    \
	"/* class, instance, title, tags, isfloating, isterminal, iscentered, noswallow, "  \
	"managedsize, monitor */"

static const char *const flag_names[RULE_NFLAGS] = {
	"isfloating", "isterminal", "iscentered", "noswallow", "managedsize",
};

/* --- small helpers ------------------------------------------------------ */

static char *
errorf(const char *fmt, ...)
{
	va_list ap;
	char *s = NULL;

	va_start(ap, fmt);
	if (vasprintf(&s, fmt, ap) < 0)
		s = NULL;
	va_end(ap);
	return s ? s : xstrdup("out of memory");
}

/* copy of s[0..n) without the white space around it */
static char *
trimmed(const char *s, size_t n)
{
	while (n && isspace((unsigned char)*s)) {
		s++;
		n--;
	}
	while (n && isspace((unsigned char)s[n - 1]))
		n--;
	return xstrndup(s, n);
}

static int
line_of(const char *text, const char *p)
{
	int line = 1;

	for (; text < p && *text; text++)
		if (*text == '\n')
			line++;
	return line;
}

/* --- scanning C text ------------------------------------------------------ */

/* p at a quote; returns the character after the closing quote, or NULL if unterminated */
static const char *
skip_literal(const char *p)
{
	char q = *p++;

	while (*p && *p != q && *p != '\n') {
		if (*p == '\\' && p[1])
			p++;
		p++;
	}
	return *p == q ? p + 1 : NULL;
}

/* p at "/" "*" or "//"; returns the character after the comment, or NULL if unterminated */
static const char *
skip_comment(const char *p)
{
	if (p[1] == '/') {
		const char *nl = strchr(p, '\n');

		return nl ? nl : p + strlen(p);
	}
	p = strstr(p + 2, "*/");
	return p ? p + 2 : NULL;
}

static int
is_comment(const char *p)
{
	return p[0] == '/' && (p[1] == '*' || p[1] == '/');
}

static int
is_ident_char(char c)
{
	return isalnum((unsigned char)c) || c == '_';
}

/* first '{' that opens the initializer of "rules[...] =", or NULL */
static const char *
find_list(const char *text)
{
	const char *p = text;

	while (*p) {
		if (is_comment(p)) {
			p = skip_comment(p);
			if (!p)
				return NULL;
			continue;
		}
		if (*p == '"' || *p == '\'') {
			p = skip_literal(p);
			if (!p)
				return NULL;
			continue;
		}
		if (!strncmp(p, "rules", 5) && (p == text || !is_ident_char(p[-1])) &&
		    !is_ident_char(p[5])) {
			const char *q = p + 5;

			while (isspace((unsigned char)*q))
				q++;
			if (*q == '[') {
				q = strchr(q, ']');
				if (!q)
					return NULL;
				q++;
				while (isspace((unsigned char)*q))
					q++;
				if (*q == '=') {
					q++;
					while (isspace((unsigned char)*q))
						q++;
					if (*q == '{')
						return q;
				}
			}
		}
		p++;
	}
	return NULL;
}

/*
 * p just after an entry's '{'. Splits the fields at top-level commas into out (up to max)
 * and returns the character after the matching '}', or NULL with *why set.
 */
static const char *
split_entry(const char *p, char **out, int max, int *nout, const char **why)
{
	const char *start = p;
	int depth = 0, n = 0;

	for (;;) {
		if (!*p) {
			*why = p;
			return NULL;
		}
		if (is_comment(p)) {
			p = skip_comment(p);
			if (!p) {
				*why = start;
				return NULL;
			}
			continue;
		}
		if (*p == '"' || *p == '\'') {
			const char *q = skip_literal(p);

			if (!q) {
				*why = p;
				return NULL;
			}
			p = q;
			continue;
		}
		if (*p == '(' || *p == '{' || *p == '[') {
			depth++;
		} else if (*p == ')' || *p == ']' || (*p == '}' && depth > 0)) {
			depth--;
		} else if ((*p == ',' && depth == 0) || *p == '}') {
			char *f = trimmed(start, (size_t)(p - start));

			if (*p == '}' && !*f && n > 0) { /* "{ a, b, }" */
				free(f);
			} else if (n < max) {
				out[n++] = f;
			} else {
				free(f);
				n++;
			}
			if (*p == '}') {
				*nout = n;
				return p + 1;
			}
			start = p + 1;
		}
		p++;
	}
}

/* --- C strings ------------------------------------------------------------ */

/*
 * the value of a field that is one string literal, or of several next to each other
 * ("a" "b"); NULL when s is anything else
 */
static char *
c_unquote(const char *s)
{
	struct conffile_buf b = { 0 };
	const char *p = s;

	while (isspace((unsigned char)*p))
		p++;
	if (*p != '"')
		return NULL;
	while (*p == '"') {
		p++;
		while (*p && *p != '"') {
			char c = *p++;

			if (c == '\\' && *p) {
				c = *p++;
				switch (c) {
				case 'n': c = '\n'; break;
				case 't': c = '\t'; break;
				case '0': c = '\0'; break;
				default: break; /* \" \\ \' stand for themselves */
				}
				if (!c) {
					free(conffile_buf_take(&b));
					return NULL;
				}
			}
			conffile_buf_add(&b, &c, 1);
		}
		if (*p != '"') {
			free(conffile_buf_take(&b));
			return NULL;
		}
		p++;
		while (isspace((unsigned char)*p))
			p++;
	}
	if (*p) {
		free(conffile_buf_take(&b));
		return NULL;
	}
	return conffile_buf_take(&b);
}

static char *
c_quote(const char *s)
{
	struct conffile_buf b = { 0 };

	conffile_buf_add(&b, "\"", 1);
	for (; *s; s++) {
		if (*s == '"' || *s == '\\')
			conffile_buf_printf(&b, "\\%c", *s);
		else if (*s == '\n')
			conffile_buf_add(&b, "\\n", 2);
		else if (*s == '\t')
			conffile_buf_add(&b, "\\t", 2);
		else
			conffile_buf_add(&b, s, 1);
	}
	conffile_buf_add(&b, "\"", 1);
	return conffile_buf_take(&b);
}

/* a whole-number field: "1", "-1", "True" and "False" as dwm configs write them */
static int
parse_int(const char *s, int *out)
{
	char *end;
	long v;

	if (!strcmp(s, "True") || !strcmp(s, "true")) {
		*out = 1;
		return 0;
	}
	if (!strcmp(s, "False") || !strcmp(s, "false")) {
		*out = 0;
		return 0;
	}
	errno = 0;
	v = strtol(s, &end, 0);
	if (errno || end == s || *end || v < -1000 || v > 1000)
		return -1;
	*out = (int)v;
	return 0;
}

/* --- reading ---------------------------------------------------------------- */

char *
rules_default_path(void)
{
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");

	/* the same place pdwmc's set_dwm_data_dir() picks */
	if (xdg && *xdg)
		return errorf("%s/phyos/pdwm/rules", xdg);
	if (home && *home)
		return errorf("%s/.config/phyos/pdwm/rules", home);
	return NULL;
}

static void
add_comment(char **dst, const char *p, size_t n)
{
	char *c = trimmed(p, n);
	char *joined;

	if (!*dst) {
		*dst = c;
		return;
	}
	joined = errorf("%s\n%s", *dst, c);
	free(*dst);
	free(c);
	*dst = joined;
}

static void
rule_free(struct win_rule *r)
{
	int i;

	for (i = 0; i < RULE_NMATCH; i++) {
		free(r->match[i]);
		free(r->match_raw[i]);
	}
	free(r->tags);
	free(r->comment);
	free(r->trail);
}

static struct win_rule *
push_rule(struct rules *rules)
{
	struct win_rule *r;

	rules->rules = realloc(rules->rules, (rules->len + 1) * sizeof(*rules->rules));
	if (!rules->rules)
		abort();
	r = &rules->rules[rules->len++];
	memset(r, 0, sizeof(*r));
	return r;
}

/* fills r from the 10 fields in f (which it takes); -1 with *what naming the bad field */
static int
fill_rule(struct win_rule *r, char **f, const char **what)
{
	int i, ok = 0;

	for (i = 0; i < RULE_NMATCH; i++) {
		if (!strcmp(f[i], "NULL") || !strcmp(f[i], "0")) {
			r->match[i] = NULL;
		} else if ((r->match[i] = c_unquote(f[i])) == NULL) {
			r->match_raw[i] = xstrdup(f[i]);
		} else if (!*r->match[i]) {
			/* "" is a substring of everything, the same as NULL */
			free(r->match[i]);
			r->match[i] = NULL;
		}
	}
	r->tags = xstrdup(f[3]);
	for (i = 0; i < RULE_NFLAGS; i++) {
		if (parse_int(f[4 + i], &r->flags[i]) != 0) {
			*what = flag_names[i];
			ok = -1;
			goto done;
		}
	}
	if (parse_int(f[9], &r->monitor) != 0) {
		*what = "monitor";
		ok = -1;
	}
done:
	for (i = 0; i < 10; i++)
		free(f[i]);
	return ok;
}

int
rules_parse(struct rules *rules, const char *text, char **err)
{
	const char *open = find_list(text), *p;
	char *comment = NULL;
	int last_line = -1; /* line where the previous entry ended */

	memset(rules, 0, sizeof(*rules));
	*err = NULL;
	if (!open) {
		*err = xstrdup("there is no \"rules[] = { ... }\" list in it");
		return -1;
	}
	rules->head = xstrndup(text, (size_t)(open - text + 1));
	p = open + 1;
	for (;;) {
		while (isspace((unsigned char)*p))
			p++;
		if (!*p) {
			*err = errorf("line %d: the rules list never closes", line_of(text, p));
			goto fail;
		}
		if (is_comment(p)) {
			const char *end = skip_comment(p);

			if (!end) {
				*err = errorf("line %d: a comment never closes", line_of(text, p));
				goto fail;
			}
			if (rules->len && line_of(text, p) == last_line &&
			    !rules->rules[rules->len - 1].trail)
				add_comment(&rules->rules[rules->len - 1].trail, p,
					    (size_t)(end - p));
			else
				add_comment(&comment, p, (size_t)(end - p));
			p = end;
			continue;
		}
		if (*p == '#') {
			*err = errorf("line %d: preprocessor lines inside the list can only be "
				      "edited by hand", line_of(text, p));
			goto fail;
		}
		if (*p == '}') {
			rules->end_comment = comment;
			comment = NULL;
			rules->tail = xstrdup(p);
			return 0;
		}
		if (*p == '{') {
			char *f[10] = { 0 };
			const char *why = NULL, *what = NULL, *end;
			struct win_rule *r;
			int n = 0, i;

			end = split_entry(p + 1, f, 10, &n, &why);
			if (!end) {
				for (i = 0; i < 10; i++)
					free(f[i]);
				*err = errorf("line %d: an entry never closes", line_of(text, why));
				goto fail;
			}
			if (n != 10) {
				for (i = 0; i < 10; i++)
					free(f[i]);
				*err = errorf("line %d: an entry has %d fields, pdwm's Rule has 10 "
					      "(class, instance, title, tags, isfloating, isterminal, "
					      "iscentered, noswallow, managedsize, monitor)",
					      line_of(text, p), n);
				goto fail;
			}
			r = push_rule(rules);
			if (fill_rule(r, f, &what) != 0) {
				*err = errorf("line %d: %s is not a number", line_of(text, p), what);
				goto fail;
			}
			r->comment = comment;
			comment = NULL;
			last_line = line_of(text, end);
			p = end;
			while (isspace((unsigned char)*p) && *p != '\n')
				p++;
			if (*p == ',')
				p++;
			continue;
		}
		*err = errorf("line %d: unexpected \"%c\" in the rules list", line_of(text, p), *p);
		goto fail;
	}
fail:
	free(comment);
	rules_free(rules);
	return -1;
}

int
rules_load(struct rules *rules, const char *path, char **err)
{
	char *text = conffile_read(path);

	if (!text) {
		int e = errno;

		memset(rules, 0, sizeof(*rules));
		*err = errorf("%s", strerror(e));
		errno = e;
		return -1;
	}
	if (rules_parse(rules, text, err) != 0) {
		free(text);
		errno = EINVAL;
		return -1;
	}
	free(text);
	rules->path = xstrdup(path);
	return 0;
}

void
rules_free(struct rules *rules)
{
	size_t i;

	for (i = 0; i < rules->len; i++)
		rule_free(&rules->rules[i]);
	free(rules->rules);
	free(rules->path);
	free(rules->head);
	free(rules->tail);
	free(rules->end_comment);
	memset(rules, 0, sizeof(*rules));
}

/* --- writing ---------------------------------------------------------------- */

/* writes comment c, one line each, leaving out the column names rules_format() adds */
static void
put_comment(struct conffile_buf *b, const char *c)
{
	const char *p = c;

	while (*p) {
		const char *nl = strchr(p, '\n');
		size_t n = nl ? (size_t)(nl - p) : strlen(p);
		char *line = trimmed(p, n);

		if (strcmp(line, COLUMNS_COMMENT) != 0)
			conffile_buf_printf(b, "    %s\n", line);
		free(line);
		p += n;
		if (*p)
			p++;
	}
}

static char *
match_text(const struct win_rule *r, int i)
{
	if (r->match_raw[i])
		return xstrdup(r->match_raw[i]);
	if (!r->match[i])
		return xstrdup("NULL");
	return c_quote(r->match[i]);
}

char *
rules_format(const struct rules *rules)
{
	struct conffile_buf b = { 0 };
	size_t i;

	conffile_buf_printf(&b, "%s\n", rules->head ? rules->head : "static struct Rule rules[] = {");
	conffile_buf_printf(&b, "    %s\n", COLUMNS_COMMENT);
	for (i = 0; i < rules->len; i++) {
		const struct win_rule *r = &rules->rules[i];
		char *m[RULE_NMATCH], *mc[RULE_NMATCH], *tags = errorf("%s,", r->tags);
		int j;

		for (j = 0; j < RULE_NMATCH; j++) {
			m[j] = match_text(r, j);
			mc[j] = errorf("%s,", m[j]);
		}
		if (r->comment)
			put_comment(&b, r->comment);
		conffile_buf_printf(&b, "    { %-16s %-16s %-24s %-8s %d, %d, %d, %d, %d, %d },", mc[0],
				    mc[1], mc[2], tags, r->flags[RULE_FLOATING],
				    r->flags[RULE_TERMINAL], r->flags[RULE_CENTERED],
				    r->flags[RULE_NOSWALLOW], r->flags[RULE_MANAGEDSIZE],
				    r->monitor);
		if (r->trail)
			conffile_buf_printf(&b, " %s", r->trail);
		conffile_buf_add(&b, "\n", 1);
		for (j = 0; j < RULE_NMATCH; j++) {
			free(m[j]);
			free(mc[j]);
		}
		free(tags);
	}
	if (rules->end_comment)
		put_comment(&b, rules->end_comment);
	conffile_buf_printf(&b, "%s", rules->tail ? rules->tail : "};\n");
	{
		char *s = conffile_buf_take(&b);
		size_t n = strlen(s);

		if (n && s[n - 1] != '\n') {
			char *t = errorf("%s\n", s);

			free(s);
			s = t;
		}
		return s;
	}
}

/* --- editing ------------------------------------------------------------------ */

size_t
rules_add(struct rules *rules)
{
	struct win_rule *r = push_rule(rules);

	r->tags = xstrdup("0");
	r->monitor = -1;
	return rules->len - 1;
}

void
rules_remove(struct rules *rules, size_t i)
{
	if (i >= rules->len)
		return;
	rule_free(&rules->rules[i]);
	memmove(&rules->rules[i], &rules->rules[i + 1],
		(rules->len - i - 1) * sizeof(*rules->rules));
	rules->len--;
}

size_t
rules_move(struct rules *rules, size_t i, int dir)
{
	size_t j;
	struct win_rule t;

	if (i >= rules->len || (dir < 0 && i == 0) || (dir > 0 && i + 1 >= rules->len))
		return i;
	j = dir < 0 ? i - 1 : i + 1;
	t = rules->rules[i];
	rules->rules[i] = rules->rules[j];
	rules->rules[j] = t;
	return j;
}

void
rules_set_match(struct win_rule *r, enum rule_match m, const char *value)
{
	free(r->match[m]);
	free(r->match_raw[m]);
	r->match_raw[m] = NULL;
	r->match[m] = value && *value ? xstrdup(value) : NULL;
}

/* --- tags ----------------------------------------------------------------------- */

struct expr {
	const char *p;
	int bad;
};

static void
expr_space(struct expr *e)
{
	while (isspace((unsigned char)*e->p))
		e->p++;
}

static long long expr_or(struct expr *e);

static long long
expr_atom(struct expr *e)
{
	long long v;
	char *end;

	expr_space(e);
	if (*e->p == '(') {
		e->p++;
		v = expr_or(e);
		expr_space(e);
		if (*e->p != ')')
			e->bad = 1;
		else
			e->p++;
		return v;
	}
	if (!isdigit((unsigned char)*e->p)) {
		e->bad = 1;
		return 0;
	}
	errno = 0;
	v = strtoll(e->p, &end, 0);
	if (errno || v < 0 || v > 0x7fffffffLL)
		e->bad = 1;
	while (*end == 'u' || *end == 'U' || *end == 'l' || *end == 'L')
		end++;
	e->p = end;
	return v;
}

static long long
expr_shift(struct expr *e)
{
	long long v = expr_atom(e);

	for (;;) {
		long long s;

		expr_space(e);
		if (e->p[0] != '<' || e->p[1] != '<')
			return v;
		e->p += 2;
		s = expr_atom(e);
		if (s < 0 || s > 30 || v > 0x7fffffffLL >> s) {
			e->bad = 1;
			return 0;
		}
		v <<= s;
	}
}

static long long
expr_or(struct expr *e)
{
	long long v = expr_shift(e);

	for (;;) {
		expr_space(e);
		if (*e->p != '|' || e->p[1] == '|')
			return v;
		e->p++;
		v |= expr_shift(e);
	}
}

long
rules_tag_mask(const char *tags)
{
	struct expr e = { tags ? tags : "", 0 };
	long long v = expr_or(&e);

	expr_space(&e);
	if (e.bad || *e.p)
		return -1;
	return (long)v;
}

char *
rules_tags_string(unsigned long mask)
{
	struct conffile_buf b = { 0 };
	int i;

	if (!mask)
		return xstrdup("0");
	for (i = 0; i < 31; i++) {
		if (!(mask & (1UL << i)))
			continue;
		conffile_buf_printf(&b, "%s1 << %d", b.len ? " | " : "", i);
	}
	return conffile_buf_take(&b);
}

/* --- checks and labels ------------------------------------------------------------ */

int
rules_matches_every_window(const struct win_rule *r)
{
	int i;

	for (i = 0; i < RULE_NMATCH; i++)
		if (r->match[i] || r->match_raw[i])
			return 0;
	return 1;
}

static int
same_field(const char *a, const char *b)
{
	return (!a && !b) || (a && b && !strcmp(a, b));
}

long
rules_same_match(const struct rules *rules, size_t skip)
{
	const struct win_rule *r;
	size_t i;
	int j;

	if (skip >= rules->len)
		return -1;
	r = &rules->rules[skip];
	if (rules_matches_every_window(r))
		return -1; /* flagged on its own */
	for (i = 0; i < rules->len; i++) {
		const struct win_rule *o = &rules->rules[i];

		if (i == skip)
			continue;
		for (j = 0; j < RULE_NMATCH; j++)
			if (!same_field(r->match[j], o->match[j]) ||
			    !same_field(r->match_raw[j], o->match_raw[j]))
				break;
		if (j == RULE_NMATCH)
			return (long)i;
	}
	return -1;
}

char *
rules_match_label(const struct win_rule *r)
{
	static const char *const names[RULE_NMATCH] = { "class", "instance", "title" };
	struct conffile_buf b = { 0 };
	int i, n = 0, only = -1;

	for (i = 0; i < RULE_NMATCH; i++) {
		if (r->match[i] || r->match_raw[i]) {
			n++;
			only = i;
		}
	}
	if (!n)
		return xstrdup("Every window");
	/* the usual case, one class or instance, reads best as the bare name */
	if (n == 1 && only != RULE_TITLE)
		return xstrdup(r->match[only] ? r->match[only] : r->match_raw[only]);
	for (i = 0; i < RULE_NMATCH; i++) {
		const char *v = r->match[i] ? r->match[i] : r->match_raw[i];

		if (!v)
			continue;
		if (b.len)
			conffile_buf_add(&b, ", ", 2);
		if (i == RULE_TITLE && r->match[i])
			conffile_buf_printf(&b, "%s \u201c%s\u201d", names[i], v);
		else
			conffile_buf_printf(&b, "%s %s", names[i], v);
	}
	return conffile_buf_take(&b);
}

/* --- xprop ------------------------------------------------------------------------ */

/* the quoted strings after "=" on the line that starts with prop; up to max of them */
static int
xprop_strings(const char *out, const char *prop, char **vals, int max)
{
	const char *p = out;
	size_t pl = strlen(prop);

	while (p && *p) {
		if (!strncmp(p, prop, pl) && (p[pl] == '(' || p[pl] == ' ' || p[pl] == '=')) {
			const char *eq = strchr(p, '='), *nl = strchr(p, '\n');
			int n = 0;

			if (!eq || (nl && eq > nl))
				return 0;
			p = eq + 1;
			while (n < max) {
				const char *q, *end;
				char *raw;

				while (*p == ' ' || *p == ',')
					p++;
				if (*p != '"')
					break;
				end = skip_literal(p);
				if (!end)
					break;
				q = p;
				raw = xstrndup(q, (size_t)(end - q));
				vals[n] = c_unquote(raw);
				free(raw);
				if (!vals[n])
					break;
				n++;
				p = end;
			}
			return n;
		}
		p = strchr(p, '\n');
		if (p)
			p++;
	}
	return 0;
}

int
rules_parse_xprop(const char *out, char **class, char **instance, char **title)
{
	char *cls[2] = { 0 }, *t[1] = { 0 };
	int n = xprop_strings(out, "WM_CLASS", cls, 2);

	*class = *instance = *title = NULL;
	if (n < 1) {
		free(cls[0]);
		free(cls[1]);
		return -1;
	}
	/* WM_CLASS is "instance", "class" */
	*instance = cls[0];
	*class = n > 1 ? cls[1] : NULL;
	if (xprop_strings(out, "_NET_WM_NAME", t, 1) == 1 ||
	    xprop_strings(out, "WM_NAME", t, 1) == 1)
		*title = t[0];
	return 0;
}
