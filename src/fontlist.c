/*
 * fontlist — see fontlist.h.
 */
#include "fontlist.h"

#include <fontconfig/fontconfig.h>
#include <string.h>

static gboolean
looks_monospace(const char *family)
{
	static const char *const words[] = { "mono", "code", "consol", "courier", "terminal",
					     "fixed", "nerd font", " nf " };
	g_autofree char *low = g_utf8_strdown(family, -1);
	size_t i;

	for (i = 0; i < G_N_ELEMENTS(words); i++)
		if (strstr(low, words[i]))
			return TRUE;
	return g_str_has_suffix(low, " nf");
}

static int
compare_names(gconstpointer a, gconstpointer b)
{
	return g_utf8_collate(*(char *const *)a, *(char *const *)b);
}

static gboolean
name_has(const char *family, const char *word)
{
	g_autofree char *low = g_utf8_strdown(family, -1);

	return strstr(low, word) != NULL;
}

/* icon fonts that put icons on letters; phyOS installs these as fallbacks for bar icons */
static gboolean
is_icon_font(const char *family)
{
	static const char *const words[] = { "icon", "icomoon", "symbols nerd", "feather" };
	g_autofree char *low = g_utf8_strdown(family, -1);
	size_t i;

	for (i = 0; i < G_N_ELEMENTS(words); i++)
		if (strstr(low, words[i]))
			return TRUE;
	return !strcmp(low, "material");
}

/* any of the font's family names (a font can have several, "Iosevka" and "Iosevka Nerd Font") */
static gboolean
any_name_looks_monospace(FcPattern *p)
{
	FcChar8 *fam;
	int i;

	for (i = 0; FcPatternGetString(p, FC_FAMILY, i, &fam) == FcResultMatch; i++)
		if (looks_monospace((const char *)fam))
			return TRUE;
	return FALSE;
}

/*
 * the families that fit each role, sorted. Text fonts have "a", "A" and "0", are not color
 * fonts and are not icon fonts. Fontconfig marks few Nerd Fonts as fixed-width, so a font
 * counts as monospace when it is marked or one of its names says so. Emoji fonts are color
 * fonts, or have U+1F600 and say emoji in their name (plain text fonts such as DejaVu Sans
 * also have a few emoji, but nobody wants them as the emoji font).
 */
void
fontlist_families(GPtrArray *out[FONT_NROLES])
{
	FcPattern *pat = FcPatternCreate();
	FcObjectSet *os = FcObjectSetBuild(FC_FAMILY, FC_SPACING, FC_COLOR, FC_CHARSET, NULL);
	FcFontSet *fs = FcFontList(NULL, pat, os);
	GHashTable *seen[FONT_NROLES];
	int i, r;

	for (r = 0; r < FONT_NROLES; r++) {
		out[r] = g_ptr_array_new_with_free_func(g_free);
		seen[r] = g_hash_table_new(g_str_hash, g_str_equal);
	}
	for (i = 0; fs && i < fs->nfont; i++) {
		FcPattern *p = fs->fonts[i];
		FcChar8 *fam = NULL;
		FcCharSet *cs = NULL;
		FcBool color = FcFalse;
		int spacing = FC_PROPORTIONAL;
		gboolean text, emoji, mono;

		if (FcPatternGetString(p, FC_FAMILY, 0, &fam) != FcResultMatch || !fam ||
		    fam[0] == '.' || !g_utf8_validate((const char *)fam, -1, NULL))
			continue;
		FcPatternGetCharSet(p, FC_CHARSET, 0, &cs);
		FcPatternGetBool(p, FC_COLOR, 0, &color);
		FcPatternGetInteger(p, FC_SPACING, 0, &spacing);
		text = cs && FcCharSetHasChar(cs, 'a') && FcCharSetHasChar(cs, 'A') &&
		       FcCharSetHasChar(cs, '0') && !color && !is_icon_font((const char *)fam);
		emoji = color || (cs && FcCharSetHasChar(cs, 0x1F600) && name_has((const char *)fam,
										   "emoji"));
		mono = text && (spacing >= FC_DUAL || any_name_looks_monospace(p));
		for (r = 0; r < FONT_NROLES; r++) {
			gboolean fits = r == FONT_EMOJI ? emoji : r == FONT_MONO ? mono : text;

			if (!fits || g_hash_table_contains(seen[r], fam))
				continue;
			g_ptr_array_add(out[r], g_strdup((const char *)fam));
			g_hash_table_add(seen[r], out[r]->pdata[out[r]->len - 1]);
		}
	}
	for (r = 0; r < FONT_NROLES; r++) {
		g_ptr_array_sort(out[r], compare_names);
		g_hash_table_unref(seen[r]);
	}
	if (fs)
		FcFontSetDestroy(fs);
	FcObjectSetDestroy(os);
	FcPatternDestroy(pat);
}

