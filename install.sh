#!/usr/bin/env bash
# Install or update Minnow. Type this in a terminal as your normal user:
#   curl -L zelmari.github.io/minnow/i | bash
# (the same file as https://raw.githubusercontent.com/Zelmari/minnow/main/install.sh)
#
# Arch Linux and CachyOS: trusts the Minnow signing key, adds the signed [minnow]
#   pacman repository, and installs Minnow. Later updates arrive with `pacman -Syu`.
# Ubuntu 26.04 LTS and Fedora 45: downloads the latest release's packages, checks
#   them against its SHA256SUMS, and installs them with apt or dnf. Run the same
#   command again to update.
# Running it again is always safe.
#
# To try a test build of the release workflow, name its releases, for example:
#   MINNOW_RELEASE=ci-test MINNOW_REPO=repo-ci-test MINNOW_KEY_REF=BRANCH bash install.sh
set -euo pipefail

github_repo="Zelmari/minnow"
key_fingerprint="334E598166D526022625882DF964EC18890E5217"
key_url="https://raw.githubusercontent.com/$github_repo/${MINNOW_KEY_REF:-main}/packaging/repo/minnow-repo.asc"
repo_url="https://github.com/$github_repo/releases/download/${MINNOW_REPO:-repo}"
release_api="https://api.github.com/repos/$github_repo/releases/${MINNOW_RELEASE:+tags/}${MINNOW_RELEASE:-latest}"
pacman_conf=/etc/pacman.conf

say() { printf '\033[1m==> %s\033[0m\n' "$*"; }
fail() { printf 'minnow install: %s\n' "$*" >&2; exit 1; }

