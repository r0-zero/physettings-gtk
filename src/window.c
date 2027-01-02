/*
 * window — see window.h.
 *
 * Layout: AdwNavigationSplitView with the page list on the left and a GtkStack on the right.
 * Switching pages crossfades the stack and replays a short rise-in animation on the new page
 * (the .page-enter CSS class). Below 640sp the split view collapses into a single column.
 */
#include "window.h"

#include <string.h>

#include "ardai.h"
#include "page_about.h"
#include "page_appearance.h"
#include "page_ardai.h"
#include "page_automation.h"
#include "page_bar.h"
#include "page_fonts.h"
#include "page_keys.h"
#include "page_picom.h"
#include "page_rules.h"
#include "page_boot.h"

#define TRANSITION_MS 220

struct page_def {
	const char *id;
	const char *title;
	const char *icon;
	GtkWidget *(*create)(void);
};

static const struct page_def pages[] = {
	{ "bar", "Status bar", "ps-bar-symbolic", page_bar_new },
	{ "keys", "Shortcuts", "ps-keys-symbolic", page_keys_new },
	{ "rules", "Window rules", "ps-rules-symbolic", page_rules_new },
	{ "picom", "Compositor", "ps-picom-symbolic", page_picom_new },
	{ "appearance", "Appearance", "ps-appearance-symbolic", page_appearance_new },
	{ "fonts", "Fonts", "ps-fonts-symbolic", page_fonts_new },
	{ "plymouth", "Boot", "ps-plymouth-symbolic", page_boot_new },
	{ "ardai", "ardai", "ps-ardai-symbolic", page_ardai_new },
	{ "automation", "Automation", "ps-automation-symbolic", page_automation_new },
	{ "about", "About", "ps-about-symbolic", page_about_new },
};

struct shell {
	AdwNavigationSplitView *split;
	AdwNavigationPage *content;
	AdwWindowTitle *title;
	AdwToastOverlay *toasts;
	GtkListBox *list;
	GtkStack *stack;
	GtkWidget *dot;
	GtkWidget *ardai_btn;
	gulong ardai_handler;
};

static struct shell *
shell_of(GtkWidget *win)
{
	return g_object_get_data(G_OBJECT(win), "ps-shell");
}

/* --- page switching ----------------------------------------------------- */

static gboolean
add_enter_class(GtkWidget *w, GdkFrameClock *clock, gpointer data)
{
	gtk_widget_add_css_class(w, "page-enter");
	return G_SOURCE_REMOVE;
}

/* the class is removed now and added back on the next frame so the animation replays */
static void
replay_enter(GtkWidget *w)
{
	gtk_widget_remove_css_class(w, "page-enter");
	gtk_widget_add_tick_callback(w, add_enter_class, NULL, NULL);
}

static void
on_row_selected(GtkListBox *list, GtkListBoxRow *row, gpointer data)
{
	struct shell *s = data;
	const struct page_def *def;
	GtkWidget *child;

	if (!row)
		return;
	def = &pages[gtk_list_box_row_get_index(row)];
	child = gtk_stack_get_child_by_name(s->stack, def->id);
	gtk_stack_set_visible_child(s->stack, child);
	adw_window_title_set_title(s->title, def->title);
	adw_navigation_page_set_title(s->content, def->title);
	replay_enter(child);
}

static void
on_row_activated(GtkListBox *list, GtkListBoxRow *row, gpointer data)
{
	struct shell *s = data;

	/* in the collapsed layout a tap on a row slides the page in */
	adw_navigation_split_view_set_show_content(s->split, TRUE);
}

void
ps_window_show_page(GtkWidget *win, const char *id)
{
	struct shell *s = shell_of(win);
	size_t i;

	if (!s || !id)
		return;
	for (i = 0; i < G_N_ELEMENTS(pages); i++) {
		if (!strcmp(pages[i].id, id)) {
			gtk_list_box_select_row(s->list,
						gtk_list_box_get_row_at_index(s->list, (int)i));
			adw_navigation_split_view_set_show_content(s->split, TRUE);
			return;
		}
	}
}

