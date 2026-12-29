Name: minnow
Version: %{minnow_version}
Release: 1%{?dist}
Summary: Desktop shell for Wayland, scripted in Lua
# Minnow, and the copies of Lua 5.5 and Yoga that it builds in.
License: MIT
URL: https://github.com/Zelmari/minnow
Source0: minnow-payload.tar

# Loaded while running, so rpm does not find them in the programs.
Requires: dejavu-sans-fonts
Requires: fontconfig
Requires: harfbuzz >= 13
Requires: librsvg2
Requires: pipewire-libs
Requires: systemd-libs
# minnow-lock checks passwords like a login, with /etc/pam.d/login.
Requires: util-linux
Requires: mesa-libEGL
Requires: mesa-libgbm
Suggests: bluez
Suggests: NetworkManager
Suggests: polkit
Suggests: upower

%global debug_package %{nil}

%description
Minnow is a desktop shell for Wayland that you script in Lua: bars,
taskbars, panels, menus, launchers, notifications and a lock screen.

%install
mkdir -p %{buildroot}
tar -xf %{SOURCE0} -C %{buildroot}

%files
%{_bindir}/minnow
%{_bindir}/minnowctl
%{_bindir}/minnow-lock
%{_libdir}/minnow
%{_libexecdir}/minnow
%{_datadir}/minnow
%{_datadir}/systemd/user/minnow.service
%license %{_licensedir}/minnow
%config(noreplace) %{_sysconfdir}/pam.d/minnow-lock
