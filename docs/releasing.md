# Publishing a release

Releases are built and published by GitHub Actions
(`.github/workflows/release.yml`), so any computer that can push a tag can
make one. Set the version in `meson.build` and in `packaging/aur/PKGBUILD`
(`pkgver` and `_release_tag`; then `makepkg --printsrcinfo > .SRCINFO` in that
folder), commit, then push a matching tag:

```sh
git tag -a v1.0.0 -m "Minnow 1.0.0" && git push origin v1.0.0
```

The workflow checks that the tag matches `meson.build`. It builds the Arch,
Fedora 45 and Ubuntu 26.04 packages from the tag in clean containers, so they
link current libraries. It creates the GitHub release with `SHA256SUMS`, then
signs the Arch package into the `[minnow]` pacman repository. To write the
release notes yourself, draft a release for the tag before pushing it. The
workflow adds the packages to the draft, and you publish it with
`gh release edit v1.0.0 --draft=false --latest`. Otherwise it generates notes
from the commits and publishes the release itself.

Every download is called `NAME-VERSION-PLATFORM-x86_64.EXT`, for example
`minnow-1.0.0-fedora45-x86_64.rpm`; the source archive is
`minnow-1.0.0-source.tar.gz`. The workflow renames the packages when it
collects them, and `install.sh` finds them by these names. The versions inside
the packages do not change, and the pacman repository keeps the name that
`makepkg` gives.

## What the packages contain

All five programs (`minnow`, `minnowctl`, `minnow-lock`, and `minnow-auth` and
`minnow-image` in `/usr/libexec/minnow`, on Arch in `/usr/lib/minnow`), the
graphics module `minnow-gpu.so`, the
Lua library and the guide in `share/minnow`, the user service
`minnow.service` and `/etc/pam.d/minnow-lock`. They are release builds with
link-time optimization and without the tests.

Lua 5.5 and Yoga are built in from `subprojects/`, as everywhere. Ubuntu 26.04
has a HarfBuzz and wayland-protocols that are too old, and no wlr-protocols. So
`packaging/ubuntu/prepare-build` builds HarfBuzz into Minnow's own library
folder, `/usr/lib/x86_64-linux-gnu/minnow`, where `minnow` and `minnow-lock`
find it, and fetches both protocol collections for the build only. All three
are pinned to a checksum or a commit there. `packaging/ubuntu/pkg-config` shows
that HarfBuzz to Minnow alone: librsvg and Pango want Ubuntu's.

After each build, `packaging/ci/check-install` installs the Fedora and Ubuntu
packages in fresh containers. Every program must find its libraries and start,
and a config with text and an SVG picture must draw. The pictures are kept with
the workflow run.

Fontconfig, PipeWire, librsvg and libsystemd are loaded while Minnow runs, so
the package tools do not find them in the programs. Each recipe lists them by
hand, with the `login` PAM file that `minnow-lock` uses: `packaging/PKGBUILD`,
`packaging/fedora/minnow.spec` and `packaging/ubuntu/build-package`.

## Test the workflow

To test it without touching the real release or repository, run it from the
Actions tab ("Run workflow") with test names, for example
`release_tag: ci-test` and `repo_release: repo-ci-test`. Starting it by hand
needs the workflow on `main`. Before that, push a branch whose workflow also
starts on a push of that branch: everything but a tag uses the two test names.

Then try the installer against the test build, on a test computer:

```sh
MINNOW_RELEASE=ci-test MINNOW_REPO=repo-ci-test MINNOW_KEY_REF=BRANCH bash install.sh
```

Delete both releases and their tags afterwards:

```sh
gh release delete ci-test --cleanup-tag --yes
gh release delete repo-ci-test --cleanup-tag --yes
```

## The pacman repository

The `[minnow]` repository is the GitHub release tagged `repo`, and it holds
only the newest package. Its signing key is the repository secret
`MINNOW_REPO_SIGNING_KEY`. The key's fingerprint is pinned in `install.sh`,
and its public half is `packaging/repo/minnow-repo.asc`. Keep an offline
backup of the secret key: GitHub secrets cannot be read back.

To publish by hand instead, with the key in `~/.local/share/minnow-repo/gnupg`
(or `MINNOW_REPO_GNUPGHOME`):

```sh
packaging/prepare-source /tmp/minnow-stage
sudo packaging/repo/build-package /tmp/minnow-stage
packaging/repo/publish /tmp/minnow-stage/minnow-*-x86_64.pkg.tar.zst
```

## The install page

`.github/workflows/pages.yml` publishes `install.sh` as
<https://zelmari.github.io/minnow/i>, with `packaging/pages/index.html`, each
time one of them changes on `main`.