void
ps_toast(GtkWidget *widget, const char *text)
{
	GtkWidget *win = GTK_WIDGET(gtk_widget_get_root(widget));
	struct shell *s = win ? shell_of(win) : NULL;
	AdwToast *t;

	if (!s)
		return;
	t = adw_toast_new(text);
	adw_toast_set_timeout(t, 3);
	adw_toast_overlay_add_toast(s->toasts, t);
}

/* --- ardai button ------------------------------------------------------- */

static void
update_ardai(PsArdai *ardai, gpointer data)
{
	struct shell *s = data;
	enum ps_ardai_state st = ps_ardai_get_state(ardai);
	int pending = ps_ardai_get_pending(ardai);
	const char *tip;
	g_autofree char *tip_pending = NULL;

	gtk_widget_remove_css_class(s->dot, "running");
	gtk_widget_remove_css_class(s->dot, "stopped");
	gtk_widget_remove_css_class(s->dot, "busy");
	if (st == PS_ARDAI_RUNNING) {
		gtk_widget_add_css_class(s->dot, "running");
		if (ps_ardai_get_busy(ardai))
			gtk_widget_add_css_class(s->dot, "busy");
	} else if (st == PS_ARDAI_STOPPED) {
		gtk_widget_add_css_class(s->dot, "stopped");
	}
	if (pending > 0) {
		tip_pending = g_strdup_printf("ardai is waiting for %d approval%s (Ctrl+Space)",
					      pending, pending == 1 ? "" : "s");
		tip = tip_pending;
	} else if (st == PS_ARDAI_STOPPED) {
		tip = "ardaid is not running. Open ardai (Ctrl+Space)";
	} else {
		tip = "Open ardai (Ctrl+Space)";
	}
	gtk_widget_set_tooltip_text(s->ardai_btn, tip);
}

static GtkWidget *
ardai_button_new(struct shell *s)
{
	GtkWidget *btn = gtk_button_new(), *box, *logo;

	box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	/* a GtkImage draws at its pixel size; a GtkPicture would ask for the SVG's full size */
	logo = gtk_image_new_from_resource("/org/phyos/settings/ardai-logo.svg");
	gtk_image_set_pixel_size(GTK_IMAGE(logo), 30);
	gtk_widget_set_can_target(logo, FALSE);
	s->dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(s->dot, "status-dot");
	gtk_widget_set_valign(s->dot, GTK_ALIGN_CENTER);
	gtk_box_append(GTK_BOX(box), logo);
	gtk_box_append(GTK_BOX(box), s->dot);
	gtk_button_set_child(GTK_BUTTON(btn), box);
	gtk_widget_add_css_class(btn, "flat");
	gtk_widget_add_css_class(btn, "ardai-launch");
	gtk_actionable_set_action_name(GTK_ACTIONABLE(btn), "app.ardai");
	gtk_accessible_update_property(GTK_ACCESSIBLE(btn), GTK_ACCESSIBLE_PROPERTY_LABEL,
				       "Open ardai", -1);
	s->ardai_btn = btn;
	return btn;
}

/* --- building ------------------------------------------------------------ */

static GtkWidget *
sidebar_row_new(const struct page_def *def)
{
	GtkWidget *row = gtk_list_box_row_new(), *box, *icon, *label;

	box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	icon = gtk_image_new_from_icon_name(def->icon);
	label = gtk_label_new(def->title);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_box_append(GTK_BOX(box), icon);
	gtk_box_append(GTK_BOX(box), label);
	gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
	return row;
}

