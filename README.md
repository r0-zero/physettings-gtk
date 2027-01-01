# physettings-gtk

Settings app for phyOS, written in C with GTK4 and libadwaita. It replaces the old physettings
with a GNOME-style window in the phyOS and ardai look: black, bright blue and red.

The Go and GTK3 version that used to live here is in the history of `master`.

## Pages

- **Status bar** edits the blocks of the bar pdwm shows: pdwmbar when it is installed, otherwise
  the dwmblocks built into pdwm. Both read the same files. A live preview at the top shows the bar
  as it will look. Blocks in the bar can be dragged into a new order, turned on and off, and their
  command, update interval and signal changed. Nothing is written until **Apply**, which saves the
  files; a running pdwmbar picks them up by itself, dwmblocks is restarted. **Revert** reloads
  them. Two blocks on the same signal are flagged, and without pdwmbar so is a command longer than
  dwmblocks can hold (49 characters).
  With pdwmbar installed, a **Font** group sets the bar's font (any installed text font, or
  Monospace, which is the one picked on the Fonts page), its size in pixels and the bar's height.
  The font and size are one marked block in `~/.config/phyos/pdwmbar/style.css` (or the file
  `style=` names); your other rules there stay, and pdwmbar picks the block up at once. Back
  to Monospace at 14px removes the block, so pdwmbar's built-in style applies again
  ("JetBrains Mono", then monospace). The height is `height=` in `[bar]` of `pdwmbar.conf`,
  which pdwmbar reads when it starts, so it shows once pdwm restarts; the row turns red when
  the text is too tall for the bar.
- **Shortcuts** edits pdwm's key bindings, the same `keys` file pdwmc works on. Each shortcut
  shows its keys as keycaps; open it to change the keys (press them in the shortcut window, or
  pick the modifiers and type the key), the command it runs (plainly or in the terminal) or the
  pdwm function it calls. Shortcuts can be added, removed and searched. Two shortcuts on the same
  keys, or one that takes keys pdwm has built in (tags 1 to 9, Win+J/K/V), are flagged; the
  built-in ones are listed at the bottom. **Apply** first builds `libdwm-conf.so` in a temporary
  folder, the way `pdwmc -b` does; only when that works does it write the keys, put the new
  library in place and restart pdwm (`pOS-powermenu restart`, open windows stay). If the build
  fails, the compiler's message is shown and nothing changes. Then `pdwmc -w` runs, so pdwmc and
  its Qt window show the same keys.
- **Compositor** edits picom: backend, vsync, window animations (open, close, next and
  previous tag, and their speed), fading and shadows. It replaces the old Animations tab. Only
  those settings are changed in `picom.conf`, in place, so comments, rules and everything else
  stay as they are. Apply keeps the old file as `picom.conf.bak` and asks picom to reload
  (SIGUSR1); Revert reads the file again. With no `picom.conf` yet the page shows picom's
  defaults and Apply creates the file.
- **Appearance** has what the old Options tab had: the wallpaper, rofi's color scheme and the
  power menu. A preview of the wallpaper sits on top, with thumbnails of the images in
  `/usr/share/wallpapers`, `/usr/share/backgrounds`, `~/.local/share/wallpapers` and the Pictures
  folder (and its `wallpapers` folder); a click on one, or **Choose…** for any jpg or png, sets it
  through `pOS-setbg`, which also updates the lock screen. The color scheme list comes from
  `$pOS_CONFIG_DIR/rofi/colors` with a swatch of each scheme's colors; choosing one points
  `~/.config/rofi/colors.rasi` at it. **Power menu** picks which menu `pOS-powermenu` opens
  (`POWERMENU_ENGINE` in `phyos.conf`): **phyOS**, the GTK menu
  [phyos-powermenu](https://github.com/r0-zero/phyOS-powermenu) (the default when it is
  installed), or **Rofi**. For phyOS it sets whether there is a Sleep tile and a countdown
  for the confirmation, as keys in
  `~/.config/phyos/powermenu/powermenu.conf` (changed in place, the other keys stay). For rofi
  it sets the layout (Default or a `type-N` folder) and its style (the `style-N` themes of that
  layout), the `POWERMENU_TYPE` and `POWERMENU_STYLE` lines. Whether it asks before shutting
  down or restarting (and, in the phyOS menu, logging out) is `POWERMENU_CONFIRM`, which both
  read each time they open. Everything here takes effect at once, so this page has no Apply.
