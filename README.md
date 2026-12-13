# virtiogfx.card

VirtIO GPU 2D scanout for QEMU's `virtio-vga` and `virtio-gpu-pci` (PCI `1af4:1050`).

| Target | Status |
| --- | --- |
| AmigaOS 3.x | 32-bit Workbench verified in QEMU. Passed the p96cts solid-line test. |
| AmigaOS 4.1 FE Classic | Native PPC driver verified with 32-bit Workbench at 640×480 and 1280×800 on a single `virtio-vga`. |

Both drivers use the first enabled output at its EDID timing, 32-bit direct colour and Picasso96 software drawing.
The PPC driver also offers 8-bit indexed colour when it can allocate a separate 32-bit conversion buffer.
Set `BOARDTYPE=virtiogfx` on the Picasso96 monitor and install the matching `pcie.library` 2.0 or later.

- **68k** — Install in `LIBS:Picasso96/`. [P96Modes](https://github.com/AmigaPorts/P96Modes) can read `ENV:P96-VirtIO-<unit>.edid`.
- **PPC** — Install in `SYS:Kickstart/` and add `MODULE Kickstart/virtiogfx.card` to the active Kicklayout.

## Build

In `amigadev/crosstools:m68k-amigaos`

```sh
cmake -S . -B build -DM68K_CPU=custom -DM68K_FPU=custom -DM68K_CRT=custom -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

In `amigadev/crosstools:ppc-amigaos`, set `SDK` to the directory containing the OS4 source checkouts.
The current CPM pins support the core archive only.

```sh
cmake -S . -B build-ppc -DPPC_CRT=custom -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=/opt/ppc-amigaos/lib/ppc-amigaos.cmake \
    -DVIRTIOGPU_OS4_CARD=ON -DCPM_pcie.library_SOURCE="$SDK/pcie.library" \
    -DCPM_interrupt.library_SOURCE="$SDK/interrupt.library" \
    -DCPM_devicetree.resource_SOURCE="$SDK/devicetree.resource"
cmake --build build-ppc --target virtiogfx.card
```

## Sources

[MPL-2.0](LICENSE). Based on the [Virtio specification](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html).
MPL-2.0 adaptations include the [project template](https://github.com/AmigaPorts/p96-card-template/tree/df828223a0dd557d1c8d5af8dc1cbd9c8cd97aec),
[PCI and queue setup](https://github.com/AmigaPorts/virtionet.device/tree/7a72d7c8f1f735d7a1b8d856deaed5d4e36d6fe2/src),
[Picasso96 and EDID registration](https://github.com/AmigaPorts/intelgfx.card/tree/64f6a52521666467245ef01a453bdd2ecc006fbd/src)
and the [scanout task](https://github.com/AmigaPorts/x86ume-tools/blob/0ffe6937dc1fd6cba588752d14513f13ab238d31/vesa-graphics.card/src/scanout.c).
