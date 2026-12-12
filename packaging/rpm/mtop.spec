# mtop RPM spec.
#
# Do not run rpmbuild directly: packaging/rpm/build-rpm.sh stages the
# already-built binary, man page, LICENSE and README in a throwaway _topdir
# and defines mtop_version and (for static binaries) mtop_static. The target
# architecture comes from `rpmbuild --target`, not from BuildArch: a spec
# BuildArch is checked against the build host and rejects cross builds.
#
# The package is cross-built with `rpmbuild --target aarch64` on x86_64, so
# nothing may run host-architecture tools over the payload: debuginfo, strip
# and the brp_* post-install scripts are disabled. A static binary has no ELF
# NEEDED entries; for it the script also defines mtop_static so automatic
# dependency generation is turned off and only rpmlib(...) Requires remain.
# A dynamic binary (BINARY=./mtop) keeps automatic dependency generation.
%global debug_package %{nil}
%define __strip /bin/true
%define __os_install_post %{nil}
%define _binary_payload w9.gzdio

Name:           mtop
Version:        %{mtop_version}
Release:        1
Summary:        Configurable Linux process monitor and bounded process guard
License:        Apache-2.0
URL:            https://github.com/choruzo/top_new
Source0:        mtop
Source1:        mtop.1
Source2:        LICENSE
Source3:        README.md
# No BuildArch: the package architecture comes from --target, which is also
# what allows building the aarch64 package on an x86_64 host.
%if %{defined mtop_static}
AutoReqProv:    no
%endif

%description
A small C11 terminal monitor reading procfs and sysfs directly, with
configurable panels, process detail, JSON/CSV output and resource rules.

%prep

%build

%install
install -Dm755 %{SOURCE0} %{buildroot}%{_bindir}/mtop
install -d %{buildroot}%{_mandir}/man1
gzip -n -9 -c %{SOURCE1} >%{buildroot}%{_mandir}/man1/mtop.1.gz
install -Dm644 %{SOURCE2} %{buildroot}%{_datadir}/licenses/mtop/LICENSE
install -Dm644 %{SOURCE3} %{buildroot}%{_docdir}/mtop/README.md

%files
%{_bindir}/mtop
%{_mandir}/man1/mtop.1.gz
%license %{_datadir}/licenses/mtop/LICENSE
%doc %{_docdir}/mtop/README.md
