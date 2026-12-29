# Acreetion Login Manager

AcreetionOS's own login manager: a LightDM greeter written in C + GTK3 and
styled with the same monochrome palette as the `dwm-acreetion` configuration
and its rofi themes. It replaces `lightdm-gtk-greeter` as the greeter LightDM launches; PAM,
the X server and session switching stay with LightDM through
`liblightdm-gobject`.

![Acreetion Login Manager preview](docs/screenshot.png)

## Theme

Monochrome, taken straight from `dwm-acreetion/config.h` (the 2026-12-29
grayscale conversion):

| Token | Color | Used for |
|-------|-------|----------|
| bg | `#0a0a0a` | background |
| panel | `#121212` | top bar, login card, menus |
| box | `#1b1b1b` | inputs, session picker, avatars |
| border | `#2b2b2b` | input/avatar borders |
| accent | `#8a8a8a` | top-bar border, card border, selected user, login button |
| accent_dim | `#4a4a4a` | 3px top-bar underline (`borderpx = 3`) |
| mint | `#c0c0c0` | hover, avatar lettering, caps warning |
| bright | `#ececec` | text |
| muted | `#a3a3a3` | secondary text, prompts |
| urgent | `#ffffff` | auth errors |

No color anywhere on the display: the cairo glow/dim in `ui.c` is grayscale
too, and any `background=` wallpaper or `logo=` image is desaturated to
luminance before it is drawn.

Font: `JetBrainsMono Nerd Font` (same as `config.h` / `config.rasi`).
Layout mirrors the dwm session: top bar with brand/tag on the left, clock and
right-edge power buttons (Suspend / Restart / Power off), and a centered
rounded card with a 2px accent border. Selected user rows are accent-on-bg,
exactly like rofi's `element selected`.

## What it does

- Lists LightDM users (avatar initial, display name, username).
- Lists sessions from `lightdm_get_sessions()`; preselects LightDM's default /
  last session hint, falling back to `dwm-acreetion` if present.
- Authenticates through LightDM (`show-prompt` / `respond` /
  `authentication-complete` / `reset`), handles multi-prompt PAM stages and
  displays `show-message` errors in `#ffffff`.
- Caps Lock warning while typing in the password field.
- Suspend / Restart / Power off gated by `lightdm_get_can_suspend/restart/shutdown`,
  each behind a confirm dialog where **No is the default response** — same rule
  as `dwm-acreetion/scripts/session-btn.sh` so a stray Enter cancels.
- Escape clears the password field and message.

### Preview mode

`--preview` runs the same UI against a mock backend, no LightDM session needed:

```sh
./build/acreetion-login-manager --preview
```

Mock users are `natalie` and `guest`; sessions are `dwm-acreetion`, `Cinnamon`
and `GNOME`. Any password logs in; the password `fail` exercises the error
path. Power buttons only print a preview message — they never act.

## Build

```sh
meson setup build --prefix=/usr
meson compile -C build
```

Dependencies: `gtk+-3.0 >= 3.24`, `liblightdm-gobject-1 >= 1.30`,
`glib-2.0 >= 2.60`, plus Meson/ninja.

Note: on a box where the `meson`/`ninja`/`gcc` wrappers in `~/.local/bin`
route builds to the local build server, use `/usr/bin/meson` with a clean PATH
for a local build:

```sh
env PATH=/usr/bin:/bin /usr/bin/meson setup build --prefix=/usr
env PATH=/usr/bin:/bin /usr/bin/meson compile -C build
```

## Install

```sh
sudo meson install -C build
```

This installs:

- `/usr/bin/acreetion-login-manager`
- `/usr/share/acreetion-login-manager/acreetion-login-manager.css`
- `/usr/share/xgreeters/acreetion-login-manager.desktop`
- `/etc/lightdm/lightdm.conf.d/60-acreetion-login-manager.conf`
  (`greeter-session=acreetion-login-manager`)
- `/etc/lightdm/acreetion-login-manager.conf` (optional greeter settings)

Then restart LightDM (or reboot) to land on the new greeter. To go back, delete
the drop-in and restart LightDM — `lightdm-gtk-greeter` is untouched.

### Optional greeter settings

`/etc/lightdm/acreetion-login-manager.conf`:

```ini
[greeter]
background = /usr/share/backgrounds/acreetionos.png
logo = /usr/share/pixmaps/acreetionos-logo.png
```

The background is cover-scaled and dimmed behind the card. Env overrides for
testing: `ACREETION_GREETER_BACKGROUND`, `ACREETION_GREETER_LOGO`,
`ACREETION_GREETER_CSS`, `ACREETION_GREETER_DATADIR`.

## Verified

- Local build with zero compiler warnings (GTK3 3.24.52, liblightdm-gobject 1.33.1).
- Monochrome check: `--preview` at 1920x1080 screenshotted and every pixel
  tested — 0 non-gray pixels (R=G=B), including with a color test wallpaper
  and logo, which are desaturated before drawing.
- Ran `--preview` under `Xvfb` 1920x1080 and 1280x1024, screenshotted it, and
  drove it with `xdotool`:
  - login (any password) shows the success message and returns to the prompt,
  - password `fail` shows the error line and re-arms the prompt,
  - user switch, session switch (dwm-acreetion / Cinnamon / GNOME),
  - Caps Lock warning,
  - Escape clears input/message,
  - Power off opens the confirm dialog; Enter cancels (`No` default); confirming
    reports the preview no-op,
  - background image setting renders and dims correctly.
- **Not verified here:** the real LightDM path (no LightDM session was restarted
  from this desktop session). That path compiles and follows the
  `liblightdm-gobject` greeter API, but needs a boot/lightdm restart to see live.

## Known limitations

- Does not implement LightDM's `hide-users` hint (manual username entry); it
  shows the user list LightDM provides. If zero users are returned it says so.
- No on-screen keyboard / accessibility panel yet.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
