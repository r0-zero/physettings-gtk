# physettings-gtk

Settings app for phyOS, written in C with GTK4 and libadwaita. It replaces the old physettings
with a GNOME-style window in the phyOS and ardai look: black, bright blue and red.

The Go and GTK3 version that used to live here is in the history of `master`.

## Pages

- **Status bar** edits the bar pdwm draws (the dwmblocks built into pdwm). A live preview at the
  top shows the bar as it will look. Blocks in the bar can be dragged into a new order, turned on
  and off, and their command, update interval and signal changed. Nothing is written until
  **Apply**, which saves the files and restarts dwmblocks; **Revert** reloads them. Two blocks on
  the same signal, or a command longer than dwmblocks can hold (49 characters), are flagged.
- **Compositor** edits picom: backend, vsync, window animations (open, close, next and
  previous tag, and their speed), fading and shadows. It replaces the old Animations tab. Only
  those settings are changed in `picom.conf`, in place, so comments, rules and everything else
  stay as they are. Apply keeps the old file as `picom.conf.bak` and asks picom to reload
  (SIGUSR1); Revert reads the file again. With no `picom.conf` yet the page shows picom's
  defaults and Apply creates the file.
- **ardai** shows whether ardaid is running, whether it is answering, and how many approvals are
  waiting. It asks ardaid over its socket with `{"op":"status"}`.
- **About** has the version, the source link, and the old physettings tools that have no page
  here yet (GRUB theme, SDDM theme, pdwm control center).

The ardai button at the top right of every page opens the Mod+A window (`ardai-popup`); so does
**Ctrl+Space** anywhere in the app. Its dot is blue while ardaid runs, pulses while it answers and
turns red when it is not running.

## Files it touches

| Path | What |
| --- | --- |
| `~/.config/phyos/dwmblocks/dwmblocks.cfg` | the bar's block list, rewritten on Apply |
| `~/.config/phyos/dwmblocks/dwmblocks.cfg.bak` | the list as it was before the last Apply |
| `~/.config/phyos/dwmblocks/statusbar/*.cfg` | one file per block, rewritten only when edited |
| `~/.config/picom/picom.conf` | picom's config, only the Compositor page's settings changed (`~/.config/picom.conf` when only that exists) |
| `~/.config/picom/picom.conf.bak` | picom.conf as it was before the last Apply |
| `~/.config/phyos/physettings-gtk.conf` | the app's own settings (live preview on or off) |
| `$XDG_RUNTIME_DIR/ardai.sock` | ardaid's socket, read only |

`$XDG_CONFIG_HOME` is used instead of `~/.config` when it is set, the same way dwmblocks does.
If the bar files change while the app is open (for example from `pOS-make-bar`) and there are no
unsaved edits, the page reloads them.

## Build

Needs gtk4 and libadwaita 1.5 or newer.

```sh
make
make test          # GTK-free tests for the bar files, picom.conf and the ardai status reply
./physettings-gtk
./physettings-gtk --page bar    # open straight on a page: bar, picom, ardai or about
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
| `src/page_picom.c` | compositor page |
| `src/picom.c` | finds and edits settings in picom.conf in place, no GTK |
| `src/page_ardai.c`, `src/ardai.c` | ardai page and the socket watcher shared with the header |
| `src/ardai_status.c` | socket path and status reply parsing, no GTK |
| `src/page_about.c` | about page |
| `data/` | CSS, icons and logos, compiled into the binary as a GResource |
