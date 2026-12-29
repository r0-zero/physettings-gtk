/*
 * page_keys — edits pdwm's key bindings (the keys file pdwmc builds libdwm-conf.so from).
 *
 * The page keeps a struct keys (see keys.h) as the working copy. Every edit changes that copy
 * and shows the apply bar. Apply does what pdwmc -b does, in a safer order: it builds
 * libdwm-conf.so in a temporary folder first, and only when the compiler is happy writes the
 * keys file, puts the new library in place and restarts pdwm the way pOS-powermenu does.
 * Then pdwmc -w refreshes pdwmc's own copy, so pdwmc and its Qt window show the same keys.
 *
 * Rows are built lazily: an expander row gets its editor rows the first time it is opened.
 */
#include "page_keys.h"

#include <adwaita.h>
#include <errno.h>
#include <glib/gstdio.h>
#include <string.h>

#include "keys.h"
#include "window.h"

#define SYS_DIR "/etc/xdg/pdwm"
#define TITLE_MAX_CHARS 56

/* builds libdwm-conf.so in $2 from the files in $1, like pdwmc -b does in place.
 * pdwmc copies dwm.h and dwm-conf.c from /etc/xdg/pdwm on every run, so those come
 * from there first; the user's appearance, buttons, rules and colors come from $1. */
static const char build_script[] =
	"set -e\n"
	"dir=$1 tmp=$2 sys=" SYS_DIR "\n"
	"for f in dwm.h dwm-conf.c colors.h appearance buttons rules; do\n"
	"	case $f in dwm.h|dwm-conf.c) order=\"$sys $dir\" ;; *) order=\"$dir $sys\" ;; esac\n"
	"	found=\n"
	"	for d in $order; do\n"
	"		if [ -f \"$d/$f\" ]; then cp \"$d/$f\" \"$tmp/$f\"; found=1; break; fi\n"
	"	done\n"
	"	[ -n \"$found\" ] || { echo \"$f is in neither $dir nor $sys\" >&2; exit 2; }\n"
	"done\n"
	"cd \"$tmp\"\n"
	"cc -c dwm-conf.c -fPIC -o dwm-conf.o\n"
	"cc -shared dwm-conf.o -o libdwm-conf.so\n";

/* files the build leaves in the temporary folder; the last four are installed */
static const char *const tmp_files[] = { "keys", "colors.h", "appearance", "buttons", "rules",
					 "dwm.h", "dwm-conf.c", "dwm-conf.o", "libdwm-conf.so" };
#define FIRST_INSTALLED 5

enum { KIND_COMMAND, KIND_TERMINAL, KIND_FUNCTION };

struct page {
	GtkWidget *root;
	GtkWidget *stack;        /* "list" or "empty" */
	GtkWidget *empty;
	GtkWidget *search;
	GtkWidget *group;
	GtkWidget *builtin_group;
	GtkWidget *nomatch;
	GtkWidget *revealer;
	GtkWidget *apply_btn;
	GtkWidget *apply_sub;
	GPtrArray *rows;
	GFileMonitor *monitor;
	GCancellable *cancel;
	struct keys keys;
	char *path;
	char *dir;
	gboolean loaded;
	gboolean changed;
	gboolean busy;           /* building */
	gint64 saved_at;
	guint reload_id;
};

/* --- what an action does, in words -------------------------------------------- */

static const char *const layout_names[] = {
	"Tile", "Bottom stack", "Monocle", "Deck", "Spiral", "Dwindle",
	"Centered master", "Centered floating master", "Floating",
};

/* pdwm functions dwm-conf.c declares for keys, with an argument that works */
static const struct {
	const char *func, *title, *arg;
} functions[] = {
	{ "spawn", "Run a program from dwm-conf.c", "{.v = termcmd}" },
	{ "killclient", "Close the window", "{0}" },
	{ "zoom", "Make the window master", "{0}" },
	{ "togglefloating", "Toggle floating", "{0}" },
	{ "togglefullscr", "Toggle fullscreen", "{0}" },
	{ "togglesticky", "Toggle sticky", "{0}" },
	{ "togglebar", "Show or hide the bar", "{0}" },
	{ "togglescratch", "Scratchpad terminal", "{.ui = 0}" },
	{ "hide", "Hide the window", "{.i = -1}" },
	{ "view", "Go to tag", "{.ui = 1 << 0}" },
	{ "toggleview", "Show a tag too", "{.ui = 1 << 0}" },
	{ "tag", "Move the window to a tag", "{.ui = 1 << 0}" },
	{ "toggletag", "Add the window to a tag", "{.ui = 1 << 0}" },
	{ "swaptags", "Swap with a tag", "{.ui = 1 << 0}" },
	{ "shiftview", "Next or previous tag", "{.i = +1}" },
	{ "shifttag", "Move the window to the next tag", "{.i = +1}" },
	{ "setlayout", "Layout", "{.v = &layouts[0]}" },
	{ "cyclelayout", "Next or previous layout", "{.i = +1}" },
	{ "layoutmenu", "Layout menu", "{0}" },
	{ "setmfact", "Master area size", "{.f = +0.05}" },
	{ "incnmaster", "Number of master windows", "{.i = +1}" },
	{ "focusstack", "Focus in the stack", "{.i = +1}" },
	{ "pushstack", "Move in the stack", "{.i = +1}" },
	{ "focusmon", "Focus another monitor", "{.i = +1}" },
	{ "tagmon", "Move the window to another monitor", "{.i = +1}" },
	{ "togglegaps", "Turn gaps on or off", "{0}" },
	{ "defaultgaps", "Reset gaps", "{0}" },
	{ "incrgaps", "Gap size", "{.i = +3}" },
};

static long
function_index(const char *func)
{
	size_t i;

	for (i = 0; i < G_N_ELEMENTS(functions); i++)
		if (!strcmp(functions[i].func, func))
			return (long)i;
	return -1;
}

/* +1 for "+", -1 for "-", 0 when arg has no sign */
static int
arg_sign(const char *arg)
{
	const char *eq = strchr(arg, '=');

	if (!eq)
		return 0;
	for (eq++; *eq == ' '; eq++)
		;
	return *eq == '-' ? -1 : *eq == '+' || g_ascii_isdigit(*eq) ? 1 : 0;
}

/* "1 << 2" in arg -> 3 (the tag number), 0 when there is none */
static int
arg_tag(const char *arg)
{
	const char *s = strstr(arg, "<<");

	return s ? (int)g_ascii_strtoll(s + 2, NULL, 10) + 1 : 0;
}