- **Fonts** picks the default sans-serif, serif, monospace and emoji fonts. Each row lists the
  installed fonts that fit (fontconfig's list), each drawn in its own face, with search; a
  preview at the top shows sample text in the fonts picked before anything is saved, and each
  row says which font apps get now. Monospace lists the fonts fontconfig marks fixed-width plus
  those whose name says so (Mono, Code, Nerd Font...), because most Nerd Fonts carry no mark.
  **Apply** writes physettings' own fontconfig file, `~/.config/fontconfig/conf.d/50-physettings-fonts.conf`,
  with one strong alias per font picked; fontconfig reads it before `/etc/fonts/local.conf`, so
  it wins over phyOS-fonts' defaults, and `/etc` is never changed. Picking **System default**
  for all four removes the file. With **Follow the sans-serif font** on, Apply also sets
  `gtk-font-name=Sans, SIZE` in GTK 3's and GTK 4's `settings.ini` (only that line; the old
  file is kept as `settings.ini.bak`), so GTK apps use the sans-serif font at the size chosen.
  It starts off when `gtk-font-name` names another font, so that font stays until you turn it
  on. Apps opened after Apply use the new fonts; this window switches at once. No font cache
  needs rebuilding, since only the configuration changes.
- **Boot** has three tabs. **Splash** picks the plymouth theme phyOS shows while it boots and
  while it asks for the disk password. Each theme in `/usr/share/plymouth/themes` is listed with a sketch of how it
  looks, drawn from its own images (a preview image when it ships one, otherwise its background
  and logo). Picking one only marks it; **Apply** asks first, then runs
  `plymouth-set-default-theme THEME && mkinitcpio -P` as root, because the splash lives in the
  initramfs and only shows once the images are rebuilt. Root comes from `sudo -A` with phyOS's
  password prompt, phyos-askpass (`$SUDO_ASKPASS`, or `pOS-askpass` when that is unset), or
  `pkexec` when there is no askpass helper. If mkinitcpio fails, its output is shown. Below the
  list, **Boot setup** says whether the plymouth hook is in `HOOKS`, whether the kernel command
  line has `splash`, and offers **Rebuild** when the initramfs is older than the theme setting.

  **Boot menu** picks the GRUB theme of the menu shown before that. It lists every folder with a
  `theme.txt` in `/boot/grub/themes` (where the phyOS-grub-*-theme packages install) and
  `/usr/share/grub/themes`, each with the `preview.png` the theme ships, or its background when
  it has none, plus **Plain menu**, GRUB's own text menu. **Apply** asks first, then as root
  sets `GRUB_THEME="PATH/theme.txt"` in `/etc/default/grub` (or comments the line out for the
  plain menu; other lines and comments stay) and runs `grub-mkconfig -o /boot/grub/grub.cfg`,
  the same root path as Splash. grub-mkconfig reads the `/etc/grub.d` scripts phyOS-sysconf's
  `phyOS-grub-conf` hook has already patched, so the quiet boot entries stay. **Boot menu
  setup** warns when a theme can't show (`GRUB_TERMINAL_OUTPUT=console`, a hidden menu, a
  timeout of 0) and offers **Write** when grub.cfg is older than `/etc/default/grub`.

  **Login screen** picks the SDDM theme of the screen where you pick the user and type the
  password, and replaces `pOS-sddm-choose-theme`. It lists every folder with a
  `metadata.desktop` in SDDM's theme folder (`/usr/share/sddm/themes`, or the `ThemeDir=` SDDM
  is told about), each with its name, description and the `Screenshot=` it ships (its
  background when it has none), plus **SDDM default**, SDDM's plain built-in theme. **Try it**
  opens the picked theme in a window with `sddm-greeter-qt6 --test-mode` (or `sddm-greeter`
  for a Qt 5 theme), as you, without root or logging out. **Apply** asks first, then as root
  sets `Current=` in `[Theme]` of `/etc/sddm.conf` in place: other lines and comments stay,
  the old file is kept as `sddm.conf.bak`, and a missing file or section is added. The old
  script overwrote the whole file. `/etc/sddm.conf` is the last file SDDM reads, after
  `/usr/lib/sddm/sddm.conf.d` and `/etc/sddm.conf.d`, so it wins; the tab reads all three to
  show the theme in effect. SDDM loads the theme each time it shows, so nothing restarts.
  **Login screen setup** warns when SDDM isn't the display manager
  (`display-manager.service` points elsewhere or nowhere).
- **ardai** shows whether ardaid is running, whether it is answering, and how many approvals are
  waiting. It asks ardaid over its socket with `{"op":"status"}`.
