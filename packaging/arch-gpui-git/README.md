# xpcog-gpui-git

A VCS package for Arch that builds the GPUI player from the head of the
`gpui-frontend` branch. `packaging/arch/` is the released player's package;
this one has no release behind it.

```sh
cd packaging/arch-gpui-git
makepkg -si
```

It provides and conflicts with `xpcog`: both install `/usr/bin/XPCog`, and they
share one settings file and one library, so only one is installed at a time.

What differs from `packaging/arch/PKGBUILD`, and nothing else does:

- The source is the branch, not a release tarball, so there is no checksum and
  `pkgver()` names the commit: `<version>.r<commits>.g<hash>`.
- vcpkg is checked out in `prepare()` at the commit the branch's own
  `vcpkg.json` names, instead of being pinned in the PKGBUILD. A pin in this
  file would go stale the first time the branch moved its baseline.

`tools/aur-release/aur-release.sh` does not know about this package: it
checksums a release tarball, which this has none of. A VCS package is pushed to
the AUR once and only again when the PKGBUILD itself changes.

Not published. Nothing here has been pushed to the AUR.
