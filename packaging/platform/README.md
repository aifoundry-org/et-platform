# ET Platform Debian package

`build.sh` creates a basic Debian binary package from an **already installed**
ET Platform tree. It does not compile the project or resolve Conan/CMake build
dependencies:

```sh
cmake --build build --parallel 4
packaging/platform/build.sh VERSION /opt/et dist
```

The resulting file is `dist/et-platform_VERSION_ARCH.deb`, where `ARCH` is the
native architecture reported by `dpkg --print-architecture`. The package
installs the supplied tree at `/opt/et`, matching the existing build
instructions and the path embedded by the top-level CMake project.

The packaging host needs Bash, `dpkg`/`dpkg-deb`, `dpkg-shlibdeps` (from
`dpkg-dev`), `file`, GNU `find`, and GNU `xargs`. The release workflow should
install these explicitly rather than relying on the base runner image.

## Dependencies and constraints

- The script scans native ELF executables and shared objects with
  `dpkg-shlibdeps` and writes the resulting system-library requirements to the
  package `Depends` field. Libraries found under `/opt/et/lib` and
  `/opt/et/lib64` are treated as bundled and are not emitted as external
  dependencies.
- RISC-V ELF files (firmware and cross-toolchain programs) are excluded from
  that scan on the Ubuntu amd64 CI runner. This avoids attempting to resolve
  target ELF dependencies as host package dependencies. Native tools loaded at
  runtime through plugins, `dlopen`, scripts, or data-driven paths may require
  additional manual runtime packages; the generated set covers ELF `DT_NEEDED`
  relationships only.
- The package is architecture-specific because `/opt/et` contains host
  executables and shared libraries. It also contains target firmware and a
  RISC-V cross-toolchain, so the package must be built on (and installed on) a
  compatible host architecture. A cross-architecture `--architecture` override
  is intentionally not supported by this simple builder.
- Build dependencies are the normal ET Platform dependencies listed in the
  repository's top-level `README.md` and `docker/Dockerfile` (CMake, compiler
  toolchain, Conan-provided libraries, and the documented development
  packages). They are needed **before** this packaging step.
- The package includes whatever is present in the source directory, including
  CMake metadata, headers, static libraries, firmware, and tests. It does not
  split development/runtime/firmware content and does not package the Linux
  kernel module or DKMS registration from `et-driver`.
- `/opt/et` is an absolute installation path. Installing this package does not
  support relocation, and installing it over a manually populated `/opt/et`
  can overwrite files with the same paths. Use a clean installation tree for
  reproducible releases.

The package is built without root. `cp -a` preserves symlinks, modes, and empty
directories; `dpkg-deb --root-owner-group` gives archive entries root ownership.
All staged timestamps are normalized to `SOURCE_DATE_EPOCH` (default `0`) and
stable gzip settings are used. Build twice from the same tree with the same
`SOURCE_DATE_EPOCH`, then compare the `.deb` files with `sha256sum` to check
reproducibility.

This is intentionally a minimal package builder, not a Debian source package
or complete distro integration. Maintainer scripts, systemd units, udev rules,
kernel-module loading, and any extra non-ELF runtime dependencies should be
added only once their deployment policy is defined.
