/*
 * page_about — version and source, plus the phyOS tools the old physettings opened that have
 * no page here yet. Each of those runs in a terminal, as before.
 */
#include "page_about.h"

#include <adwaita.h>

#include "window.h"

#ifndef PS_VERSION
#define PS_VERSION "dev"
#endif

#define SOURCE_URL "https://github.com/r0-zero/physettings-gtk"

struct tool {
	const char *title;
	const char *subtitle;
	const char *bin;
	int terminal; /* runs in st like the old app did */
};

static const struct tool tools[] = {
	{ "GRUB theme", "Pick the boot menu theme", "pOS-grub-choose-theme", 1 },
	{ "SDDM theme", "Pick the login screen theme", "pOS-sddm-choose-theme", 1 },
	{ "pdwm control center", "Window rules, mouse buttons and look for pdwm", "pdwmc", 0 },
};

static void
on_tool(AdwActionRow *row, gpointer data)
{
	const struct tool *t = data;
	g_autoptr(GError) err = NULL;
	const char *term_argv[] = { "st", "-n", "physet-run", "-g", "80x30", "-e", t->bin, NULL };
	const char *plain_argv[] = { t->bin, "-q", NULL };

	if (!g_spawn_async(NULL, (char **)(t->terminal ? term_argv : plain_argv), NULL,
			   G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &err)) {
		g_autofree char *msg = g_strdup_printf("Couldn't start %s: %s", t->bin,
						       err->message);

		ps_toast(GTK_WIDGET(row), msg);
	}
}

static void
on_source(AdwActionRow *row, gpointer data)
{
	g_autoptr(GtkUriLauncher) l = gtk_uri_launcher_new(SOURCE_URL);
	GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(row));

	gtk_uri_launcher_launch(l, GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : NULL, NULL, NULL,
				NULL);
}

static GtkWidget *
hero_new(void)
{
	GtkWidget *hero = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8), *logo, *name, *ver;
	g_autofree char *v = g_strdup_printf("Version %s", PS_VERSION);

	gtk_widget_add_css_class(hero, "hero");
	logo = gtk_image_new_from_resource("/org/phyos/settings/phyOS-logo.svg");
	gtk_image_set_pixel_size(GTK_IMAGE(logo), 112);
	name = gtk_label_new(NULL);
	gtk_label_set_markup(GTK_LABEL(name), "phy<span foreground=\"#1e90ff\">OS</span> Settings");
	gtk_widget_add_css_class(name, "title-1");
	gtk_widget_add_css_class(name, "brand");
	ver = gtk_label_new(v);
	gtk_widget_add_css_class(ver, "dim-label-small");
	gtk_box_append(GTK_BOX(hero), logo);
	gtk_box_append(GTK_BOX(hero), name);
	gtk_box_append(GTK_BOX(hero), ver);
	return hero;
}

GtkWidget *
page_about_new(void)
{
	GtkWidget *prefs = adw_preferences_page_new(), *hero_group, *info, *classic, *src;
	size_t i;

	hero_group = adw_preferences_group_new();
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(hero_group), hero_new());

	info = adw_preferences_group_new();
	src = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(src), "Source code");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(src), "github.com/r0-zero/physettings-gtk");
	adw_action_row_add_suffix(ADW_ACTION_ROW(src),
				  gtk_image_new_from_icon_name("adw-external-link-symbolic"));
	gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(src), TRUE);
	g_signal_connect(src, "activated", G_CALLBACK(on_source), NULL);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(info), src);

	classic = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(classic), "Classic tools");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(classic),
					      "Not moved here yet, so they open as before");
	for (i = 0; i < G_N_ELEMENTS(tools); i++) {
		GtkWidget *r = adw_action_row_new();
		g_autofree char *bin = g_find_program_in_path(tools[i].bin);

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), tools[i].title);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(r),
					    bin ? tools[i].subtitle : "Not installed");
		adw_action_row_add_suffix(ADW_ACTION_ROW(r),
					  gtk_image_new_from_icon_name("go-next-symbolic"));
		gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(r), bin != NULL);
		gtk_widget_set_sensitive(r, bin != NULL);
		g_signal_connect(r, "activated", G_CALLBACK(on_tool), (gpointer)&tools[i]);
		adw_preferences_group_add(ADW_PREFERENCES_GROUP(classic), r);
	}

	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(hero_group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(info));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(classic));
	return prefs;
}
