# ET-SOC1 Ubuntu/Debian driver package

`build.sh` creates an `et-soc1-dkms` binary package for Ubuntu 24.04
(and compatible Debian-based systems). It packages the complete
`et-driver/` source tree under `/usr/src/et-soc1-<version>` in the standard
DKMS layout and installs the udev rule as a package-owned file.

## Build

From the repository root:

```sh
packaging/driver/build.sh 0.20.0 dist
```

The first argument is the driver version and the second is the output
directory. The resulting Debian package version is exactly the supplied
version. The option-based interface is also accepted:

```sh
packaging/driver/build-deb.sh \
  --version 0.20.0 \
  --output-dir dist
```

The script requires `dpkg`, `dpkg-deb`, and `tar`; it does not require a
running kernel build or DKMS on the packaging host.

## Install

```sh
sudo apt install ./dist/et-soc1-dkms_<version>_all.deb
```

The package depends on `dkms` and `udev`. Its maintainer script registers the
module and asks DKMS to build it for installed kernels. Matching
`linux-headers-$(uname -r)` (or headers for another target kernel) must be
installed for that build to succeed. If headers are not available yet,
install them and run:

```sh
sudo dkms autoinstall -m et-soc1 -v <version>
```

The package owns `/lib/udev/rules.d/50-et.rules`, which gives the ET device
nodes the permissions expected by the existing driver deployment (`MODE="0666"`,
readable and writable by all local users). Review that policy for multi-user
systems. Removing the package removes its DKMS registrations and reloads udev
rules.

## Packaging notes

The repository's source `et-driver/dkms.conf` is intentionally not reused:
it contains a fixed version and a DKMS post-install hook that assumes a
particular working directory. The packaging script omits that hook, generates
version-aware DKMS metadata, and uses `KDIR=/lib/modules/${kernelver}/build`,
so DKMS can build for kernels other than the packaging host's running kernel.
