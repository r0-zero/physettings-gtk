/*
 * conffile — see conffile.h.
 */
#include "conffile.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void *
conffile_xmalloc(size_t n)
{
	void *p = malloc(n ? n : 1);

	if (!p)
		abort();
	return p;
}

char *
conffile_xstrndup(const char *s, size_t n)
{
	char *d = conffile_xmalloc(n + 1);

	memcpy(d, s, n);
	d[n] = '\0';
	return d;
}

char *
conffile_xstrdup(const char *s)
{
	return conffile_xstrndup(s, strlen(s));
}

char *
conffile_read(const char *path)
{
	FILE *f = fopen(path, "r");
	struct conffile_buf b = { 0 };
	char chunk[4096];
	size_t n;
	int e;

	if (!f)
		return NULL;
	while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
		conffile_buf_add(&b, chunk, n);
	if (ferror(f)) {
		e = errno ? errno : EIO;
		fclose(f);
		free(b.s);
		errno = e;
		return NULL;
	}
	fclose(f);
	return conffile_buf_take(&b);
}

/* mkdir -p for the folders above path */
static void
make_parents(const char *path)
{
	char *buf = conffile_xstrdup(path), *p;

	for (p = buf + 1; *p; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		mkdir(buf, 0700);
		*p = '/';
	}
	free(buf);
}

static int
write_atomic(const char *path, const char *text, mode_t mode)
{
	size_t lp = strlen(path);
	char *tmp = conffile_xmalloc(lp + 5);
	FILE *f;
	int ok, e;

	sprintf(tmp, "%s.tmp", path);
	f = fopen(tmp, "w");
	if (!f) {
		e = errno;
		free(tmp);
		errno = e;
		return -1;
	}
	/* set the mode before any text goes in, so a private file is never readable */
	fchmod(fileno(f), mode);
	ok = fputs(text, f) >= 0;
	ok = fflush(f) == 0 && ok;
	ok = fsync(fileno(f)) == 0 && ok;
	ok = fclose(f) == 0 && ok;
	if (!ok || rename(tmp, path) != 0) {
		e = errno ? errno : EIO;
		unlink(tmp);
		free(tmp);
		errno = e;
		return -1;
	}
	free(tmp);
	return 0;
}

int
conffile_save(const char *path, const char *text, const char *old_text, mode_t new_mode)
{
	struct stat st;
	mode_t mode = new_mode;
	char *bak;
	int exists, rc;

	if (!path || !*path) {
		errno = EINVAL;
		return -1;
	}
	make_parents(path);
	exists = stat(path, &st) == 0;
	if (exists)
		mode = st.st_mode & 07777;
	if (exists && old_text) {
		bak = conffile_xmalloc(strlen(path) + 5);
		sprintf(bak, "%s.bak", path);
		rc = write_atomic(bak, old_text, mode);
		free(bak);
		if (rc != 0)
			return -1;
	}
	return write_atomic(path, text, mode);
}

void
conffile_buf_add(struct conffile_buf *b, const char *s, size_t n)
{
	if (b->len + n + 1 > b->cap) {
		size_t cap = b->cap ? b->cap : 256;
		char *p;

		while (cap < b->len + n + 1)
			cap *= 2;
		p = realloc(b->s, cap);
		if (!p)
			abort();
		b->s = p;
		b->cap = cap;
	}
	memcpy(b->s + b->len, s, n);
	b->len += n;
	b->s[b->len] = '\0';
}

void
conffile_buf_printf(struct conffile_buf *b, const char *fmt, ...)
{
	va_list ap;
	char small[256], *big;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(small, sizeof small, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n < sizeof small) {
		conffile_buf_add(b, small, (size_t)n);
		return;
	}
	big = conffile_xmalloc((size_t)n + 1);
	va_start(ap, fmt);
	vsnprintf(big, (size_t)n + 1, fmt, ap);
	va_end(ap);
	conffile_buf_add(b, big, (size_t)n);
	free(big);
}

char *
conffile_buf_take(struct conffile_buf *b)
{
	char *s = b->s ? b->s : conffile_xstrdup("");

	b->s = NULL;
	b->len = b->cap = 0;
	return s;
}

size_t
conffile_lines(const char *text, size_t **starts)
{
	size_t n = 0, cap = 16, i;

	*starts = conffile_xmalloc(cap * sizeof **starts);
	for (i = 0; text[i]; i++) {
		if (i == 0 || text[i - 1] == '\n') {
			if (n == cap) {
				size_t *p = realloc(*starts, (cap *= 2) * sizeof **starts);

				if (!p)
					abort();
				*starts = p;
			}
			(*starts)[n++] = i;
		}
	}
	return n;
}

char *
conffile_trim(char *s)
{
	char *e;

	while (isspace((unsigned char)*s))
		s++;
	e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1]))
		*--e = '\0';
	return s;
}