static char *
function_title(const char *func, const char *arg)
{
	long fi = function_index(func);
	int sign = arg_sign(arg), tag = arg_tag(arg);
	const char *s;

	if (!strcmp(func, "spawn")) {
		if (strstr(arg, "dmenucmd"))
			return g_strdup("Run dmenu");
		if (strstr(arg, "termcmd"))
			return g_strdup("Open the terminal");
	}
	if (!strcmp(func, "setlayout") && (s = strstr(arg, "layouts["))) {
		long n = g_ascii_strtoll(s + 8, NULL, 10);

		if (n >= 0 && n < (long)G_N_ELEMENTS(layout_names))
			return g_strdup_printf("Layout: %s", layout_names[n]);
	}
	if (!strcmp(func, "view") && strchr(arg, '~'))
		return g_strdup("Show all tags");
	if (tag > 0 && (!strcmp(func, "view") || !strcmp(func, "toggleview") ||
			!strcmp(func, "tag") || !strcmp(func, "toggletag") ||
			!strcmp(func, "swaptags")))
		return g_strdup_printf("%s %d", functions[fi].title, tag);
	if (sign) {
		static const struct {
			const char *func, *up, *down;
		} signed_titles[] = {
			{ "shiftview", "Next tag", "Previous tag" },
			{ "shifttag", "Move the window to the next tag",
			  "Move the window to the previous tag" },
			{ "cyclelayout", "Next layout", "Previous layout" },
			{ "setmfact", "Grow the master area", "Shrink the master area" },
			{ "incnmaster", "More master windows", "Fewer master windows" },
			{ "focusmon", "Focus the next monitor", "Focus the previous monitor" },
			{ "tagmon", "Move the window to the next monitor",
			  "Move the window to the previous monitor" },
			{ "incrgaps", "Wider gaps", "Narrower gaps" },
			{ "focusstack", "Focus the next window", "Focus the previous window" },
			{ "pushstack", "Move the window down", "Move the window up" },
		};
		size_t i;

		for (i = 0; i < G_N_ELEMENTS(signed_titles); i++)
			if (!strcmp(signed_titles[i].func, func))
				return g_strdup(sign > 0 ? signed_titles[i].up
							 : signed_titles[i].down);
	}
	if (fi >= 0 && strcmp(func, "spawn") != 0)
		return g_strdup(functions[fi].title);
	return g_strdup_printf("%s %s", func, arg);
}

static char *
bind_title(const struct key_bind *b)
{
	g_autofree char *cmd = NULL;
	enum key_action a = keys_action(b, &cmd);

	if (a == KEY_ACTION_FUNCTION)
		return function_title(b->func, b->arg);
	if (!*cmd)
		return g_strdup("Nothing to run yet");
	return g_steal_pointer(&cmd);
}

static int
bind_kind(const struct key_bind *b)
{
	g_autofree char *cmd = NULL;

	switch (keys_action(b, &cmd)) {
	case KEY_ACTION_COMMAND: return KIND_COMMAND;
	case KEY_ACTION_TERMINAL: return KIND_TERMINAL;
	default: return KIND_FUNCTION;
	}
}

/* --- helpers ----------------------------------------------------------------- */

static long
row_index(GtkWidget *w)
{
	return GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "ps-index")) - 1;
}

static void
set_index(GtkWidget *w, size_t i)
{
	g_object_set_data(G_OBJECT(w), "ps-index", GINT_TO_POINTER((int)i + 1));
}

static struct key_bind *
bind_of(struct page *pg, GtkWidget *w)
{
	long i = row_index(w);

	return i >= 0 && (size_t)i < pg->keys.len ? &pg->keys.binds[i] : NULL;
}

/* why the bindings can't be applied yet, or NULL */
static const char *
not_ready(struct page *pg)
{
	size_t i;

	for (i = 0; i < pg->keys.len; i++) {
		const struct key_bind *b = &pg->keys.binds[i];
		g_autofree char *cmd = NULL;

		if (!*b->keysym)
			return "A shortcut has no key yet";
		if (keys_action(b, &cmd) != KEY_ACTION_FUNCTION && !*g_strstrip(cmd))
			return "A shortcut has no command to run yet";
	}
	return NULL;
}

static void
update_apply(struct page *pg)
{
	const char *why = not_ready(pg);

	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), pg->changed || pg->busy);
	gtk_widget_set_sensitive(pg->apply_btn, !why && !pg->busy);
	if (pg->busy)
		gtk_label_set_text(GTK_LABEL(pg->apply_sub), "Building pdwm's settings…");
	else if (why)
		gtk_label_set_text(GTK_LABEL(pg->apply_sub), why);
	else
		gtk_label_set_text(GTK_LABEL(pg->apply_sub),
				   "pdwm rebuilds its settings and restarts when you apply. "
				   "Open windows stay.");
}

static void refresh_rows(struct page *pg);
static void scroll_to_row(GtkWidget *row);

static void
mark_changed(struct page *pg)
{
	pg->changed = TRUE;
	refresh_rows(pg);
	update_apply(pg);
}

/* --- keycaps --------------------------------------------------------------------- */

static void
fill_keycaps(GtkWidget *box, const struct key_bind *b)
{
	g_autofree char *label = keys_shortcut_label(b);
	g_auto(GStrv) parts = g_strsplit(label, " + ", -1);
	GtkWidget *child;
	int i;

	while ((child = gtk_widget_get_first_child(box)))
		gtk_box_remove(GTK_BOX(box), child);
	for (i = 0; parts[i]; i++) {
		GtkWidget *cap = gtk_label_new(parts[i]);

		gtk_widget_add_css_class(cap, "keycap");
		if (!strcmp(parts[i], "?"))
			gtk_widget_add_css_class(cap, "empty");
		gtk_box_append(GTK_BOX(box), cap);
	}
}

static GtkWidget *
keycaps_new(void)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);

	gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
	gtk_widget_add_css_class(box, "keycaps");
	return box;
}

/* --- refreshing rows from the model ------------------------------------------------- */

static char *
row_subtitle(struct page *pg, size_t i, gboolean *warn)
{
	const struct key_bind *b = &pg->keys.binds[i];
	const struct key_builtin *bi;
	long other = keys_clash(&pg->keys, i);
	g_autofree char *cmd = NULL;
	enum key_action a = keys_action(b, &cmd);

	*warn = TRUE;
	if (!*b->keysym)
		return g_strdup("Pick a key for this shortcut");
	if (a != KEY_ACTION_FUNCTION && !*cmd)
		return g_strdup("Type the command it runs");
	if (other >= 0) {
		g_autofree char *t = bind_title(&pg->keys.binds[other]);

		return g_strdup_printf("Same shortcut as \"%s\", pdwm runs both", t);
	}
	bi = keys_builtin_clash(b->mods, b->mods_extra, b->keysym);
	if (bi)
		return g_strdup_printf("pdwm already uses this to %c%s", g_ascii_tolower(*bi->what),
				       bi->what + 1);
	*warn = FALSE;
	if (a == KEY_ACTION_TERMINAL)
		return g_strdup("Runs in the terminal");
	if (a == KEY_ACTION_COMMAND)
		return g_strdup("Command");
	return g_strdup_printf("%s, %s", b->func, b->arg);
}

static gboolean
row_matches(struct page *pg, size_t i, const char *needle)
{
	const struct key_bind *b = &pg->keys.binds[i];
	g_autofree char *title = NULL, *label = NULL, *hay = NULL, *low = NULL;

	if (!needle || !*needle)
		return TRUE;
	title = bind_title(b);
	label = keys_shortcut_label(b);
	hay = g_strjoin(" ", title, label, b->func, b->arg, b->keysym, NULL);
	low = g_utf8_strdown(hay, -1);
	return strstr(low, needle) != NULL;
}

