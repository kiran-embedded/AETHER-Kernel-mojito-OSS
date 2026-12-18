# AETHER Kernel for Redmi Note 10 (`mojito` / `sunny`)

Official open-source Linux kernel tree for **AETHER Kernel** on Xiaomi Redmi Note 10 (`mojito` / `sunny`, Qualcomm Snapdragon 678 / `sm6150`).

## Features
- **Custom AETHER Subsystem (`kernel/aether/`):** Performance, thermal, display, audio, and battery management interfaces.
- **CPUFreq Reflex Governor (`kernel/sched/cpufreq_reflex.c`):** Responsive frequency scaling tuned for Snapdragon 678.
- **Memory & Storage:** MGLRU, ZRAM optimizations, and memory management tuning.
- **KernelSU-Next & SuSFS:** Integrated root and hiding support.
- **AnyKernel3 Packaging:** Ready-to-flash packaging configuration in `packaging/anykernel3/`.

## Building
1. Set up your ARM64 Clang/GCC toolchain.
2. Run the build script:
   ```bash
   ./build_aether.sh
   ```
   > **Note:** Official AETHER Control App handshake secrets are excluded from this public repository. Public builds use a placeholder key in `kernel/aether/aether_core.c` and compile cleanly out of the box.

## Credits
- **Base Kernel:** [ximi-mojito/android_kernel_xiaomi_mojito](https://github.com/ximi-mojito/android_kernel_xiaomi_mojito)
- **AETHER Kernel:** [Kiran_Embedded](https://github.com/kiran-embedded)
- **KernelSU-Next** & **SuSFS** contributors
- **Linux Kernel** & **Qualcomm CAF** maintainers

## License & Attribution
This kernel is licensed under the **GNU General Public License v2.0 (GPLv2)** (see [LICENSE](LICENSE)).

Under GPLv2, if you use, modify, or redistribute this code or compiled binaries:
- You **must** preserve all existing copyright notices, author attributions (`Kiran_Embedded` / AETHER Kernel), and license headers.
- You **must** clearly state any modifications made to the original source.
- You **must** distribute any derivative works or compiled kernels under the same **GPLv2** license with full source code available.
