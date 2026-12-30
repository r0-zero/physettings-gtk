/*
 * barfont — pdwmbar's font, size and height, for the Status bar page.
 *
 * pdwmbar draws its text with the font in its built-in CSS ("JetBrains Mono", falling back to
 * monospace, at 14px) and reads ~/.config/phyos/pdwmbar/style.css after it, again each time
 * that file changes. physettings keeps one marked block in that file for the font and size and
 * leaves every other rule as it is. The bar's height is height= in [bar] of pdwmbar.conf,
 * which pdwmbar reads only when it starts.
 *
 * This module does not depend on GTK, so it can be tested on its own.
 */
#ifndef BARFONT_H
#define BARFONT_H

#define BARFONT_DEFAULT_SIZE 14
#define BARFONT_DEFAULT_HEIGHT 36

/* ~/.config/phyos/pdwmbar ($XDG_CONFIG_HOME when set), malloc'd; NULL without HOME */
char *barfont_config_dir(void);

/*
 * the user style file pdwmbar reads: style= in pdwmbar.conf (a leading ~/ is the home
 * folder), or style.css in the config folder. conf_text may be NULL. malloc'd.
 */
char *barfont_style_path(const char *dir, const char *conf_text);

struct barfont {
	char *family;   /* NULL: monospace, which the Fonts page sets */
	int size;       /* in pixels */
};

/* reads physettings' block in a style.css text; without one, the defaults */
void barfont_parse(struct barfont *f, const char *css);

/*
 * css with physettings' block for f put in place of the old one, or added at the end, or
 * removed when f is the default. css may be NULL. malloc'd.
 */
char *barfont_apply(const char *css, const struct barfont *f);

/* the bar's height in pdwmbar.conf, BARFONT_DEFAULT_HEIGHT when it is not set */
int barfont_height(const char *conf_text);

/* a height that fits text of this size, in the same proportion as pdwmbar's defaults */
int barfont_min_height(int size);

void barfont_free(struct barfont *f);

#endif