- **Automation** turns ardai's service watchdog and scheduled jobs on and off and edits them
  (both are in ardai master since 71267e6). The watchdog part lists the user services ardai watches: each can be turned off (it stays in
  `ardai.conf` as a `# watch_unit=` comment), set to restart without asking, or removed, and
  **Add service** adds one; below are the check interval and the hourly limit of restarts
  without asking. Each job shows when it runs and when it runs next; open it to change its
  name, prompt, times (`09:00, 13:30`) or interval (`2h`), days and model, run it now, or
  remove it. A built-in job (`run = maint`) shows as the maintenance report and keeps its
  `run=` line. A job ardai would skip (no prompt, a bad time, both times and an interval, a
  name used twice) says why in red. While ardaid runs, the page asks it every few seconds how
  the services and jobs are doing (`{"op":"units"}`, `{"op":"jobs"}`). Apply writes only the lines that changed;
  ardai reads `jobs.conf` again by itself, and Apply restarts ardai when the watchdog lines
  changed (not while it is answering or waiting for an approval: then the toast says so). If
  ardai or an editor changed a file while you were editing, Apply writes nothing and asks you
  to Revert first.
- **About** has the version, the source link, and the old physettings tools that have no page
  here yet (pdwmc, for window rules, mouse buttons and the look).

The ardai button at the top right of every page opens the Mod+A window (`ardai-popup`); so does
**Ctrl+Space** anywhere in the app. Its dot is blue while ardaid runs, pulses while it answers and
turns red when it is not running.

## Files it touches

| Path | What |
| --- | --- |
| `~/.config/phyos/dwmblocks/dwmblocks.cfg` | the bar's block list, rewritten on Apply |
| `~/.config/phyos/dwmblocks/dwmblocks.cfg.bak` | the list as it was before the last Apply |
| `~/.config/phyos/dwmblocks/statusbar/*.cfg` | one file per block, rewritten only when edited |
| `/usr/share/phyos/dwmblocks/statusbar/*.cfg` | blocks phyOS ships (read only); one that is turned on or edited is copied to the folder above, and a file there with the same name wins |
| `~/.config/phyos/pdwmbar/style.css` | only physettings' marked bar font block, on Apply; the old file is kept as `style.css.bak` |
| `~/.config/phyos/pdwmbar/pdwmbar.conf` | only `height=` in `[bar]`, on Apply when it changed; the old file is kept as `pdwmbar.conf.bak` |
| `~/.config/phyos/pdwm/keys` | pdwm's key bindings, rewritten on Apply (comments are kept) |
| `~/.config/phyos/pdwm/keys.bak` | the keys as they were before the last Apply |
| `~/.config/phyos/pdwm/libdwm-conf.so` | rebuilt on Apply, with `dwm-conf.o`, `dwm-conf.c` and `dwm.h` from `/etc/xdg/pdwm` as pdwmc does |
| `~/.config/picom/picom.conf` | picom's config, only the Compositor page's settings changed (`~/.config/picom.conf` when only that exists) |
| `~/.config/picom/picom.conf.bak` | picom.conf as it was before the last Apply |
| `~/.local/share/bg` | the wallpaper link; `pOS-setbg` changes it (`$XDG_DATA_HOME/bg` when set) |
| `~/.config/rofi/colors.rasi` | rofi's color scheme, a link into `$pOS_CONFIG_DIR/rofi/colors`; a plain file there is kept as `colors.rasi.bak` |
| `~/.config/phyos/phyos.conf` | only `POWERMENU_TYPE`, `POWERMENU_STYLE` and `POWERMENU_CONFIRM` are changed, in place; other lines and comments stay |
| `~/.config/phyos/phyos.conf.bak` | phyos.conf as it was before the last change |
| `~/.config/fontconfig/conf.d/50-physettings-fonts.conf` | the default fonts picked on the Fonts page, rewritten on Apply, removed when all are System default |
| `~/.config/gtk-3.0/settings.ini`, `~/.config/gtk-4.0/settings.ini` | only `gtk-font-name` in `[Settings]`, set on Apply when GTK apps follow sans-serif; the old file is kept as `settings.ini.bak` |
| `$pOS_CONFIG_DIR/rofi` | read only: the color schemes and power menu themes (`/usr/share/phyos/config` when unset) |
| `/etc/plymouth/plymouthd.conf` | `Theme=` in `[Daemon]`, read here and set as root through `plymouth-set-default-theme` on Apply (`/usr/share/plymouth/plymouthd.defaults` when it sets none) |
| `/usr/share/plymouth/themes` | read only: the installed plymouth themes and their images |
| `/etc/mkinitcpio.conf`, `/etc/mkinitcpio.conf.d/*.conf`, `/boot/initramfs-*.img`, `/proc/cmdline` | read only: the Boot setup checks; Apply and Rebuild run `mkinitcpio -P` as root |
| `/etc/default/grub` | `GRUB_THEME=`, read here and set (or commented out) as root on the Boot menu tab's Apply, which also runs `grub-mkconfig`; the other lines are read for the setup checks |
| `/boot/grub/themes`, `/usr/share/grub/themes`, `/boot/grub/grub.cfg` | read only: the installed GRUB themes and their images; grub.cfg's age for the Write check |
| `/etc/sddm.conf` | `Current=` in `[Theme]`, changed in place as root on the Login screen tab's Apply; the old file is kept as `sddm.conf.bak` |
| `/usr/lib/sddm/sddm.conf.d`, `/etc/sddm.conf.d`, `/usr/share/sddm/themes`, `/etc/systemd/system/display-manager.service` | read only: SDDM's other settings, the installed themes and their images, and which display manager is enabled |
| `~/.config/phyos/physettings/settings.conf` | the app's own settings (live preview on or off) |
| `~/.config/phyos/ardai/ardai.conf` | only its `watch_unit`, `watch_interval` and `watch_max_restarts` lines, changed in place on Apply; `local_model` names are read for the job model list |
| `~/.config/phyos/ardai/jobs.conf` | ardai's scheduled jobs, changed in place on Apply |
| `~/.config/phyos/ardai/*.bak` | ardai.conf and jobs.conf as they were before the last Apply |
| `$XDG_RUNTIME_DIR/ardai.sock` | ardaid's socket: status, units and jobs; "Run it now" sends `{"op":"job_run"}` |

