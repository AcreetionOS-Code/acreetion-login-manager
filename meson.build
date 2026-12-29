project('acreetion-login-manager', 'c',
  version: '0.2.0',
  license: 'GPL-3.0-or-later',
  default_options: ['c_std=gnu11', 'warning_level=2'])

prefix = get_option('prefix')
datadir = get_option('datadir')
libdir = get_option('libdir')
sysconfdir = get_option('sysconfdir')

if not sysconfdir.startswith('/')
  sysconfdir = join_paths(prefix, sysconfdir)
endif

pkgdatadir_rel = join_paths(datadir, meson.project_name())
pkgdatadir_abs = join_paths(prefix, pkgdatadir_rel)

gtkdep = dependency('gtk+-3.0', version: '>= 3.24')
pamdep = dependency('pam')
glibdep = dependency('glib-2.0', version: '>= 2.60')

# why: the daemon starts the greeter UI as a different user from an arbitrary
# working directory, so the CSS location has to be baked into the binary.
# ACREETION_PKGDATADIR is the installed share/acreetion-login-manager directory;
# the dev fallbacks (env var + ./data) are only used when running --preview.
add_project_arguments(
  '-DACREETION_PKGDATADIR="@0@"'.format(pkgdatadir_abs),
  '-DACREETION_GREETER_CONFIG="@0@"'.format(join_paths(sysconfdir, 'nataliedm.conf')),
  language: 'c',
)

executable('acreetion-login-manager',
  sources: [
    'src/main.c',
    'src/ui.c',
    'src/daemon.c',
    'src/native.c',
    'src/proto.c',
    'src/preview.c',
  ],
  dependencies: [gtkdep, pamdep, glibdep],
  install: true,
)

install_data('data/acreetion-login-manager.css',
  install_dir: pkgdatadir_rel,
)

install_data('data/acreetion-login-manager.conf',
  install_dir: sysconfdir,
  rename: 'nataliedm.conf',
)

# nataliedm PAM service (same name as the PAM service string in daemon.c)
install_data('data/acreetion-login-manager.pam',
  install_dir: join_paths(sysconfdir, 'pam.d'),
  rename: 'acreetion-login-manager',
)

# creates the unprivileged acreetion-greeter account at boot/install
install_data('data/acreetion-login-manager.sysusers',
  install_dir: join_paths(prefix, libdir, 'sysusers.d'),
  rename: 'acreetion-login-manager.conf',
)

# why: the unit is named nataliedm.service; Alias=display-manager.service makes
# `systemctl enable --now nataliedm.service` the one command that switches the
# boot display manager without touching getty or graphical.target.
install_data('data/nataliedm.service',
  install_dir: join_paths(prefix, libdir, 'systemd', 'system'),
)
