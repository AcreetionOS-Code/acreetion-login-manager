# Acreetion Login Manager (`nataliedm`)

AcreetionOS's own display manager — not a greeter riding on LightDM, sddm or
gdm. One small C binary written from scratch on GTK3 + PAM that owns the login
screen end to end:

- acquires a free VT (`VT_OPENQRY`) and starts Xorg for the greeter,
- runs the greeter UI as the unprivileged `acreetion-greeter` user over a Unix
  socket (`/run/nataliedm/socket`),
- authenticates through PAM (`/etc/pam.d/acreetion-login-manager`, same
  `system-login` stack the other DMs use),
- kills the greeter, starts Xorg for the user session on a fresh VT,
- registers the logind session via `pam_systemd` (`pam_open_session`), launches
  the chosen X11 session as the user, waits, closes the session and restarts
  the greeter.

The UI is styled with the same monochrome palette as the `dwm-acreetion`
configuration and its rofi themes.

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
too, text antialiasing is forced grayscale (`gtk-xft-rgba=none`), and any
`background=` wallpaper or `logo=` image is desaturated to luminance before it
is drawn.

Font: `JetBrainsMono Nerd Font` (same as `config.h` / `config.rasi`).
Layout mirrors the dwm session: top bar with brand/tag on the left, clock and
right-edge power buttons (Suspend / Restart / Power off), and a centered
rounded card with a 2px accent border. Selected user rows are accent-on-bg,
exactly like rofi's `element selected`.

## What it does

- Lists real login users (`/etc/passwd`, uid 1000+, real login shell).
- Lists X11 sessions from `/usr/share/xsessions/*.desktop`; defaults to
  `dwm-acreetion`/`dwm` when present.
- Authenticates through PAM with prompts/messages relayed over the socket;
  handles multi-prompt PAM stages and shows errors in `#ffffff`.
- Caps Lock warning while typing in the password field.
- Suspend / Restart / Power off each behind a confirm dialog where **No is the
  default response** — same rule as `dwm-acreetion/scripts/session-btn.sh` so a
  stray Enter cancels. Actions go through `systemctl`.
- Escape clears the password field and message.

### Preview mode

`--preview` runs the same UI against a mock backend, no daemon needed:

```sh
./build/acreetion-login-manager --preview
```

Mock users are `natalie` and `guest`; sessions are `dwm-acreetion`, `Cinnamon`
and `GNOME`. Any password logs in; the password `fail` exercises the error
path. Power buttons only print a preview message — they never act.

## Build

```sh
env PATH=/usr/bin:/bin /usr/bin/meson setup build --prefix=/usr
env PATH=/usr/bin:/bin /usr/bin/meson compile -C build
```

Dependencies: `gtk+-3.0 >= 3.24`, `pam`, `glib-2.0 >= 2.60`, plus
Meson/ninja. Runtime: `xorg-server`, `xorg-xauth`, `systemd`.

(On a box where the `meson`/`ninja`/`gcc` wrappers in `~/.local/bin` route
builds to the local build server, use `/usr/bin/meson` with a clean PATH like
above.)

## Pacman package

```sh
makepkg -f
sudo pacman -U ./acreetion-login-manager-0.2.0-1-x86_64.pkg.tar.zst
```

The package installs:

- `/usr/bin/acreetion-login-manager` (daemon + greeter UI in one binary)
- `/usr/share/acreetion-login-manager/acreetion-login-manager.css`
- `/etc/pam.d/acreetion-login-manager`
- `/etc/nataliedm.conf` (optional greeter settings)
- `/usr/lib/sysusers.d/acreetion-login-manager.conf` (`acreetion-greeter` user)
- `/usr/lib/tmpfiles.d/acreetion-login-manager.conf`
- `/usr/lib/systemd/system/nataliedm.service` (aliases
  `display-manager.service`)

`post_install` creates the `acreetion-greeter` system user via
`systemd-sysusers`.

### Enable it

Disable any other display manager first, then:

```sh
sudo systemctl disable sddm gdm lightdm
sudo systemctl enable --now nataliedm.service
```

`nataliedm.service` has `Alias=display-manager.service` and conflicts with
`getty@tty1.service`, so enabling it points `display-manager.service` at us and
the next boot (or the `--now`) starts the greeter on a free VT.

### Optional greeter settings

`/etc/nataliedm.conf`:

```ini
[greeter]
background = /usr/share/backgrounds/acreetionos.png
logo = /usr/share/pixmaps/acreetionos-logo.png
```

The background is cover-scaled and dimmed behind the card (and desaturated).
Env overrides for testing: `ACREETION_GREETER_BACKGROUND`,
`ACREETION_GREETER_LOGO`, `ACREETION_GREETER_CSS`,
`ACREETION_GREETER_DATADIR`, `ACREETION_DM_SOCKET`.

## Protocol

The greeter is unprivileged; the daemon is root. They talk over
`/run/nataliedm/socket` (root:acreetion-greeter, 0660) with one escaped line
per message, tab-separated fields:

- greeter → daemon: `LIST_USERS`, `LIST_SESSIONS`, `AUTH_START <user>`,
  `RESP <answer>`, `AUTH_CANCEL`, `START_SESSION <user> <session>`,
  `POWER <suspend|restart|shutdown>`, `PING`
- daemon → greeter: `USER ...`, `SESSION ...`, `DEFAULT <key>`, `PROMPT <secret>
  <text>`, `MESSAGE <error> <text>`, `AUTH_OK`, `AUTH_FAIL`, `SESSION_FAIL
  <msg>`, `POWER_OK`, `POWER_FAIL`, `PONG`, `END`

## Verified

- Clean build with zero compiler warnings (GTK3 3.24.52, PAM 1.7.4, GLib 2.90.3).
- Monochrome check: `--preview` at 1920x1080 screenshotted and every pixel
  tested — 0 non-gray pixels (R=G=B), including with a color test wallpaper
  and logo, which are desaturated before drawing.
- Real daemon run on a free VT with `/usr/bin/Xorg`:
  - greeter starts as `acreetion-greeter`, window on the greeter Xorg display,
  - PAM auth succeeds with the user's password, wrong password returns
    `AUTH_FAIL` and re-arms the prompt,
  - `START_SESSION dwm` starts the user Xorg and `dwm`, and `pam_systemd`
    registers a real logind session (verified with `loginctl list-sessions`),
  - `pam_close_session` runs when the session exits and the greeter restarts.
- Pacman package builds with `makepkg -f` and installs with `pacman -U`;
  `systemd-sysusers` creates `acreetion-greeter`.

## Known limitations

- Only X11 sessions from `/usr/share/xsessions` are launchable right now;
  Wayland sessions need the compositor to own the display server.
- `logged_in` is not populated yet (the user list shows logged-in state as
  false).
- No on-screen keyboard / accessibility panel yet.
- Multi-monitor: the greeter window is sized to the primary monitor.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
