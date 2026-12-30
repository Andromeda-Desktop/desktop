Name:           %{model_name}
Version:        %{model_ver}
Release:        %{model_rel}
Summary:        %{model_summary}
License:        %{model_license}
URL:            %{model_url}
BuildArch:      noarch
AutoReqProv:    no

%global debug_package %{nil}
%global __os_install_post %{nil}

%description
%{model_desc}

%install
rm -rf %{buildroot}
%{model_stage_script} %{model_stage} %{buildroot} %{model_presets} %{_builddir}

%files -f %{_builddir}/files-%{model_name}

%changelog
* Wed Dec 30 2026 Andromeda Desktop <dev@andromeda-desktop.org> - %{model_ver}-%{model_rel}
- Package model assets from PKGBUILD.
