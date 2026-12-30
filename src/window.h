/*
 * window — the app shell: a sidebar of pages, the page stack and the header with the ardai
 * button. Pages find the shell through their ancestors, so they need no globals.
 */
#ifndef PS_WINDOW_H
#define PS_WINDOW_H

#include <adwaita.h>

GtkWidget *ps_window_new(AdwApplication *app);

/*
 * shows the page with this id ("bar", "keys", "picom", "appearance", "fonts", "plymouth",
 * "ardai", "automation", "about"); unknown ids are ignored
 */
void ps_window_show_page(GtkWidget *win, const char *id);

/* shows a short toast in the window that holds widget */
void ps_toast(GtkWidget *widget, const char *text);

#endif
