# OpenSBI for the ET-SoC-1 Maxion cores

This branch contains the SP BL2 boot support, not the OpenSBI build files. See
[Booting the ET-SoC-1 Maxion cores](../../../doc/Maxion/MaxionBringup.md) for the
flash and host-staged boot paths. Use the `pr/maxion-opensbi` companion branch
for the generic-platform device tree, S-mode hello payload, and build script;
use `pr/maxion-linux` for the Linux device tree, image layout, and validation.