static void
refresh_row(struct page *pg, GtkWidget *row)
{
	long i = row_index(row);
	const struct key_bind *b;
	g_autofree char *title = NULL, *sub = NULL, *sub_markup = NULL, *bind_title_tmp = NULL;
	GtkWidget *caps = g_object_get_data(G_OBJECT(row), "ps-caps");
	gboolean warn;

	if (i < 0 || (size_t)i >= pg->keys.len)
		return;
	b = &pg->keys.binds[i];
	/* cut here rather than with title-lines, which makes GTK warn about short titles */
	bind_title_tmp = bind_title(b);
	if (g_utf8_strlen(bind_title_tmp, -1) > TITLE_MAX_CHARS) {
		char *cut = g_utf8_substring(bind_title_tmp, 0, TITLE_MAX_CHARS - 1);

		g_free(bind_title_tmp);
		bind_title_tmp = g_strconcat(cut, "…", NULL);
		g_free(cut);
	}
	title = g_markup_escape_text(bind_title_tmp, -1);
	sub = row_subtitle(pg, (size_t)i, &warn);
	sub_markup = warn ? g_markup_printf_escaped("<span foreground=\"#ff5a5a\">%s</span>", sub)
			  : g_markup_escape_text(sub, -1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(row), sub_markup);
	if (warn)
		gtk_widget_add_css_class(row, "key-warning");
	else
		gtk_widget_remove_css_class(row, "key-warning");
	fill_keycaps(caps, b);
	caps = g_object_get_data(G_OBJECT(row), "ps-caps-inner");
	if (caps)
		fill_keycaps(caps, b);
}

static void
refresh_rows(struct page *pg)
{
	g_autofree char *needle = g_utf8_strdown(
		gtk_editable_get_text(GTK_EDITABLE(pg->search)), -1);
	guint i, shown = 0;

	g_strstrip(needle);
	for (i = 0; i < pg->rows->len; i++) {
		GtkWidget *row = g_ptr_array_index(pg->rows, i);
		gboolean vis = row_matches(pg, (size_t)row_index(row), needle);

		refresh_row(pg, row);
		gtk_widget_set_visible(row, vis);
		shown += vis;
	}
	gtk_widget_set_visible(pg->nomatch, pg->rows->len > 0 && shown == 0);
}

/* --- editing ------------------------------------------------------------------- */

static void
on_mod_toggled(GtkToggleButton *btn, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = g_object_get_data(G_OBJECT(btn), "ps-row");
	struct key_bind *b = bind_of(pg, row);
	unsigned bit = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(btn), "ps-bit"));

	if (!b || g_object_get_data(G_OBJECT(row), "ps-syncing"))
		return;
	if (gtk_toggle_button_get_active(btn))
		b->mods |= bit;
	else
		b->mods &= ~bit;
	mark_changed(pg);
}

static void
on_key_apply(AdwEntryRow *e, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = g_object_get_data(G_OBJECT(e), "ps-row");
	struct key_bind *b = bind_of(pg, row);
	g_autofree char *text = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(e))));

	if (!b)
		return;
	g_free(b->keysym);
	/* "a" and "Return" are taken as X key names, like the shortcut window does */
	if (*text && strncmp(text, "XK_", 3) != 0 && strncmp(text, "XF86XK_", 7) != 0)
		b->keysym = keys_keysym_for_name(text);
	else
		b->keysym = g_strdup(text);
	gtk_editable_set_text(GTK_EDITABLE(e), b->keysym);
	mark_changed(pg);
}

/* the command and argument rows take effect as they are typed, so Apply never misses them */
static void
on_cmd_changed(GtkEditable *e, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = g_object_get_data(G_OBJECT(e), "ps-row");
	struct key_bind *b = bind_of(pg, row);
	int kind;

	if (!b || g_object_get_data(G_OBJECT(row), "ps-syncing"))
		return;
	kind = adw_combo_row_get_selected(g_object_get_data(G_OBJECT(row), "ps-kind"));
	keys_set_command(b, gtk_editable_get_text(GTK_EDITABLE(e)), kind == KIND_TERMINAL);
	mark_changed(pg);
}

static void
on_arg_changed(GtkEditable *e, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = g_object_get_data(G_OBJECT(e), "ps-row");
	struct key_bind *b = bind_of(pg, row);
	g_autofree char *func = NULL;

	if (!b || g_object_get_data(G_OBJECT(row), "ps-syncing"))
		return;
	func = g_strdup(b->func);
	keys_set_function(b, func, gtk_editable_get_text(GTK_EDITABLE(e)));
	mark_changed(pg);
}

static void sync_editor(struct page *pg, GtkWidget *row);

static void
on_kind_changed(GObject *combo, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = g_object_get_data(combo, "ps-row");
	struct key_bind *b = bind_of(pg, row);
	int kind = (int)adw_combo_row_get_selected(ADW_COMBO_ROW(combo));
	g_autofree char *cmd = NULL;

	if (!b || g_object_get_data(G_OBJECT(row), "ps-syncing") || kind == bind_kind(b))
		return;
	if (kind == KIND_FUNCTION) {
		keys_set_function(b, "killclient", "{0}");
	} else {
		/* keep the command when switching between plain and terminal */
		keys_action(b, &cmd);
		keys_set_command(b, cmd ? cmd : "", kind == KIND_TERMINAL);
	}
	sync_editor(pg, row);
	mark_changed(pg);
}

static void
on_func_changed(GObject *combo, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = g_object_get_data(combo, "ps-row");
	struct key_bind *b = bind_of(pg, row);
	guint sel = adw_combo_row_get_selected(ADW_COMBO_ROW(combo));

	if (!b || g_object_get_data(G_OBJECT(row), "ps-syncing") ||
	    sel >= G_N_ELEMENTS(functions) || !strcmp(functions[sel].func, b->func))
		return;
	keys_set_function(b, functions[sel].func, functions[sel].arg);
	sync_editor(pg, row);
	mark_changed(pg);
}

static void rebuild(struct page *pg, long expand);

static void
on_remove(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = g_object_get_data(G_OBJECT(btn), "ps-row");
	long i = row_index(row);

	if (i < 0)
		return;
	keys_remove(&pg->keys, (size_t)i);
	pg->changed = TRUE;
	rebuild(pg, -1);
	update_apply(pg);
	ps_toast(pg->root, "Shortcut removed. Revert brings it back until you apply");
}

/* puts the model's values into the editor rows without taking them as edits */
static void
sync_editor(struct page *pg, GtkWidget *row)
{
	struct key_bind *b = bind_of(pg, row);
	GtkWidget *kind = g_object_get_data(G_OBJECT(row), "ps-kind");
	g_autofree char *cmd = NULL;
	int k;
	long fi;
	unsigned bits[] = { KEY_MOD_WIN, KEY_MOD_CONTROL, KEY_MOD_ALT, KEY_MOD_SHIFT };
	size_t m;

	if (!b || !kind)
		return;
	g_object_set_data(G_OBJECT(row), "ps-syncing", GINT_TO_POINTER(1));
	for (m = 0; m < G_N_ELEMENTS(bits); m++) {
		char name[16];

		snprintf(name, sizeof(name), "ps-mod-%zu", m);
		gtk_toggle_button_set_active(g_object_get_data(G_OBJECT(row), name),
					     (b->mods & bits[m]) != 0);
	}
	gtk_editable_set_text(g_object_get_data(G_OBJECT(row), "ps-key"), b->keysym);
	k = bind_kind(b);
	adw_combo_row_set_selected(ADW_COMBO_ROW(kind), (guint)k);
	keys_action(b, &cmd);
	gtk_widget_set_visible(g_object_get_data(G_OBJECT(row), "ps-cmd"), k != KIND_FUNCTION);
	gtk_widget_set_visible(g_object_get_data(G_OBJECT(row), "ps-func"), k == KIND_FUNCTION);
	gtk_widget_set_visible(g_object_get_data(G_OBJECT(row), "ps-arg"), k == KIND_FUNCTION);
	gtk_editable_set_text(g_object_get_data(G_OBJECT(row), "ps-cmd"), cmd ? cmd : "");
	gtk_editable_set_text(g_object_get_data(G_OBJECT(row), "ps-arg"), b->arg);
	fi = function_index(b->func);
	if (k == KIND_FUNCTION && fi >= 0)
		adw_combo_row_set_selected(g_object_get_data(G_OBJECT(row), "ps-func"),
					   (guint)fi);
	else if (k == KIND_FUNCTION)
		adw_combo_row_set_selected(g_object_get_data(G_OBJECT(row), "ps-func"),
					   GTK_INVALID_LIST_POSITION);
	g_object_set_data(G_OBJECT(row), "ps-syncing", NULL);
}

