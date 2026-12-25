#!/usr/bin/env bash
# Runs inside the Arch ISO, over SSH, on the empty VM disk. Called by `vm create`.
set -euo pipefail

ssh_key=$1
disk=/dev/sda
[[ $(systemd-detect-virt) == oracle ]] || { echo "not a VirtualBox VM, refusing" >&2; exit 1; }
[[ -z $(lsblk -nro FSTYPE "$disk" | tr -d '[:space:]') ]] || { echo "$disk is not empty" >&2; exit 1; }

sgdisk -n1:0:+512M -t1:ef00 -n2:0:0 -t2:8304 "$disk" >/dev/null
udevadm settle
mkfs.fat -F32 "${disk}1" >/dev/null
mkfs.ext4 -q "${disk}2"
mount "${disk}2" /mnt
mount --mkdir -o umask=0077 "${disk}1" /mnt/boot

system=(base linux mkinitcpio openssh sudo zsh networkmanager upower virtualbox-guest-utils)
# Everything Seaside's package depends on.
seaside=(
    cairo foot glib2 grim libdrm libglvnd libinput libjpeg-turbo libpipewire libpng libwebp libxau
    libxcb libxkbcommon mesa pango pipewire pipewire-audio pipewire-pulse pixman polkit
    power-profiles-daemon rtkit slurp tomlplusplus ttf-dejavu wayland wireplumber wl-clipboard
    wlroots0.20 wofi xdg-desktop-portal xdg-desktop-portal-gtk xdg-desktop-portal-wlr
    xcb-util-cursor xdg-utils xorg-xwayland
)
# Test tools, and fonts for every script Minnow's text layer must handle.
testing=(
    python gtk3 xclip xorg-xeyes wayland-utils wlr-randr wtype gdb strace lsof htop less
    noto-fonts noto-fonts-cjk noto-fonts-emoji
)
systemctl start pacman-init.service
# shellcheck disable=SC2016
echo 'Server = https://geo.mirror.pkgbuild.com/$repo/os/$arch' >/etc/pacman.d/mirrorlist
sed -i 's/^#\?ParallelDownloads.*/ParallelDownloads = 8/' /etc/pacman.conf
pacstrap -K /mnt "${system[@]}" "${seaside[@]}" "${testing[@]}" >/root/pacstrap.log 2>&1 ||
    { tail -20 /root/pacstrap.log >&2; exit 1; }
genfstab -U /mnt >>/mnt/etc/fstab

arch-chroot /mnt bash -euo pipefail -s -- "$ssh_key" <<'CHROOT'
ln -sf /usr/share/zoneinfo/UTC /etc/localtime
echo 'en_US.UTF-8 UTF-8' >/etc/locale.gen
locale-gen >/dev/null
echo LANG=en_US.UTF-8 >/etc/locale.conf
echo KEYMAP=us >/etc/vconsole.conf
echo minnow-vm >/etc/hostname

bootctl --no-variables install >/dev/null
echo 'timeout 0' >/boot/loader/loader.conf
cat >/boot/loader/entries/arch.conf <<BOOT
title Arch
linux /vmlinuz-linux
initrd /initramfs-linux.img
options root=UUID=$(findmnt -no UUID /) rw console=ttyS0 console=tty0
BOOT

# The key is the only way in. No account has a password.
useradd -m -G wheel -s /usr/bin/zsh test
install -d -m 700 -o test -g test /home/test/.ssh
echo "$1" >/home/test/.ssh/authorized_keys
chown test:test /home/test/.ssh/authorized_keys
chmod 600 /home/test/.ssh/authorized_keys
echo 'test ALL=(ALL) NOPASSWD: ALL' >/etc/sudoers.d/test
chmod 440 /etc/sudoers.d/test
printf 'PasswordAuthentication no\nPermitRootLogin no\n' >/etc/ssh/sshd_config.d/10-test-vm.conf

# Seaside must start from a user logged in on the first console.
mkdir -p /etc/systemd/system/getty@tty1.service.d
cat >/etc/systemd/system/getty@tty1.service.d/autologin.conf <<'GETTY'
[Service]
ExecStart=
ExecStart=-/usr/bin/agetty --autologin test --noclear %I $TERM
GETTY
cat >/home/test/.zprofile <<'PROFILE'
if [[ $(tty) == /dev/tty1 && -e ~/.start-seaside ]]; then
    WLR_RENDERER=pixman seaside 2>~/seaside.log
fi
PROFILE
# Lets seasidectl and test apps reach the session from an SSH shell.
cat >/home/test/.zshenv <<'ENV'
[[ -z ${SSH_CONNECTION:-} ]] || export WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-wayland-0}
ENV
touch /home/test/.zshrc
chown test:test /home/test/.zprofile /home/test/.zshrc /home/test/.zshenv

systemctl enable -q NetworkManager sshd vboxservice fstrim.timer systemd-timesyncd
rm -f /var/cache/pacman/pkg/*
# Empty, so each VM makes its own at first start.
: >/etc/machine-id
CHROOT
umount -R /mnt
echo "guest installed"