void
fontlist_set_family_attr(GtkWidget *label, const char *family, double size)
{
	PangoAttrList *attrs = pango_attr_list_new();

	pango_attr_list_insert(attrs, pango_attr_family_new(family));
	if (size > 0)
		pango_attr_list_insert(attrs, pango_attr_size_new((int)(size * PANGO_SCALE)));
	gtk_label_set_attributes(GTK_LABEL(label), attrs);
	pango_attr_list_unref(attrs);
}

static void
item_setup(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), *name, *sample;

	name = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
	gtk_widget_set_hexpand(name, TRUE);
	sample = gtk_label_new(NULL);
	gtk_widget_add_css_class(sample, "font-sample");
	gtk_box_append(GTK_BOX(box), name);
	gtk_box_append(GTK_BOX(box), sample);
	gtk_list_item_set_child(item, box);
}

static void
item_bind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
	enum font_role r = (enum font_role)GPOINTER_TO_INT(
		g_object_get_data(G_OBJECT(f), "ps-role"));
	const char *default_label = g_object_get_data(G_OBJECT(f), "ps-default");
	GtkWidget *box = gtk_list_item_get_child(item);
	GtkWidget *name = gtk_widget_get_first_child(box);
	GtkWidget *sample = gtk_widget_get_next_sibling(name);
	GtkStringObject *obj = gtk_list_item_get_item(item);
	const char *fam = gtk_string_object_get_string(obj);
	/* by name, not position: search filters the list, so position 0 can be any font */
	gboolean is_default = !g_strcmp0(fam, default_label);

	gtk_label_set_text(GTK_LABEL(name), fam);
	gtk_label_set_attributes(GTK_LABEL(name), NULL);
	gtk_widget_set_visible(sample, !is_default);
	if (is_default)
		return;
	if (r == FONT_EMOJI) {
		gtk_label_set_text(GTK_LABEL(sample), "😀 🎉 🚀");
		fontlist_set_family_attr(sample, fam, 0);
	} else {
		/* the name in its own face; the sample shows the letters a picker looks for */
		fontlist_set_family_attr(name, fam, 0);
		gtk_label_set_text(GTK_LABEL(sample), r == FONT_MONO ? "0O 1lI {}" : "Ag Şğ");
		fontlist_set_family_attr(sample, fam, 0);
	}
}

GtkListItemFactory *
fontlist_factory_new(enum font_role r, const char *default_label)
{
	GtkListItemFactory *f = gtk_signal_list_item_factory_new();

	g_object_set_data(G_OBJECT(f), "ps-role", GINT_TO_POINTER(r));
	g_object_set_data_full(G_OBJECT(f), "ps-default", g_strdup(default_label), g_free);
	g_signal_connect(f, "setup", G_CALLBACK(item_setup), NULL);
	g_signal_connect(f, "bind", G_CALLBACK(item_bind), NULL);
	return f;
}