/* --- the shortcut window ---------------------------------------------------------- */

struct capture {
	struct page *pg;
	GtkWidget *row;
	GtkWidget *dialog;
	GtkWidget *caps;
	GtkWidget *hint;
	GtkWidget *set_btn;
	struct key_bind got;     /* only mods and keysym are used */
	gboolean have;
};

static void
capture_free(gpointer data)
{
	struct capture *c = data;

	if (c->row)
		g_object_remove_weak_pointer(G_OBJECT(c->row), (gpointer *)&c->row);
	g_free(c->got.keysym);
	g_free(c);
}

static gboolean
is_modifier_name(const char *n)
{
	static const char *const mods[] = { "Shift_L", "Shift_R", "Control_L", "Control_R",
					    "Alt_L", "Alt_R", "Super_L", "Super_R", "Meta_L",
					    "Meta_R", "Hyper_L", "Hyper_R", "ISO_Level3_Shift",
					    "ISO_Level5_Shift", "Caps_Lock", "Num_Lock" };
	size_t i;

	for (i = 0; i < G_N_ELEMENTS(mods); i++)
		if (!strcmp(n, mods[i]))
			return TRUE;
	return FALSE;
}

static gboolean
on_capture_key(GtkEventControllerKey *ctl, guint keyval, guint keycode, GdkModifierType state,
	       gpointer data)
{
	struct capture *c = data;
	GdkDisplay *dpy = gtk_widget_get_display(c->dialog);
	guint base = keyval;
	const char *name;
	const struct key_builtin *bi;
	struct key_bind *b;
	long other;

	if (!c->row || !(b = bind_of(c->pg, c->row)))
		return FALSE;
	/* pdwm compares the key's first level (XkbKeycodeToKeysym(..., 0, 0)), so Shift+1
	 * is Shift with XK_1, not XK_exclam */
	gdk_display_translate_key(dpy, keycode, 0, gtk_event_controller_key_get_group(ctl),
				  &base, NULL, NULL, NULL);
	base = gdk_keyval_to_lower(base);
	name = gdk_keyval_name(base);
	if (!name || is_modifier_name(name))
		return FALSE;
	if (base == GDK_KEY_Escape && !(state & (GDK_SUPER_MASK | GDK_CONTROL_MASK |
						 GDK_ALT_MASK | GDK_SHIFT_MASK)))
		return FALSE; /* plain Escape closes the window */

	c->got.mods = 0;
	if (state & GDK_SUPER_MASK)
		c->got.mods |= KEY_MOD_WIN;
	if (state & GDK_CONTROL_MASK)
		c->got.mods |= KEY_MOD_CONTROL;
	if (state & GDK_ALT_MASK)
		c->got.mods |= KEY_MOD_ALT;
	if (state & GDK_SHIFT_MASK)
		c->got.mods |= KEY_MOD_SHIFT;
	g_free(c->got.keysym);
	c->got.keysym = keys_keysym_for_name(name);
	c->have = TRUE;
	fill_keycaps(c->caps, &c->got);
	gtk_widget_set_sensitive(c->set_btn, TRUE);

	{
		/* look for a clash as if the binding already had these keys */
		unsigned old_mods = b->mods;
		char *old_sym = b->keysym, *old_extra = b->mods_extra;

		b->mods = c->got.mods;
		b->keysym = c->got.keysym;
		b->mods_extra = NULL;
		other = keys_clash(&c->pg->keys, (size_t)row_index(c->row));
		b->mods = old_mods;
		b->keysym = old_sym;
		b->mods_extra = old_extra;
	}
	bi = keys_builtin_clash(c->got.mods, NULL, c->got.keysym);
	if (other >= 0) {
		g_autofree char *t = bind_title(&c->pg->keys.binds[other]);
		g_autofree char *msg = g_strdup_printf("Already used for \"%s\"", t);

		gtk_label_set_text(GTK_LABEL(c->hint), msg);
		gtk_widget_add_css_class(c->hint, "key-warning-text");
	} else if (bi) {
		g_autofree char *msg = g_strdup_printf("pdwm already uses this to %c%s",
						       g_ascii_tolower(*bi->what), bi->what + 1);

		gtk_label_set_text(GTK_LABEL(c->hint), msg);
		gtk_widget_add_css_class(c->hint, "key-warning-text");
	} else {
		gtk_label_set_text(GTK_LABEL(c->hint), "Free to use");
		gtk_widget_remove_css_class(c->hint, "key-warning-text");
	}
	return TRUE;
}

static void
on_capture_set(GtkButton *btn, gpointer data)
{
	struct capture *c = data;
	struct key_bind *b = c->row ? bind_of(c->pg, c->row) : NULL;

	if (!b || !c->have)
		return;
	b->mods = c->got.mods;
	g_free(b->mods_extra);
	b->mods_extra = NULL;
	g_free(b->keysym);
	b->keysym = g_strdup(c->got.keysym);
	sync_editor(c->pg, c->row);
	mark_changed(c->pg);
	scroll_to_row(c->row);
	adw_dialog_close(ADW_DIALOG(c->dialog));
}

static void
on_capture_cancel(GtkButton *btn, gpointer data)
{
	struct capture *c = data;

	adw_dialog_close(ADW_DIALOG(c->dialog));
}