# fetch URL [FILE]: download with curl, or wget where curl is missing.
fetch() {
    if command -v curl >/dev/null; then
        if [[ $# == 2 ]]; then curl -fsSL "$1" -o "$2"; else curl -fsSL "$1"; fi
    elif command -v wget >/dev/null; then
        if [[ $# == 2 ]]; then wget -qO "$2" "$1"; else wget -qO- "$1"; fi
    else
        fail "curl or wget is required"
    fi
}

install_arch() {
    say "Trusting the Minnow signing key ${key_fingerprint: -16}"
    fetch "$key_url" "$work/minnow-repo.asc"
    local downloaded
    downloaded=$(gpg --batch --with-colons --import-options show-only --import "$work/minnow-repo.asc" 2>/dev/null |
        awk -F: '/^fpr/{print $10; exit}')
    [[ $downloaded == "$key_fingerprint" ]] || fail "the downloaded key does not match fingerprint $key_fingerprint"
    trust_key() {
        sudo pacman-key --add "$work/minnow-repo.asc" >/dev/null 2>&1 &&
            sudo pacman-key --lsign-key "$key_fingerprint" >/dev/null 2>&1
    }
    if ! trust_key; then
        # Fresh images (containers, bootstrap tarballs) ship without an initialized keyring.
        sudo pacman-key --init >/dev/null 2>&1
        sudo pacman-key --populate >/dev/null 2>&1
        trust_key || { sudo pacman-key --lsign-key "$key_fingerprint"; fail "pacman could not trust the Minnow signing key"; }
    fi

    if grep -q '^\[minnow\]' "$pacman_conf"; then
        say "The [minnow] repository is already in $pacman_conf"
    else
        say "Adding the [minnow] repository to $pacman_conf"
        printf '\n[minnow]\nSigLevel = Required DatabaseRequired\nServer = %s\n' "$repo_url" |
            sudo tee -a "$pacman_conf" >/dev/null
    fi

    say "Installing Minnow (this also upgrades the system, as pacman requires)"
    local confirm=()
    $interactive || confirm=(--noconfirm)
    sudo pacman -Syu --needed "${confirm[@]}" minnow < "$prompt_input"
    installed_version=$(pacman -Q minnow | cut -d' ' -f2)
    update_hint="sudo pacman -Syu"
}

# download_release PATTERN...: download the latest release's files whose names match
# the extended regular expressions, plus SHA256SUMS, and verify every one of them.
download_release() {
    say "Finding the ${MINNOW_RELEASE:-latest} Minnow release"
    local urls name pattern
    urls=$(fetch "$release_api" |
        grep -o '"browser_download_url": *"[^"]*"' | sed 's/.*"\(https[^"]*\)"$/\1/')
    [[ -n $urls ]] || fail "could not read the ${MINNOW_RELEASE:-latest} release from GitHub"
    url_for() { awk -v n="$1" '{ f = $0; sub(/.*\//, "", f) } f == n { print; exit }' <<< "$urls"; }
    fetch "$(url_for SHA256SUMS)" "$work/SHA256SUMS"
    for pattern in "$@"; do
        name=$(sed 's|.*/||' <<< "$urls" | grep -E "^$pattern\$" | head -n 1)
        [[ -n $name ]] || fail "the release has no file matching $pattern"
        awk -v n="$name" '$2 == n { found = 1 } END { exit !found }' "$work/SHA256SUMS" ||
            fail "$name is missing from SHA256SUMS"
        say "Downloading $name"
        fetch "$(url_for "$name")" "$work/$name"
    done
    (cd "$work" && sha256sum --check --strict --ignore-missing --quiet SHA256SUMS) ||
        fail "a downloaded file does not match SHA256SUMS"
    say "Checked the downloads against SHA256SUMS"
}

install_ubuntu() {
    download_release 'minnow-.*-ubuntu26\.04-x86_64\.deb'
    say "Installing Minnow with apt"
    local confirm=()
    $interactive || confirm=(-y)
    # apt runs as the _apt user, which must be able to read the downloads.
    chmod 755 "$work"; chmod 644 "$work"/*.deb
    sudo apt-get install "${confirm[@]}" "$work"/*.deb < "$prompt_input"
    installed_version=$(dpkg-query -W -f '${Version}' minnow)
    update_hint="run this installer again"
}

install_fedora() {
    download_release 'minnow-.*-fedora45-x86_64\.rpm'
    say "Installing Minnow with dnf"
    local confirm=()
    $interactive || confirm=(-y)
    sudo dnf install "${confirm[@]}" "$work"/*.rpm < "$prompt_input"
    installed_version=$(rpm -q --qf '%{VERSION}-%{RELEASE}' minnow)
    update_hint="run this installer again"
}

main() {
    [[ $(uname -m) == x86_64 ]] || fail "Minnow packages are built for x86-64 only"
    local id="" version=""
    if [[ -r /etc/os-release ]]; then
        id=$(. /etc/os-release && printf '%s' "${ID:-}")
        version=$(. /etc/os-release && printf '%s' "${VERSION_ID:-}")
    fi
    local distro
    if [[ -x /usr/bin/pacman && -f $pacman_conf ]]; then
        distro=arch
    elif [[ $id == ubuntu && $version == 26.04 ]]; then
        distro=ubuntu
    elif [[ $id == fedora && $version == 45 ]]; then
        distro=fedora
    else
        fail "Minnow packages are for Arch Linux, CachyOS, Ubuntu 26.04 LTS and Fedora 45; this system is ${id:-unknown} ${version}. See https://github.com/$github_repo#build-from-source"
    fi

    if [[ $EUID == 0 ]]; then sudo() { "$@"; }; else command -v sudo >/dev/null || fail "sudo is required"; fi
    # When piped into bash, stdin is the script, so questions are read from the terminal.
    # Without a terminal (CI, containers), the package manager runs unattended.
    if { : < /dev/tty; } 2>/dev/null; then interactive=true; prompt_input=/dev/tty; else interactive=false; prompt_input=/dev/null; fi

    work=$(mktemp -d)
    trap 'rm -rf -- "$work"' EXIT
    "install_$distro"
    # So that the user's service manager knows minnow.service without a new login.
    [[ $EUID == 0 ]] || systemctl --user daemon-reload 2>/dev/null || true

    say "Minnow $installed_version is installed"
    printf 'Make an empty config to start from with: minnow init\n'
    printf 'Then start Minnow with your compositor, for example with "exec minnow" in its autostart.\n'
    printf 'The lines for each compositor: https://github.com/%s/blob/main/docs/example-configs.md#keys-and-starting-with-the-session\n' "$github_repo"
    printf 'To update later: %s\n' "$update_hint"
}

# Everything above only defines functions, so a download cut off part-way runs nothing.
main "$@"
