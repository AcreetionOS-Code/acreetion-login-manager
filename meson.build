project('acreetion-login-manager', 'c',
  version: '0.1.0',
  license: 'GPL-3.0-or-later',
  default_options: ['c_std=gnu11', 'warning_level=2'])

prefix = get_option('prefix')
datadir = get_option('datadir')
sysconfdir = get_option('sysconfdir')

if not sysconfdir.startswith('/')
  sysconfdir = join_paths(prefix, sysconfdir)
endif

pkgdatadir_rel = join_paths(datadir, meson.project_name())
pkgdatadir_abs = join_paths(prefix, pkgdatadir_rel)
xgreetersdir_rel = join_paths(datadir, 'xgreeters')

gtkdep = dependency('gtk+-3.0', version: '>= 3.24')
lightdmdep = dependency('liblightdm-gobject-1', version: '>= 1.30')
glibdep = dependency('glib-2.0', version: '>= 2.60')

# why: LightDM launches the greeter from an arbitrary working directory, so
# the CSS location has to be baked into the binary. ACREETION_PKGDATADIR is
# the installed share/acreetion-login-manager directory; the dev fallbacks
# (env var + ./data) are only used when running --preview from a checkout.
add_project_arguments(
  '-DACREETION_PKGDATADIR="@0@"'.format(pkgdatadir_abs),
  '-DACREETION_GREETER_CONFIG="@0@"'.format(join_paths(sysconfdir, 'lightdm', 'acreetion-login-manager.conf')),
  language: 'c',
)

executable('acreetion-login-manager',
  sources: [
    'src/main.c',
    'src/ui.c',
    'src/lightdm.c',
    'src/preview.c',
  ],
  dependencies: [gtkdep, lightdmdep, glibdep],
  install: true,
)

install_data('data/acreetion-login-manager.css',
  install_dir: pkgdatadir_rel,
)

install_data('data/acreetion-login-manager.desktop',
  install_dir: xgreetersdir_rel,
)

# why: this is the whole point of the project — LightDM greeter-session points
# at our greeter instead of lightdm-gtk-greeter. A conf.d drop-in beats editing
# the distro lightdm.conf in place, and still gets read by LightDM.
install_data('data/60-acreetion-login-manager.conf',
  install_dir: join_paths(sysconfdir, 'lightdm', 'lightdm.conf.d'),
)

install_data('data/acreetion-login-manager.conf',
  install_dir: join_paths(sysconfdir, 'lightdm'),
)
