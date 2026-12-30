/*
 * conffile — small GTK-free helpers shared by the modules that edit ardai's config files
 * (ardai_watch.c, ardai_jobs.c): reading a whole file, writing one atomically, and walking
 * a text line by line.
 */
#ifndef CONFFILE_H
#define CONFFILE_H

#include <stddef.h>
#include <sys/types.h>

/* whole file, malloc'd and NUL-terminated; NULL with errno set */
char *conffile_read(const char *path);

/*
 * writes text to path through a temporary file and rename(), after creating the folders
 * above it (mode 0700). The file keeps its mode, or gets new_mode when it is new; when it
 * existed and old_text is not NULL, old_text is kept next to it as path.bak.
 * 0, or -1 with errno set.
 */
int conffile_save(const char *path, const char *text, const char *old_text, mode_t new_mode);

/* growing string */
struct conffile_buf {
	char *s;
	size_t len, cap;
};

void conffile_buf_add(struct conffile_buf *b, const char *s, size_t n);
void conffile_buf_printf(struct conffile_buf *b, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));
/* the string, "" when nothing was added; the caller frees it */
char *conffile_buf_take(struct conffile_buf *b);

/*
 * splits text into lines: on return *starts holds the offset of each line (n of them) and
 * every line runs to the next start or the end of text, its "\n" included. A text that does
 * not end in "\n" still has a last line. The caller frees *starts.
 */
size_t conffile_lines(const char *text, size_t **starts);

/* trims spaces at both ends in place, returns the first non-space */
char *conffile_trim(char *s);

/* malloc that aborts when memory runs out, like the rest of the app */
void *conffile_xmalloc(size_t n);
char *conffile_xstrdup(const char *s);
char *conffile_xstrndup(const char *s, size_t n);

#endif
