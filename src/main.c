/*
 * physettings-gtk — phyOS settings app (GTK4 + libadwaita).
 *
 * One instance per session (org.phyos.settings): starting it again raises the open window,
 * and "physettings-gtk --page bar" jumps to a page, so pdwm can bind a key or a bar click
 * straight to the status bar settings.
 */
#include <adwaita.h>

#include "ardai.h"
#include "window.h"

#define APP_ID "org.phyos.settings"
#define RES "/org/phyos/settings/"

static char *start_page;

static void
load_css(void)
{
	GdkDisplay *dpy = gdk_display_get_default();
	g_autoptr(GtkCssProvider) base = gtk_css_provider_new();

	gtk_css_provider_load_from_resource(base, RES "style.css");
	gtk_style_context_add_provider_for_display(dpy, GTK_STYLE_PROVIDER(base),
						   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	/* libadwaita 1.6 moved its colors to CSS variables, which GTK before 4.16 cannot
	 * parse, so that file is only loaded where it is understood */
	if (adw_get_minor_version() >= 6 && gtk_get_minor_version() >= 16) {
		g_autoptr(GtkCssProvider) vars = gtk_css_provider_new();

		gtk_css_provider_load_from_resource(vars, RES "style-vars.css");
		gtk_style_context_add_provider_for_display(
			dpy, GTK_STYLE_PROVIDER(vars), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	}
	gtk_icon_theme_add_resource_path(gtk_icon_theme_get_for_display(dpy), RES "icons");
}

static void
on_startup(GApplication *app, gpointer data)
{
	adw_style_manager_set_color_scheme(adw_style_manager_get_default(),
					   ADW_COLOR_SCHEME_FORCE_DARK);
	load_css();
}

static void
on_activate(GApplication *app, gpointer data)
{
	GtkWindow *win = gtk_application_get_active_window(GTK_APPLICATION(app));

	if (!win)
		win = GTK_WINDOW(ps_window_new(ADW_APPLICATION(app)));
	if (start_page) {
		ps_window_show_page(GTK_WIDGET(win), start_page);
		g_clear_pointer(&start_page, g_free);
	}
	gtk_window_present(win);
}

static int
on_command_line(GApplication *app, GApplicationCommandLine *cl, gpointer data)
{
	GVariantDict *opts = g_application_command_line_get_options_dict(cl);
	const char *page = NULL;

	if (g_variant_dict_lookup(opts, "page", "&s", &page)) {
		g_free(start_page);
		start_page = g_strdup(page);
	}
	g_application_activate(app);
	return 0;
}

static void
act_ardai(GSimpleAction *a, GVariant *param, gpointer app)
{
	g_autoptr(GError) err = NULL;
	GtkWindow *win = gtk_application_get_active_window(GTK_APPLICATION(app));

	if (ps_ardai_open(ps_ardai_get_default(), &err) || !win)
		return;
	ps_toast(GTK_WIDGET(win), err->message);
}

static void
act_quit(GSimpleAction *a, GVariant *param, gpointer app)
{
	g_application_quit(G_APPLICATION(app));
}

int
main(int argc, char **argv)
{
	static const GActionEntry actions[] = {
		{ .name = "ardai", .activate = act_ardai },
		{ .name = "quit", .activate = act_quit },
	};
	static const char *ardai_accels[] = { "<Control>space", NULL };
	static const char *quit_accels[] = { "<Control>q", "<Control>w", NULL };
	g_autoptr(AdwApplication) app = NULL;

	app = adw_application_new(APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE);
	g_application_add_main_option(G_APPLICATION(app), "page", 'p', G_OPTION_FLAG_NONE,
				      G_OPTION_ARG_STRING,
				      "Page to open: bar, keys, rules, picom, appearance, fonts, "
				      "plymouth, ardai, automation or about",
				      "PAGE");
	g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions),
					app);
	gtk_application_set_accels_for_action(GTK_APPLICATION(app), "app.ardai", ardai_accels);
	gtk_application_set_accels_for_action(GTK_APPLICATION(app), "app.quit", quit_accels);
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(app, "command-line", G_CALLBACK(on_command_line), NULL);
	return g_application_run(G_APPLICATION(app), argc, argv);
}
