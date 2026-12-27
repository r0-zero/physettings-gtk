/*
 * page_ardai — shows whether ardaid is running and opens the Mod+A window.
 */
#include "page_ardai.h"

#include <adwaita.h>

#include "ardai.h"
#include "window.h"

struct page {
	GtkWidget *daemon_row;
	GtkWidget *dot;
	GtkWidget *busy_row;
	GtkWidget *pending_row;
	GtkWidget *open_row;
	GtkWidget *open_btn;
	gulong handler;
};

static void
update(PsArdai *ardai, gpointer data)
{
	struct page *pg = data;
	enum ps_ardai_state st = ps_ardai_get_state(ardai);
	int pending = ps_ardai_get_pending(ardai);
	gboolean popup = ps_ardai_has_popup();
	g_autofree char *pend = NULL;
	const char *sub;

	gtk_widget_remove_css_class(pg->dot, "running");
	gtk_widget_remove_css_class(pg->dot, "stopped");
	gtk_widget_remove_css_class(pg->dot, "busy");
	switch (st) {
	case PS_ARDAI_RUNNING:
		sub = "Running";
		gtk_widget_add_css_class(pg->dot, "running");
		if (ps_ardai_get_busy(ardai))
			gtk_widget_add_css_class(pg->dot, "busy");
		break;
	case PS_ARDAI_STOPPED:
		sub = "Not running. Start it with systemctl --user start ardai";
		gtk_widget_add_css_class(pg->dot, "stopped");
		break;
	default:
		sub = "Checking…";
		break;
	}
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->daemon_row), sub);

	gtk_widget_set_visible(pg->busy_row, st == PS_ARDAI_RUNNING);
	gtk_widget_set_visible(pg->pending_row, st == PS_ARDAI_RUNNING);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->busy_row),
				    ps_ardai_get_busy(ardai) ? "Yes" : "No, it's idle");
	if (pending > 0)
		pend = g_strdup_printf("%d waiting. Answer them in the ardai window", pending);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->pending_row), pend ? pend : "None");

	gtk_widget_set_sensitive(pg->open_btn, popup);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->open_row),
				    popup ? "Ctrl+Space here, Mod+A in pdwm"
					  : "ardai-popup isn't installed. Build r0-zero/ardai "
					    "with gtk4 to get it.");
}

static void
on_map(GtkWidget *w, gpointer data)
{
	ps_ardai_refresh(ps_ardai_get_default());
}

static void
page_free(gpointer data)
{
	struct page *pg = data;

	g_clear_signal_handler(&pg->handler, ps_ardai_get_default());
	g_free(pg);
}

static GtkWidget *
row_new(const char *title)
{
	GtkWidget *r = adw_action_row_new();

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), title);
	gtk_widget_add_css_class(r, "property");
	return r;
}

GtkWidget *
page_ardai_new(void)
{
	struct page *pg = g_new0(struct page, 1);
	PsArdai *ardai = ps_ardai_get_default();
	GtkWidget *prefs = adw_preferences_page_new(), *hero, *logo, *tagline, *status, *open;
	AdwPreferencesGroup *hero_group;

	g_object_set_data_full(G_OBJECT(prefs), "ps-page", pg, page_free);

	hero = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_widget_add_css_class(hero, "hero");
	logo = gtk_image_new_from_resource("/org/phyos/settings/ardai-logo.svg");
	gtk_image_set_pixel_size(GTK_IMAGE(logo), 128);
	tagline = gtk_label_new("Your always-on assistant inside phyOS");
	gtk_widget_add_css_class(tagline, "dim-label-small");
	gtk_box_append(GTK_BOX(hero), logo);
	gtk_box_append(GTK_BOX(hero), tagline);
	hero_group = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
	adw_preferences_group_add(hero_group, hero);

	status = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(status), "Status");
	pg->daemon_row = row_new("ardaid");
	pg->dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(pg->dot, "status-dot");
	gtk_widget_set_valign(pg->dot, GTK_ALIGN_CENTER);
	adw_action_row_add_suffix(ADW_ACTION_ROW(pg->daemon_row), pg->dot);
	pg->busy_row = row_new("Answering now");
	pg->pending_row = row_new("Approvals");
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(status), pg->daemon_row);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(status), pg->busy_row);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(status), pg->pending_row);

	open = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(open), "Ask ardai");
	pg->open_row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->open_row), "Open the ardai window");
	pg->open_btn = gtk_button_new_with_label("Open");
	gtk_widget_add_css_class(pg->open_btn, "suggested-action");
	gtk_widget_add_css_class(pg->open_btn, "pill");
	gtk_widget_set_valign(pg->open_btn, GTK_ALIGN_CENTER);
	gtk_actionable_set_action_name(GTK_ACTIONABLE(pg->open_btn), "app.ardai");
	adw_action_row_add_suffix(ADW_ACTION_ROW(pg->open_row), pg->open_btn);
	adw_action_row_set_activatable_widget(ADW_ACTION_ROW(pg->open_row), pg->open_btn);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(open), pg->open_row);

	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), hero_group);
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(status));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(open));

	pg->handler = g_signal_connect(ardai, "changed", G_CALLBACK(update), pg);
	g_signal_connect(prefs, "map", G_CALLBACK(on_map), pg);
	update(ardai, pg);
	return prefs;
}