static void
open_capture(struct page *pg, GtkWidget *row)
{
	struct capture *c = g_new0(struct capture, 1);
	GtkWidget *tv = adw_toolbar_view_new(), *hb = adw_header_bar_new(), *body, *title, *note,
		  *cancel;
	GtkEventController *ctl = gtk_event_controller_key_new();

	c->pg = pg;
	c->row = row;
	g_object_add_weak_pointer(G_OBJECT(row), (gpointer *)&c->row);
	c->dialog = GTK_WIDGET(adw_dialog_new());
	g_object_set_data_full(G_OBJECT(c->dialog), "ps-capture", c, capture_free);
	adw_dialog_set_title(ADW_DIALOG(c->dialog), "New shortcut");
	adw_dialog_set_content_width(ADW_DIALOG(c->dialog), 440);

	adw_header_bar_set_show_end_title_buttons(ADW_HEADER_BAR(hb), FALSE);
	adw_header_bar_set_show_start_title_buttons(ADW_HEADER_BAR(hb), FALSE);
	cancel = gtk_button_new_with_mnemonic("_Cancel");
	g_signal_connect(cancel, "clicked", G_CALLBACK(on_capture_cancel), c);
	c->set_btn = gtk_button_new_with_mnemonic("_Set");
	gtk_widget_add_css_class(c->set_btn, "suggested-action");
	gtk_widget_set_sensitive(c->set_btn, FALSE);
	g_signal_connect(c->set_btn, "clicked", G_CALLBACK(on_capture_set), c);
	adw_header_bar_pack_start(ADW_HEADER_BAR(hb), cancel);
	adw_header_bar_pack_end(ADW_HEADER_BAR(hb), c->set_btn);
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(tv), hb);

	body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
	gtk_widget_add_css_class(body, "capture-body");
	title = gtk_label_new("Press the keys for this shortcut");
	gtk_widget_add_css_class(title, "title-3");
	c->caps = keycaps_new();
	gtk_widget_add_css_class(c->caps, "big");
	gtk_widget_set_halign(c->caps, GTK_ALIGN_CENTER);
	{
		GtkWidget *wait = gtk_label_new("…");

		gtk_widget_add_css_class(wait, "keycap");
		gtk_widget_add_css_class(wait, "empty");
		gtk_box_append(GTK_BOX(c->caps), wait);
	}
	c->hint = gtk_label_new(" ");
	gtk_widget_add_css_class(c->hint, "dim-label-small");
	note = gtk_label_new("Shortcuts pdwm already uses, like Win+Q, go to pdwm and not to this "
			     "window. Set those with the Modifiers and Key rows instead.");
	gtk_label_set_wrap(GTK_LABEL(note), TRUE);
	gtk_label_set_justify(GTK_LABEL(note), GTK_JUSTIFY_CENTER);
	gtk_label_set_max_width_chars(GTK_LABEL(note), 48);
	gtk_widget_add_css_class(note, "dim-label-small");
	gtk_box_append(GTK_BOX(body), title);
	gtk_box_append(GTK_BOX(body), c->caps);
	gtk_box_append(GTK_BOX(body), c->hint);
	gtk_box_append(GTK_BOX(body), note);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(tv), body);
	adw_dialog_set_child(ADW_DIALOG(c->dialog), tv);

	gtk_event_controller_set_propagation_phase(ctl, GTK_PHASE_CAPTURE);
	g_signal_connect(ctl, "key-pressed", G_CALLBACK(on_capture_key), c);
	gtk_widget_add_controller(c->dialog, ctl);
	adw_dialog_present(ADW_DIALOG(c->dialog), pg->root);
}

static void
on_change_clicked(GtkButton *btn, gpointer data)
{
	struct page *pg = data;

	open_capture(pg, g_object_get_data(G_OBJECT(btn), "ps-row"));
}

/* --- rows ------------------------------------------------------------------------ */

/* an entry row that calls cb on "apply" (with the apply button) or on every "changed" */
static GtkWidget *
entry_row_new(GtkWidget *row, const char *title, const char *key, const char *signal,
	      GCallback cb, struct page *pg)
{
	GtkWidget *e = adw_entry_row_new();

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(e), title);
	adw_entry_row_set_show_apply_button(ADW_ENTRY_ROW(e), !strcmp(signal, "apply"));
	gtk_widget_add_css_class(e, "monospace-entry");
	g_object_set_data(G_OBJECT(e), "ps-row", row);
	g_object_set_data(G_OBJECT(row), key, e);
	g_object_set_data(G_OBJECT(e), "ps-signal", (gpointer)signal);
	g_object_set_data(G_OBJECT(e), "ps-cb", (gpointer)cb);
	return e;
}

static void
connect_entry(GtkWidget *row, const char *key, struct page *pg)
{
	GtkWidget *e = g_object_get_data(G_OBJECT(row), key);

	g_signal_connect(e, g_object_get_data(G_OBJECT(e), "ps-signal"),
			 G_CALLBACK(g_object_get_data(G_OBJECT(e), "ps-cb")), pg);
}

/* the editor rows, made the first time the row is opened */
static void
build_editor(struct page *pg, GtkWidget *row)
{
	static const char *const kinds[] = { "Run a command", "Run in the terminal",
					     "pdwm function", NULL };
	static const char *const mod_labels[] = { "Win", "Ctrl", "Alt", "Shift" };
	static const unsigned mod_bits[] = { KEY_MOD_WIN, KEY_MOD_CONTROL, KEY_MOD_ALT,
					     KEY_MOD_SHIFT };
	GtkWidget *sc, *mods, *mods_box, *change, *inner, *kind, *func, *rm_row, *rm;
	GtkStringList *fl = gtk_string_list_new(NULL);
	size_t m;

	if (g_object_get_data(G_OBJECT(row), "ps-kind"))
		return;

	sc = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(sc), "Shortcut");
	inner = keycaps_new();
	g_object_set_data(G_OBJECT(row), "ps-caps-inner", inner);
	change = gtk_button_new_with_mnemonic("_Change…");
	gtk_widget_set_valign(change, GTK_ALIGN_CENTER);
	g_object_set_data(G_OBJECT(change), "ps-row", row);
	g_signal_connect(change, "clicked", G_CALLBACK(on_change_clicked), pg);
	adw_action_row_add_suffix(ADW_ACTION_ROW(sc), inner);
	adw_action_row_add_suffix(ADW_ACTION_ROW(sc), change);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), sc);

	mods = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(mods), "Modifiers");
	mods_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(mods_box, "linked");
	gtk_widget_add_css_class(mods_box, "mod-toggles");
	gtk_widget_set_valign(mods_box, GTK_ALIGN_CENTER);
	for (m = 0; m < G_N_ELEMENTS(mod_labels); m++) {
		GtkWidget *t = gtk_toggle_button_new_with_label(mod_labels[m]);
		char name[16];

		snprintf(name, sizeof(name), "ps-mod-%zu", m);
		g_object_set_data(G_OBJECT(row), name, t);
		g_object_set_data(G_OBJECT(t), "ps-row", row);
		g_object_set_data(G_OBJECT(t), "ps-bit", GUINT_TO_POINTER(mod_bits[m]));
		g_signal_connect(t, "toggled", G_CALLBACK(on_mod_toggled), pg);
		gtk_box_append(GTK_BOX(mods_box), t);
	}
	adw_action_row_add_suffix(ADW_ACTION_ROW(mods), mods_box);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), mods);

	adw_expander_row_add_row(ADW_EXPANDER_ROW(row),
				 entry_row_new(row, "Key, like XK_a or Return", "ps-key", "apply",
					       G_CALLBACK(on_key_apply), pg));

	kind = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(kind), "Action");
	adw_combo_row_set_model(ADW_COMBO_ROW(kind),
				G_LIST_MODEL(gtk_string_list_new((const char *const *)kinds)));
	g_object_set_data(G_OBJECT(kind), "ps-row", row);
	g_object_set_data(G_OBJECT(row), "ps-kind", kind);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), kind);

	adw_expander_row_add_row(ADW_EXPANDER_ROW(row),
				 entry_row_new(row, "Command", "ps-cmd", "changed",
					       G_CALLBACK(on_cmd_changed), pg));

	for (m = 0; m < G_N_ELEMENTS(functions); m++) {
		g_autofree char *item = g_strdup_printf("%s (%s)", functions[m].title,
							functions[m].func);

		gtk_string_list_append(fl, item);
	}
	func = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(func), "Function");
	adw_combo_row_set_model(ADW_COMBO_ROW(func), G_LIST_MODEL(fl));
	adw_combo_row_set_enable_search(ADW_COMBO_ROW(func), TRUE);
	g_object_set_data(G_OBJECT(func), "ps-row", row);
	g_object_set_data(G_OBJECT(row), "ps-func", func);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), func);

	adw_expander_row_add_row(ADW_EXPANDER_ROW(row),
				 entry_row_new(row, "Argument, as in dwm-conf.c", "ps-arg", "changed",
					       G_CALLBACK(on_arg_changed), pg));

	rm_row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(rm_row), "Remove this shortcut");
	rm = gtk_button_new_from_icon_name("user-trash-symbolic");
	gtk_widget_add_css_class(rm, "flat");
	gtk_widget_add_css_class(rm, "destructive-action");
	gtk_widget_set_valign(rm, GTK_ALIGN_CENTER);
	gtk_widget_set_tooltip_text(rm, "Remove");
	g_object_set_data(G_OBJECT(rm), "ps-row", row);
	g_signal_connect(rm, "clicked", G_CALLBACK(on_remove), pg);
	adw_action_row_add_suffix(ADW_ACTION_ROW(rm_row), rm);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), rm_row);

	sync_editor(pg, row);
	/* connected after the first sync so filling the rows is not taken as an edit */
	g_signal_connect(kind, "notify::selected", G_CALLBACK(on_kind_changed), pg);
	connect_entry(row, "ps-key", pg);
	connect_entry(row, "ps-cmd", pg);
	connect_entry(row, "ps-arg", pg);
	g_signal_connect(func, "notify::selected", G_CALLBACK(on_func_changed), pg);
	refresh_row(pg, row);
}

