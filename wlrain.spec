%global debug_package %{nil}

Name:           wlrain-0.21
Version:        0.3.0
Release:        1%{?dist}
Summary:        wlroots 0.21 with the fork's visual effects

License:        MIT
URL:            https://github.com/cippp/dwl2-wlroots
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  meson
BuildRequires:  ninja-build
BuildRequires:  pkgconf-pkg-config
BuildRequires:  wayland-devel
BuildRequires:  wayland-protocols-devel
BuildRequires:  libdrm-devel
BuildRequires:  libxkbcommon-devel
BuildRequires:  pixman-devel
BuildRequires:  mesa-libEGL-devel
BuildRequires:  mesa-libGLES-devel
BuildRequires:  mesa-libgbm-devel
BuildRequires:  vulkan-loader-devel
BuildRequires:  vulkan-headers
BuildRequires:  glslang
BuildRequires:  systemd-devel
BuildRequires:  libseat-devel
BuildRequires:  libinput-devel
BuildRequires:  libdisplay-info-devel
BuildRequires:  hwdata-devel
BuildRequires:  libliftoff-devel
BuildRequires:  lcms2-devel
BuildRequires:  xorg-x11-server-Xwayland-devel
BuildRequires:  libxcb-devel
BuildRequires:  xcb-util-wm-devel
BuildRequires:  xcb-util-renderutil-devel
BuildRequires:  xcb-util-errors-devel

%description
A fork of wlroots 0.21 that adds blur, box shadows, rounded corners and
effect programs to the scene, without scenefx. The library is parallel
installable with upstream wlroots: it is called libwlrain-0.21.so.0 and
its pkg-config module is wlrain-0.21, so nothing can mistake it for the
distribution's wlroots.

%package devel
Summary:        Development files for wlrain-0.21
Requires:       %{name}%{?_isa} = %{version}-%{release}

%description devel
Headers and pkg-config module for building a compositor against wlrain-0.21.
The headers keep the wlr/ names and are installed under wlrain-0.21/.

%prep
%autosetup -n %{name}-%{version}

%build
%meson -Dtests=false -Dexamples=false
%meson_build

%install
%meson_install

%files
%license LICENSE
%doc README.md
%{_libdir}/libwlrain-0.21.so.0
%{_libdir}/libwlrain-0.21.so.0.3.0

%files devel
%{_libdir}/libwlrain-0.21.so
%{_includedir}/wlrain-0.21
%{_libdir}/pkgconfig/wlrain-0.21.pc

%changelog
* Tue Dec 01 2026 cippp <cippp@users.noreply.github.com> - 0.3.0-1
- First packaged release: wlrain-0.21 ABI, visual effects, XWayland and session support.