`$XDG_CONFIG_HOME` is used instead of `~/.config` when it is set, the same way dwmblocks and pdwmc
do. Applying shortcuts needs `cc` and the X11 headers, like `pdwmc -b`.
If the bar files or the keys change while the app is open (for example from `pOS-make-bar` or
`pdwmc -b`) and there are no unsaved edits, the page reloads them.

## Build

Needs gtk4, libadwaita 1.5 or newer, and fontconfig.

```sh
make
make test          # GTK-free tests for the bar files, the keys file, picom.conf, phyos.conf and
                   # the theme links, plymouth's themes and boot checks, GRUB's themes and /etc/default/grub, SDDM's themes and
                   # sddm.conf, ardai's watchdog
                   # lines and jobs.conf, ardaid's replies, the fonts file, settings.ini and
                   # pdwmbar's font block
./physettings-gtk
./physettings-gtk --page keys   # open straight on a page: bar, keys, picom, appearance,
                                # fonts, plymouth, ardai, automation or about
make install       # PREFIX=/usr by default
```

Only one window runs at a time (`org.phyos.settings`); starting it again raises it, so a pdwm key
or a bar click can run `physettings-gtk --page bar`.

## Code

C11, K&R, tabs, 100 columns.

| File | What |
| --- | --- |
| `src/main.c` | application, CSS, actions and shortcuts |
| `src/window.c` | sidebar, page stack, page animations, header with the ardai button |
| `src/page_bar.c` | status bar page |
| `src/bar.c` | reads and writes the dwmblocks files, no GTK |
| `src/page_keys.c` | shortcuts page and the Apply build |
| `src/keys.c` | reads and writes pdwm's keys file, no GTK |
| `src/page_picom.c` | compositor page |
| `src/picom.c` | finds and edits settings in picom.conf in place, no GTK |
| `src/page_appearance.c` | appearance page: wallpaper thumbnails, rofi colors, power menu |
| `src/appearance.c` | phyos.conf edits, theme lists, the rofi and wallpaper links, no GTK |
| `src/page_fonts.c` | fonts page: font lists, preview, fc-match lookups |
| `src/fontlist.c` | installed font families and the font picker's list rows, shared by two pages |
| `src/barfont.c` | pdwmbar's font block in its style.css and its height, no GTK |
| `src/fonts.c` | physettings' fontconfig file and `gtk-font-name` in settings.ini, no GTK |
| `src/page_boot.c` | boot page: the Splash, Boot menu and Login screen tabs |
| `src/page_plymouth.c` | Splash tab: theme list, previews, the root Apply and Rebuild |
| `src/page_grub.c` | Boot menu tab: GRUB theme list, previews, the root Apply and Write |
| `src/grub.c` | GRUB themes, /etc/default/grub, the menu checks and the root script, no GTK |
| `src/page_sddm.c` | Login screen tab: SDDM theme list, previews, Try it and the root Apply |
| `src/sddm.c` | SDDM themes, sddm.conf and its folders, the display manager link and the root script, no GTK |
| `src/plymouth.c` | plymouth themes, plymouthd.conf, mkinitcpio HOOKS and the boot checks, no GTK |
| `src/page_ardai.c`, `src/ardai.c` | ardai page and the socket watcher shared with the header |
| `src/ardai_status.c` | socket path and the status, units, jobs and job_run replies, no GTK |
| `src/page_automation.c` | automation page: ardai's watchdog and scheduled jobs |
| `src/ardai_watch.c` | edits the watchdog lines in ardai.conf in place, no GTK |
| `src/ardai_jobs.c` | edits jobs.conf in place and checks jobs the way ardaid does, no GTK |
| `src/conffile.c` | reading, atomic writing and line splitting for the two above, no GTK |
| `src/page_about.c` | about page |
| `data/` | CSS, icons and logos, compiled into the binary as a GResource |