static void
on_expanded(GObject *row, GParamSpec *ps, gpointer data)
{
	if (adw_expander_row_get_expanded(ADW_EXPANDER_ROW(row)))
		build_editor(data, GTK_WIDGET(row));
}

static GtkWidget *
bind_row_new(struct page *pg, size_t i)
{
	GtkWidget *row = adw_expander_row_new(), *caps = keycaps_new();

	set_index(row, i);
	adw_expander_row_set_subtitle_lines(ADW_EXPANDER_ROW(row), 1);
	g_object_set_data(G_OBJECT(row), "ps-caps", caps);
	adw_expander_row_add_suffix(ADW_EXPANDER_ROW(row), caps);
	g_signal_connect(row, "notify::expanded", G_CALLBACK(on_expanded), pg);
	return row;
}

static GtkScrolledWindow *
find_scroller(GtkWidget *w)
{
	GtkWidget *c;

	if (GTK_IS_SCROLLED_WINDOW(w))
		return GTK_SCROLLED_WINDOW(w);
	for (c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
		GtkScrolledWindow *s = find_scroller(c);

		if (s)
			return s;
	}
	return NULL;
}

static gboolean
scroll_to_row_cb(gpointer data)
{
	GtkWidget *row = data, *page = gtk_widget_get_ancestor(row, ADW_TYPE_PREFERENCES_PAGE);
	GtkScrolledWindow *sw = page ? find_scroller(page) : NULL;
	GtkAdjustment *adj;
	graphene_point_t in = GRAPHENE_POINT_INIT(0, 0), out;
	double top;

	if (!sw || !gtk_widget_compute_point(row, gtk_scrolled_window_get_child(sw), &in, &out))
		return G_SOURCE_REMOVE;
	adj = gtk_scrolled_window_get_vadjustment(sw);
	top = out.y - 24;
	gtk_adjustment_set_value(adj, CLAMP(top, gtk_adjustment_get_lower(adj),
					    gtk_adjustment_get_upper(adj) -
						    gtk_adjustment_get_page_size(adj)));
	return G_SOURCE_REMOVE;
}

/* once the row has its size, scrolls the page so the row is near the top */
static void
scroll_to_row(GtkWidget *row)
{
	g_timeout_add_full(G_PRIORITY_LOW, 80, scroll_to_row_cb, g_object_ref(row),
			   g_object_unref);
}

static void
rebuild(struct page *pg, long expand)
{
	guint i;

	for (i = 0; i < pg->rows->len; i++)
		adw_preferences_group_remove(ADW_PREFERENCES_GROUP(pg->group),
					     g_ptr_array_index(pg->rows, i));
	g_ptr_array_set_size(pg->rows, 0);
	for (i = 0; i < pg->keys.len; i++) {
		GtkWidget *row = bind_row_new(pg, i);

		adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->group), row);
		g_ptr_array_add(pg->rows, row);
		if ((long)i == expand) {
			gtk_widget_add_css_class(row, "row-enter");
			adw_expander_row_set_expanded(ADW_EXPANDER_ROW(row), TRUE);
			scroll_to_row(row);
		}
	}
	refresh_rows(pg);
	{
		g_autofree char *desc = g_strdup_printf("%zu shortcut%s in %s", pg->keys.len,
							pg->keys.len == 1 ? "" : "s", pg->path);

		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(pg->group), desc);
	}
}

static void
on_add(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	size_t i = keys_add(&pg->keys);

	gtk_editable_set_text(GTK_EDITABLE(pg->search), "");
	pg->changed = TRUE;
	rebuild(pg, (long)i);
	update_apply(pg);
	open_capture(pg, g_ptr_array_index(pg->rows, i));
}

static void
on_search(GtkSearchEntry *e, gpointer data)
{
	refresh_rows(data);
}

/* --- loading ---------------------------------------------------------------------- */

static void
show_empty(struct page *pg, const char *title, const char *desc)
{
	adw_status_page_set_title(ADW_STATUS_PAGE(pg->empty), title);
	adw_status_page_set_description(ADW_STATUS_PAGE(pg->empty), desc);
	gtk_stack_set_visible_child_name(GTK_STACK(pg->stack), "empty");
	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), FALSE);
}

static void
load(struct page *pg)
{
	g_autofree char *err = NULL;
	int ok;

	if (pg->loaded)
		keys_free(&pg->keys);
	pg->loaded = FALSE;
	pg->changed = FALSE;
	if (!pg->path) {
		show_empty(pg, "No pdwm keys file", "Neither XDG_CONFIG_HOME nor HOME is set.");
		return;
	}
	ok = keys_load(&pg->keys, pg->path, &err) == 0;
	if (!ok && errno == ENOENT) {
		g_autofree char *desc = g_strdup_printf(
			"pdwm reads its shortcuts from %s, which isn't there yet. Run pdwmc -g "
			"to copy the default settings, then open this page again.",
			pg->path);

		show_empty(pg, "No pdwm keys file", desc);
		return;
	}
	if (!ok) {
		g_autofree char *desc = g_strdup_printf(
			"%s can't be read here: %s. Edit it by hand or with pdwmc.", pg->path, err);

		show_empty(pg, "The keys file can't be edited here", desc);
		return;
	}
	pg->loaded = TRUE;
	gtk_stack_set_visible_child_name(GTK_STACK(pg->stack), "list");
	rebuild(pg, -1);
	update_apply(pg);
}

static gboolean
reload_timeout(gpointer data)
{
	struct page *pg = data;

	pg->reload_id = 0;
	if (!pg->changed && !pg->busy)
		load(pg);
	return G_SOURCE_REMOVE;
}

static void
on_monitor(GFileMonitor *m, GFile *f, GFile *other, GFileMonitorEvent ev, gpointer data)
{
	struct page *pg = data;
	g_autofree char *base = g_file_get_basename(f);
	g_autofree char *obase = other ? g_file_get_basename(other) : NULL;

	/* pdwmc -b or an editor changed the keys; follow it unless there are edits here */
	if (g_get_monotonic_time() - pg->saved_at < 1500 * 1000)
		return;
	if (strcmp(base, "keys") != 0 && !(obase && !strcmp(obase, "keys")))
		return;
	if (ev != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT && ev != G_FILE_MONITOR_EVENT_CREATED &&
	    ev != G_FILE_MONITOR_EVENT_RENAMED && ev != G_FILE_MONITOR_EVENT_MOVED_IN &&
	    ev != G_FILE_MONITOR_EVENT_DELETED)
		return;
	if (!pg->reload_id)
		pg->reload_id = g_timeout_add(300, reload_timeout, pg);
}

