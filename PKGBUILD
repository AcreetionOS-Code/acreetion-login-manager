# Maintainer: Natalie Cole-Clift <spivanatalie64@users.noreply.github.com>
pkgname=acreetion-login-manager
pkgver=0.2.0
pkgrel=1
pkgdesc="AcreetionOS's own display manager (nataliedm) with the monochrome dwm-acreetion greeter"
arch=('x86_64')
url="https://github.com/AcreetionOS-Code/acreetion-login-manager"
license=('GPL-3.0-or-later')
depends=('gtk3' 'pam' 'glib2' 'xorg-server' 'xorg-xauth' 'systemd')
makedepends=('meson' 'ninja')
backup=('etc/nataliedm.conf')
install=nataliedm.install
options=('!emptydirs')

build() {
  # why: this is the repo itself, not a tarball — build out of tree in $srcdir
  # so the checkout stays clean.
  # why: this box has ~/.local/bin wrappers that try to route meson to the
  # local build server; use the real binaries for a local package build.
  env PATH=/usr/bin:/bin /usr/bin/meson setup build "$startdir" --prefix=/usr --buildtype=release
  env PATH=/usr/bin:/bin /usr/bin/meson compile -C build
}

package() {
  DESTDIR="$pkgdir" env PATH=/usr/bin:/bin /usr/bin/meson install -C build
  # why: PAM/sysusers/unit live outside the meson prefix on Arch; meson
  # already installs them with sysconfdir=/etc (absolute) and libdir=lib.
  install -d "$pkgdir/usr/lib/tmpfiles.d"
  cat > "$pkgdir/usr/lib/tmpfiles.d/acreetion-login-manager.conf" <<'TMPF'
d /run/nataliedm 0755 root root -
d /run/nataliedm/greeter 0700 acreetion-greeter acreetion-greeter -
TMPF
}
