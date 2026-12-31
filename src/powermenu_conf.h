/*
 * powermenu_conf — the settings file of phyos-powermenu, the GTK power menu:
 * $XDG_CONFIG_HOME/phyos/powermenu/powermenu.conf, "key = value" lines.
 *
 * The Appearance page changes a few keys (layout, actions, countdown) in place: the value of
 * the key's last line is replaced, or "key = value" is added at the end, so comments and the
 * user's other keys (commands, select, grab) stay as they were. GTK-free, tested on its own.
 *
 * Which menu pOS-powermenu opens is POWERMENU_ENGINE in phyos.conf: "gtk" or "rofi"; unset
 * means the GTK menu when phyos-powermenu is installed.
 */
#ifndef POWERMENU_CONF_H
#define POWERMENU_CONF_H

#define PHYCONF_POWERMENU_ENGINE "POWERMENU_ENGINE"

/* the tiles phyos-powermenu shows when its file has no actions line */
#define PMCONF_DEFAULT_ACTIONS "lock logout poweroff reboot renew"

/* $XDG_CONFIG_HOME/phyos/powermenu/powermenu.conf, malloc'd; NULL without XDG_CONFIG_HOME/HOME */
char *pmconf_default_path(void);

/* value of the last "key = value" line, trailing "# comment" removed, malloc'd; NULL when unset */
char *pmconf_get(const char *text, const char *key);

/* text with key set to value (see above), malloc'd. text may be NULL (no file yet). */
char *pmconf_set(const char *text, const char *key, const char *value);

/* 1 when the space separated list holds id */
int pmconf_has_action(const char *actions, const char *id);

/*
 * the list with id added (on) or removed (off), malloc'd. An added action goes where it
 * stands in the menu's own order (lock logout suspend hibernate poweroff reboot renew):
 * before the first listed action that comes after it there, otherwise at the end.
 */
char *pmconf_toggle_action(const char *actions, const char *id, int on);

/* 1 when pOS-powermenu opens the GTK menu for this POWERMENU_ENGINE value */
int pmconf_engine_is_gtk(const char *engine, int gtk_installed);

#endif
