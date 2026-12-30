/*
 * fontlist — the installed font families (fontconfig's list) sorted by what they fit, and a
 * list item factory that draws each family in its own face, for combo rows that pick a font.
 * Shared by the Fonts page and the Status bar page.
 */
#ifndef FONTLIST_H
#define FONTLIST_H

#include <gtk/gtk.h>

#include "fonts.h"

/*
 * fills out[role] with new arrays of family names, sorted. Text fonts have "a", "A" and "0",
 * are not color fonts and are not icon fonts; monospace ones are marked fixed-width or say so
 * in a name; emoji ones are color fonts, or have U+1F600 and say emoji in their name.
 */
void fontlist_families(GPtrArray *out[FONT_NROLES]);

/* sets label's attributes to draw it in family, at size points when size > 0 */
void fontlist_set_family_attr(GtkWidget *label, const char *family, double size);

/*
 * a factory for GtkStringObject items: each family drawn in its own face with a short sample
 * (emoji for FONT_EMOJI). The item whose string is default_label is drawn plainly.
 */
GtkListItemFactory *fontlist_factory_new(enum font_role r, const char *default_label);

#endif
