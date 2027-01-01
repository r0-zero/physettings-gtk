/*
 * page_boot — everything that shows before the desktop, in three tabs: Splash, the plymouth
 * theme shown while phyOS boots and asks for the disk password (page_plymouth), Boot menu,
 * the GRUB theme shown before that (page_grub), and Login screen, the SDDM theme shown after
 * the splash (page_sddm). Each tab keeps its own Apply bar, as each change runs its own root
 * command.
 *
 * PHYSETTINGS_BOOT_TAB=menu or =login opens the page on that tab, for screenshots and tests.
 */
#include "page_boot.h"

#include <adwaita.h>

#include "page_grub.h"
#include "page_plymouth.h"
#include "page_sddm.h"

GtkWidget *
page_boot_new(void)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	GtkWidget *switcher = adw_view_switcher_new();
	AdwViewStack *stack = ADW_VIEW_STACK(adw_view_stack_new());
	const char *tab = g_getenv("PHYSETTINGS_BOOT_TAB");

	adw_view_stack_add_titled_with_icon(stack, page_plymouth_new(), "splash", "Splash",
					    "ps-plymouth-symbolic");
	adw_view_stack_add_titled_with_icon(stack, page_grub_new(), "menu", "Boot menu",
					    "ps-grub-symbolic");
	adw_view_stack_add_titled_with_icon(stack, page_sddm_new(), "login", "Login screen",
					    "ps-sddm-symbolic");
	gtk_widget_set_vexpand(GTK_WIDGET(stack), TRUE);
	if (tab && *tab)
		adw_view_stack_set_visible_child_name(stack, tab);

	adw_view_switcher_set_stack(ADW_VIEW_SWITCHER(switcher), stack);
	adw_view_switcher_set_policy(ADW_VIEW_SWITCHER(switcher), ADW_VIEW_SWITCHER_POLICY_WIDE);
	gtk_widget_set_halign(switcher, GTK_ALIGN_CENTER);
	gtk_widget_add_css_class(switcher, "boot-tabs");

	gtk_box_append(GTK_BOX(box), switcher);
	gtk_box_append(GTK_BOX(box), GTK_WIDGET(stack));
	return box;
}