static void
watch(struct page *pg)
{
	g_autoptr(GFile) f = NULL;

	if (!pg->dir)
		return;
	g_mkdir_with_parents(pg->dir, 0755);
	f = g_file_new_for_path(pg->dir);
	pg->monitor = g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (pg->monitor) {
		g_file_monitor_set_rate_limit(pg->monitor, 500);
		g_signal_connect(pg->monitor, "changed", G_CALLBACK(on_monitor), pg);
	}
}

/* --- applying ---------------------------------------------------------------------- */

struct build {
	struct page *pg;
	char *tmp;
};

static void
build_free(struct build *b)
{
	size_t i;

	for (i = 0; i < G_N_ELEMENTS(tmp_files); i++) {
		g_autofree char *p = g_build_filename(b->tmp, tmp_files[i], NULL);

		g_unlink(p);
	}
	g_rmdir(b->tmp);
	g_free(b->tmp);
	g_free(b);
}

static void
show_build_error(struct page *pg, const char *output)
{
	AdwDialog *d = adw_alert_dialog_new("pdwm's settings didn't build",
					    "Nothing was saved and pdwm keeps its current "
					    "shortcuts. The compiler said:");
	GtkWidget *scroll = gtk_scrolled_window_new(), *label = gtk_label_new(output);

	/* selectable for copying, but not focusable, so it does not open fully selected */
	gtk_label_set_selectable(GTK_LABEL(label), TRUE);
	gtk_widget_set_focusable(label, FALSE);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_label_set_yalign(GTK_LABEL(label), 0);
	gtk_widget_add_css_class(label, "monospace");
	gtk_widget_add_css_class(label, "build-output");
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC,
				       GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), label);
	gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 160);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 320);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
	adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(d), scroll);
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(d), "close", "_Close");
	adw_dialog_set_content_width(d, 640);
	adw_dialog_present(d, pg->root);
}

/* copies src over dst through a temporary file, so pdwm never sees half a library */
static gboolean
install_file(const char *src, const char *dst, GError **err)
{
	g_autofree char *tmp = g_strdup_printf("%s.physettings-tmp", dst);
	g_autoptr(GFile) fs = g_file_new_for_path(src), ft = g_file_new_for_path(tmp);

	if (!g_file_copy(fs, ft, G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, err))
		return FALSE;
	if (g_rename(tmp, dst) != 0) {
		int e = errno;

		g_unlink(tmp);
		g_set_error(err, G_IO_ERROR, g_io_error_from_errno(e), "%s: %s", dst,
			    g_strerror(e));
		return FALSE;
	}
	return TRUE;
}

static void
on_pdwmc_done(GObject *src, GAsyncResult *res, gpointer data)
{
	GtkWidget *root = data;

	if (!g_subprocess_wait_check_finish(G_SUBPROCESS(src), res, NULL))
		ps_toast(root, "pdwm has the new shortcuts, but pdwmc couldn't read them. Its own "
			       "editor shows the old ones until pdwmc -w works");
	g_object_unref(root);
}

/* pdwmc's editors work on a copy in ~/.cache/phyos/pdwm; pdwmc -w refreshes it from the
 * keys file, so a later pdwmc -b does not bring the old shortcuts back */
static void
sync_pdwmc(struct page *pg)
{
	g_autofree char *bin = g_find_program_in_path("pdwmc");
	g_autoptr(GSubprocess) p = NULL;

	if (!bin)
		return;
	p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
			     NULL, bin, "-w", NULL);
	if (p)
		g_subprocess_wait_check_async(p, NULL, on_pdwmc_done, g_object_ref(pg->root));
}

/* what pOS-powermenu restart does: pdwm re-runs itself on SIGHUP and loads the library
 * again; windows stay open */
static void
restart_pdwm(struct page *pg)
{
	g_autofree char *menu = g_find_program_in_path("pOS-powermenu");
	g_autoptr(GError) err = NULL;
	const char *menu_argv[] = { "pOS-powermenu", "restart", NULL };
	const char *hup_argv[] = { "pkill", "-HUP", "-x", "pdwm", NULL };
	gint status = 0;

	if (menu) {
		if (g_spawn_async(NULL, (char **)menu_argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL,
				  NULL, &err)) {
			ps_toast(pg->root, "Shortcuts saved, pdwm restarted");
			return;
		}
		g_clear_error(&err);
	}
	if (g_spawn_sync(NULL, (char **)hup_argv, NULL,
			 G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
				 G_SPAWN_STDERR_TO_DEV_NULL,
			 NULL, NULL, NULL, NULL, &status, NULL) &&
	    g_spawn_check_wait_status(status, NULL))
		ps_toast(pg->root, "Shortcuts saved, pdwm restarted");
	else
		ps_toast(pg->root, "Shortcuts saved. pdwm isn't running, it loads them when it "
				   "starts");
}

static void
finish_apply(struct page *pg, struct build *b)
{
	g_autoptr(GError) err = NULL;
	size_t i;

	pg->saved_at = g_get_monotonic_time();
	if (keys_save_to(&pg->keys, pg->path) != 0) {
		g_autofree char *msg = g_strdup_printf("Couldn't save the keys: %s",
						       g_strerror(errno));

		ps_toast(pg->root, msg);
		return;
	}
	for (i = FIRST_INSTALLED; i < G_N_ELEMENTS(tmp_files); i++) {
		g_autofree char *src = g_build_filename(b->tmp, tmp_files[i], NULL);
		g_autofree char *dst = g_build_filename(pg->dir, tmp_files[i], NULL);

		if (!install_file(src, dst, &err)) {
			g_autofree char *msg = g_strdup_printf(
				"Keys saved, but the new library wasn't put in place: %s. "
				"pdwmc -b builds it",
				err->message);

			ps_toast(pg->root, msg);
			return;
		}
	}
	pg->changed = FALSE;
	sync_pdwmc(pg);
	restart_pdwm(pg);
}

static void
on_build_done(GObject *src, GAsyncResult *res, gpointer data)
{
	struct build *b = data;
	struct page *pg = b->pg;
	g_autofree char *out = NULL;
	g_autoptr(GError) err = NULL;
	gboolean ok;

	ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, NULL, &err);
	if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		build_free(b);
		return; /* the page is gone */
	}
	pg->busy = FALSE;
	if (!ok) {
		show_build_error(pg, err->message);
	} else if (!g_subprocess_get_successful(G_SUBPROCESS(src))) {
		g_strstrip(out);
		show_build_error(pg, *out ? out : "(no output)");
	} else {
		finish_apply(pg, b);
	}
	build_free(b);
	update_apply(pg);
	refresh_rows(pg);
}