static GtkWidget *
sidebar_new(struct shell *s)
{
	GtkWidget *tv = adw_toolbar_view_new(), *hb = adw_header_bar_new(), *brand, *scroll;
	AdwNavigationPage *page;
	size_t i;

	brand = gtk_label_new(NULL);
	gtk_label_set_markup(GTK_LABEL(brand),
			     "phy<span foreground=\"#1e90ff\">OS</span>  Settings");
	gtk_widget_add_css_class(brand, "brand");
	adw_header_bar_set_title_widget(ADW_HEADER_BAR(hb), brand);
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(tv), hb);

	s->list = GTK_LIST_BOX(gtk_list_box_new());
	gtk_widget_add_css_class(GTK_WIDGET(s->list), "navigation-sidebar");
	for (i = 0; i < G_N_ELEMENTS(pages); i++)
		gtk_list_box_append(s->list, sidebar_row_new(&pages[i]));
	g_signal_connect(s->list, "row-selected", G_CALLBACK(on_row_selected), s);
	g_signal_connect(s->list, "row-activated", G_CALLBACK(on_row_activated), s);

	scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
				       GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(s->list));
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(tv), scroll);

	page = adw_navigation_page_new(tv, "phyOS Settings");
	return GTK_WIDGET(page);
}

static GtkWidget *
content_new(struct shell *s)
{
	GtkWidget *tv = adw_toolbar_view_new(), *hb = adw_header_bar_new();
	size_t i;

	s->title = ADW_WINDOW_TITLE(adw_window_title_new("", NULL));
	adw_header_bar_set_title_widget(ADW_HEADER_BAR(hb), GTK_WIDGET(s->title));
	adw_header_bar_pack_end(ADW_HEADER_BAR(hb), ardai_button_new(s));
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(tv), hb);

	s->stack = GTK_STACK(gtk_stack_new());
	gtk_stack_set_transition_type(s->stack, GTK_STACK_TRANSITION_TYPE_CROSSFADE);
	gtk_stack_set_transition_duration(s->stack, TRANSITION_MS);
	gtk_stack_set_interpolate_size(s->stack, FALSE);
	for (i = 0; i < G_N_ELEMENTS(pages); i++)
		gtk_stack_add_named(s->stack, pages[i].create(), pages[i].id);

	s->toasts = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
	adw_toast_overlay_set_child(s->toasts, GTK_WIDGET(s->stack));
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(tv), GTK_WIDGET(s->toasts));

	s->content = ADW_NAVIGATION_PAGE(adw_navigation_page_new(tv, ""));
	return GTK_WIDGET(s->content);
}

static void
shell_free(gpointer data)
{
	struct shell *s = data;

	g_clear_signal_handler(&s->ardai_handler, ps_ardai_get_default());
	g_free(s);
}

GtkWidget *
ps_window_new(AdwApplication *app)
{
	GtkWidget *win = adw_application_window_new(GTK_APPLICATION(app));
	struct shell *s = g_new0(struct shell, 1);
	AdwBreakpoint *bp;
	GValue collapsed = G_VALUE_INIT;
	PsArdai *ardai = ps_ardai_get_default();

	g_object_set_data_full(G_OBJECT(win), "ps-shell", s, shell_free);
	gtk_window_set_title(GTK_WINDOW(win), "phyOS Settings");
	gtk_window_set_default_size(GTK_WINDOW(win), 1000, 700);
	gtk_widget_set_size_request(win, 360, 400);

	s->split = ADW_NAVIGATION_SPLIT_VIEW(adw_navigation_split_view_new());
	adw_navigation_split_view_set_sidebar(s->split, ADW_NAVIGATION_PAGE(sidebar_new(s)));
	adw_navigation_split_view_set_content(s->split, ADW_NAVIGATION_PAGE(content_new(s)));
	adw_navigation_split_view_set_min_sidebar_width(s->split, 220);
	adw_navigation_split_view_set_max_sidebar_width(s->split, 260);
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), GTK_WIDGET(s->split));

	bp = adw_breakpoint_new(adw_breakpoint_condition_parse("max-width: 640sp"));
	g_value_init(&collapsed, G_TYPE_BOOLEAN);
	g_value_set_boolean(&collapsed, TRUE);
	adw_breakpoint_add_setter(bp, G_OBJECT(s->split), "collapsed", &collapsed);
	g_value_unset(&collapsed);
	adw_application_window_add_breakpoint(ADW_APPLICATION_WINDOW(win), bp);

	s->ardai_handler = g_signal_connect(ardai, "changed", G_CALLBACK(update_ardai), s);
	update_ardai(ardai, s);

	gtk_list_box_select_row(s->list, gtk_list_box_get_row_at_index(s->list, 0));
	return win;
}
