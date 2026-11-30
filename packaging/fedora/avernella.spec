# SPDX-License-Identifier: GPL-3.0-or-later
%global debug_package %{nil}
%global _build_id_links none

Name:           avernella
Version:        0.1
Release:        %{?snapshot:0.%{snapshot}.}1%{?dist}
Summary:        Unofficial native Linux desktop client compatible with LINE
License:        GPL-3.0-or-later AND MIT AND BSD-3-Clause AND OFL-1.1
URL:            https://github.com/novesce/avernella
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  make
BuildRequires:  desktop-file-utils
# The tray test runs a private session bus; the history test lays out text.
BuildRequires:  dbus-daemon
BuildRequires:  dejavu-sans-fonts
BuildRequires:  ffmpeg-free
BuildRequires:  ffmpeg-free-devel
BuildRequires:  glslang
BuildRequires:  spirv-tools
BuildRequires:  vulkan-volk-devel
BuildRequires:  wayland-devel
BuildRequires:  pkgconfig(sdl2)
BuildRequires:  pkgconfig(pangocairo)
BuildRequires:  pkgconfig(glib-2.0)
BuildRequires:  pkgconfig(gio-2.0)
BuildRequires:  pkgconfig(gio-unix-2.0)
BuildRequires:  pkgconfig(libqrencode)
BuildRequires:  pkgconfig(json-c)
BuildRequires:  pkgconfig(libcurl)
BuildRequires:  pkgconfig(libcrypto)
BuildRequires:  pkgconfig(libturbojpeg)
BuildRequires:  pkgconfig(libpng)
BuildRequires:  pkgconfig(libwebp)
BuildRequires:  pkgconfig(opus)
BuildRequires:  pkgconfig(libsrtp2)
BuildRequires:  pkgconfig(wayland-client)
BuildRequires:  pkgconfig(wayland-protocols)
BuildRequires:  pkgconfig(zlib)
BuildRequires:  pkgconfig(vpx)
BuildRequires:  pkgconfig(libpipewire-0.3)
BuildRequires:  pkgconfig(rnnoise)
BuildRequires:  pkgconfig(libseccomp)
BuildRequires:  pkgconfig(libsecret-1)
BuildRequires:  pkgconfig(liburing)
BuildRequires:  pkgconfig(mpv)
BuildRequires:  pkgconfig(webkitgtk-6.0)
BuildRequires:  pkgconfig(zbar)

# libmpv is opened at runtime, so the ELF dependency generator cannot see it.
Requires:       mpv-libs
# FFmpeg makes the poster frame of a video message; without it, videos are
# sent as files. FFplay plays clips where libmpv cannot.
Recommends:     ffmpeg-free
Recommends:     vulkan-loader
Recommends:     xdg-desktop-portal

%description
Avernella is an independent native Linux desktop client for LINE personal
accounts. It supports chats, attachments, voice and video calls, and LIFF apps.

Avernella is unofficial and not affiliated with LY Corporation. It comes with
ABSOLUTELY NO WARRANTY. LINE may restrict accounts that use unofficial
clients; for an account you cannot afford to lose, use an official LINE app.

%prep
%autosetup

%build
%make_build MEDIA_PLAYER=1 LIFF_WPE=0 LIFF_GTK=1 CALL_HWCODECS=1

%install
%make_install PREFIX=%{_prefix}
: > renderer.files
if [ -e %{buildroot}%{_prefix}/lib/avernella/avernella-vulkan.so ]; then
    echo '%{_prefix}/lib/avernella/avernella-vulkan.so' >> renderer.files
fi

%check
# Offline tests that need neither a GPU, a camera nor a desktop session.
tests="media media-player video-poster ui-read ui-tray ui-lang \
    ui-history-text event-ring"
%make_build MEDIA_PLAYER=1 LIFF_WPE=0 LIFF_GTK=1 CALL_HWCODECS=1 \
    $(printf 'build/test-%s ' $tests)
for test in $tests; do
    ./build/test-"$test"
done
desktop-file-validate %{buildroot}%{_datadir}/applications/avernella.desktop

%files -f renderer.files
%license LICENSE analysis/*-LICENSE
%{_bindir}/avernella
%dir %{_prefix}/lib/avernella
%{_prefix}/lib/avernella/avernella-liff-gtk
%{_datadir}/applications/avernella.desktop
%{_datadir}/icons/hicolor/256x256/apps/avernella.png
%{_datadir}/icons/hicolor/64x64/apps/avernella.png
%dir %{_datadir}/avernella
%dir %{_datadir}/avernella/fonts
%{_datadir}/avernella/fonts/GoogleSans.ttf
%license %{_datadir}/avernella/fonts/OFL.txt