static void
on_apply(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	struct build *b;
	g_autoptr(GError) err = NULL;
	g_autoptr(GSubprocess) p = NULL;
	g_autofree char *text = NULL, *kp = NULL, *cc = g_find_program_in_path("cc");

	if (pg->busy || not_ready(pg))
		return;
	if (!cc) {
		ps_toast(pg->root, "There is no C compiler (cc), which pdwm needs to build its "
				   "settings");
		return;
	}
	b = g_new0(struct build, 1);
	b->pg = pg;
	b->tmp = g_dir_make_tmp("physettings-keys-XXXXXX", &err);
	if (!b->tmp) {
		ps_toast(pg->root, err->message);
		g_free(b);
		return;
	}
	text = keys_format(&pg->keys);
	kp = g_build_filename(b->tmp, "keys", NULL);
	if (!g_file_set_contents(kp, text, -1, &err)) {
		ps_toast(pg->root, err->message);
		build_free(b);
		return;
	}
	p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE, &err,
			     "/bin/sh", "-c", build_script, "sh", pg->dir, b->tmp, NULL);
	if (!p) {
		ps_toast(pg->root, err->message);
		build_free(b);
		return;
	}
	pg->busy = TRUE;
	update_apply(pg);
	g_subprocess_communicate_utf8_async(p, NULL, pg->cancel, on_build_done, b);
}

static void
on_revert(GtkButton *btn, gpointer data)
{
	struct page *pg = data;

	if (pg->busy)
		return;
	load(pg);
	ps_toast(pg->root, "Changes reverted");
}

/* --- building the page --------------------------------------------------------------- */

static GtkWidget *
apply_bar_new(struct page *pg)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), *text, *title, *revert;

	gtk_widget_add_css_class(box, "apply-bar");
	text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_hexpand(text, TRUE);
	gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
	title = gtk_label_new("Unsaved changes");
	gtk_widget_add_css_class(title, "title");
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	pg->apply_sub = gtk_label_new(NULL);
	gtk_widget_add_css_class(pg->apply_sub, "dim-label-small");
	gtk_label_set_xalign(GTK_LABEL(pg->apply_sub), 0);
	gtk_label_set_wrap(GTK_LABEL(pg->apply_sub), TRUE);
	gtk_box_append(GTK_BOX(text), title);
	gtk_box_append(GTK_BOX(text), pg->apply_sub);

	revert = gtk_button_new_with_mnemonic("_Revert");
	gtk_widget_set_valign(revert, GTK_ALIGN_CENTER);
	g_signal_connect(revert, "clicked", G_CALLBACK(on_revert), pg);
	pg->apply_btn = gtk_button_new_with_mnemonic("_Apply");
	gtk_widget_add_css_class(pg->apply_btn, "suggested-action");
	gtk_widget_add_css_class(pg->apply_btn, "pill");
	gtk_widget_set_valign(pg->apply_btn, GTK_ALIGN_CENTER);
	g_signal_connect(pg->apply_btn, "clicked", G_CALLBACK(on_apply), pg);

	gtk_box_append(GTK_BOX(box), text);
	gtk_box_append(GTK_BOX(box), revert);
	gtk_box_append(GTK_BOX(box), pg->apply_btn);

	pg->revealer = gtk_revealer_new();
	gtk_revealer_set_transition_type(GTK_REVEALER(pg->revealer),
					 GTK_REVEALER_TRANSITION_TYPE_SLIDE_UP);
	gtk_revealer_set_transition_duration(GTK_REVEALER(pg->revealer), 240);
	gtk_revealer_set_child(GTK_REVEALER(pg->revealer), box);
	return pg->revealer;
}

static GtkWidget *
builtin_group_new(void)
{
	GtkWidget *group = adw_preferences_group_new(), *exp = adw_expander_row_new();
	const struct key_builtin *all;
	size_t n, i;

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(exp), "Built into pdwm");
	adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(exp),
				      "Tags and window stack keys. They are part of pdwm itself, "
				      "so they can't be changed here.");
	all = keys_builtins(&n);
	for (i = 0; i < n; i++) {
		struct key_bind tmp = { .mods = all[i].mods, .keysym = (char *)all[i].keysym };
		GtkWidget *r, *caps;
		const char *sym = all[i].keysym;

		/* the 45 tag keys are summed up as one row each: "1" stands for 1 to 9 */
		if (!strncmp(sym, "XK_", 3) && sym[3] >= '2' && sym[3] <= '9' && !sym[4])
			continue;
		r = adw_action_row_new();
		caps = keycaps_new();
		fill_keycaps(caps, &tmp);
		if (!strcmp(sym, "XK_1")) {
			GtkWidget *last = gtk_widget_get_last_child(caps);
			g_autofree char *what = g_strndup(all[i].what, strlen(all[i].what) - 2);
			g_autofree char *t = g_strdup_printf("%s 1 to 9", what);

			gtk_label_set_text(GTK_LABEL(last), "1–9");
			adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), t);
		} else {
			adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), all[i].what);
		}
		adw_action_row_add_suffix(ADW_ACTION_ROW(r), caps);
		adw_expander_row_add_row(ADW_EXPANDER_ROW(exp), r);
	}
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), exp);
	return group;
}

static void
page_free(gpointer data)
{
	struct page *pg = data;

	g_cancellable_cancel(pg->cancel);
	g_clear_handle_id(&pg->reload_id, g_source_remove);
	if (pg->monitor)
		g_signal_handlers_disconnect_by_data(pg->monitor, pg);
	g_clear_object(&pg->monitor);
	g_clear_object(&pg->cancel);
	g_ptr_array_unref(pg->rows);
	if (pg->loaded)
		keys_free(&pg->keys);
	g_free(pg->path);
	g_free(pg->dir);
	g_free(pg);
}

GtkWidget *
page_keys_new(void)
{
	struct page *pg = g_new0(struct page, 1);
	GtkWidget *prefs, *search_group, *add, *nomatch_group;

	pg->rows = g_ptr_array_new();
	pg->cancel = g_cancellable_new();
	pg->path = keys_default_path();
	pg->dir = pg->path ? g_path_get_dirname(pg->path) : NULL;

	pg->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set_data_full(G_OBJECT(pg->root), "ps-page", pg, page_free);

	prefs = adw_preferences_page_new();
	gtk_widget_set_vexpand(prefs, TRUE);

	search_group = adw_preferences_group_new();
	pg->search = gtk_search_entry_new();
	gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(pg->search),
					      "Search shortcuts, commands or keys");
	g_signal_connect(pg->search, "search-changed", G_CALLBACK(on_search), pg);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(search_group), pg->search);

	pg->group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(pg->group), "Shortcuts");
	add = gtk_button_new_from_icon_name("list-add-symbolic");
	gtk_widget_add_css_class(add, "flat");
	gtk_widget_set_valign(add, GTK_ALIGN_CENTER);
	gtk_widget_set_tooltip_text(add, "Add a shortcut");
	g_signal_connect(add, "clicked", G_CALLBACK(on_add), pg);
	adw_preferences_group_set_header_suffix(ADW_PREFERENCES_GROUP(pg->group), add);

	nomatch_group = adw_preferences_group_new();
	pg->nomatch = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->nomatch), "No shortcut matches");
	gtk_widget_set_visible(pg->nomatch, FALSE);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(nomatch_group), pg->nomatch);

	pg->builtin_group = builtin_group_new();

	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(search_group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(pg->group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(nomatch_group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(pg->builtin_group));

	pg->empty = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(pg->empty), "ps-keys-symbolic");

	pg->stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(pg->stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
	gtk_stack_add_named(GTK_STACK(pg->stack), prefs, "list");
	gtk_stack_add_named(GTK_STACK(pg->stack), pg->empty, "empty");
	gtk_widget_set_vexpand(pg->stack, TRUE);

	gtk_box_append(GTK_BOX(pg->root), pg->stack);
	gtk_box_append(GTK_BOX(pg->root), apply_bar_new(pg));

	load(pg);
	watch(pg);
	return pg->root;
}
