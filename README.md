# Oracle VirtualBox

VirtualBox is a general-purpose full virtualization software for x86_64
hardware (with version 7.1 additionally for macOS/Arm), targeted at laptop,
desktop, server and embedded use.

It features a very user friendly graphical user interface and is available for
many popular operating systems (Linux, Windows, macOS and Solaris). Flexible
networking setup and interactive performance are the strong points.

Anyone with the need to run multiple operating systems simultaneously with some
basic knowledge about PCs and operating system installation can use it to
reduce effort with a large number of tasks including software testing.

## Getting started

VirtualBox is a complex product with multiple dependencies, some of them
specific to the operating system on which you want to run it.

The basics for building VirtualBox are described on the [build
instructions](https://www.virtualbox.org/wiki/Build_instructions) page.

## macOS build-readiness notes

Local inspection of this checkout shows that the source tree supports building a
macOS `VirtualBox.app`, including Apple-silicon targets, but this checkout is not
build-ready as-is.

What is present in the source:

- `darwin.amd64` and `darwin.arm64` build targets.
- Qt GUI bundle rules for `VirtualBox.app`, `VirtualBoxVM.app`, and helper bundles.
- Darwin installer targets for `VirtualBox.pkg`, `VirtualBox.mpkg`, and `VirtualBox.dmg`.
- A modern-Xcode macOS deployment target of macOS 11.0 / Big Sur.
- Apple-silicon virtualization through Hypervisor.framework in forced driverless mode.

Blockers observed during a local `configure.py` probe on macOS 27.2.1 / arm64 with
Xcode 27.3:

- The required `kBuild/` submodule is empty; no `kmk` is available.
- `configure.py` fails its Xcode/Command Line Tools path check even though Xcode is installed.
- NASM or YASM is missing; one of them is required.
- The Qt GUI probe failed with the installed Homebrew Qt 6.12.1, disabling `VBOX_WITH_QTGUI`.
- Python `packaging` is missing, disabling Python bindings.
- gSOAP sources are missing, disabling webservices.
- This checkout also lacks `tools/env.sh` and `tools/Makefile.kmk`, so the internal
  `tools/env.sh` / `kmk -C tools fetch` workflow is not available here.

Before building, provide/fix:

1. kBuild / `kmk` for `darwin.arm64`.
2. NASM or YASM.
3. A valid Xcode/CLT toolchain path for `configure.py`.
4. A working Qt 6 installation; the tree expects an Oracle-patched Qt 6.8 package,
   or corrected Homebrew Qt framework/libexec paths.
5. Required fetched macOS devtools, or disable optional features such as 3D/OpenGL.
6. Python `packaging` if Python bindings are wanted.

External-developer build flow after fixing dependencies:

```sh
python3 configure.py \
  --build-target=darwin \
  --build-arch=arm64 \
  --build-type=release \
  --with-macossdk-path="$(xcrun --show-sdk-path)" \
  --with-qt-path=/path/to/working/Qt6 \
  --disable-hardening

source env.sh
kmk
```

Expected build outputs are roughly:

```text
out/darwin.arm64/release/dist/VirtualBox.app
out/darwin.arm64/release/dist/VirtualBox-<version>-r<revision>.dmg
```

Important caveats:

- The probe detected an OSE build because the PUEL Extension Pack is absent.
- Apple-silicon builds target ARM guests by default; x86-on-ARM is not enabled in
  the default GUI configuration.
- Local development builds may use ad-hoc signing and disabled hardening, but a
  distributable app needs appropriate Apple signing, entitlements, provisioning,
  and notarization.
- macOS 27 / Xcode 27 / Qt 6.12 / Python 3.15 are newer than the verified
  toolchain assumptions in this checkout; a full build remains unverified.

For a proposed feature to run full x86 VMs on Apple-silicon hosts using QEMU, see
[doc/qemu-x86-on-arm-plan.md](doc/qemu-x86-on-arm-plan.md).

## Documentation

The [VirtualBox User
Guide](https://docs.oracle.com/en/virtualization/virtualbox/index.html)
contains all information relevant for users, including the product features and
their configuration.

For developers it is recommended to start with the [technical
documentation](https://www.virtualbox.org/wiki/Technical_documentation) which
contains links to a broad collection of pages related to development, covering
many aspects of the project and its features.

## Examples

Tutorials on how to install and use Oracle VirtualBox are available at
[Learn to Install Oracle VirtualBox and Run Virtual Machines](https://blogs.oracle.com/linux/post/learn-to-install-oracle-virtualbox-and-run-virtual-machines)
and [Use Oracle VirtualBox on Oracle Linux](https://docs.oracle.com/en/learn/ol-vbox/index.html).

## Help

Oracle customers with a support contract covering Oracle VirtualBox should
reach out to [Oracle Support](https://www.oracle.com/support/).

Everyone can use the [VirtualBox Forums](https://forums.virtualbox.org/)
for questions about the product or discussing its functionality. Open an [issue](https://github.com/VirtualBox/virtualbox/issues)
for bug reports or request for enhancements. Report a security vulnerability
according to the [Reporting Vulnerabilities Guide](https://www.oracle.com/corporate/security-practices/assurance/vulnerability/reporting.html).

## Contributing

This project welcomes contributions from the community. Before submitting a
pull request, please [review our contribution guide](./CONTRIBUTING.md)

## Security

Please consult the [security guide](./SECURITY.md) for our responsible security vulnerability disclosure process.

## License

The correct copyright notice format for both documentation and software is

    Copyright (C) [year-]year Oracle and/or its affiliates.

    This file is part of VirtualBox base platform packages, as
    available from https://www.virtualbox.org.

    This program is free software; you can redistribute it and/or
    modify it under the terms of the GNU General Public License
    as published by the Free Software Foundation, in version 3 of the
    License.

    This program is distributed in the hope that it will be useful, but
    WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
    General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program; if not, see <https://www.gnu.org/licenses>.

You must include the year the content was first released (on any platform) and
the most recent year in which it was revised:

    Copyright (C) 2025 Oracle and/or its affiliates.

Released under the GNU General Public License v3.0 as shown at
[COPYING](./COPYING) which contains clarifications regarding allowed licenses
for other code using parts of the project which are covered by multiple
licenses.

