# Kernel for the Samsung Galaxy S3 Neo (s3ve3g) - One UI 3.1

Kernel source of the **One UI 3.1 (Android 11) port for the Galaxy S3 Neo** (GT-I9301I / GT-I9301Q, s3ve3gxx).

| Branch | ROM |
|---|---|
| [`main`](https://github.com/eyge102/s3ve3g-kernel/tree/main) | One UI 1 (Android 9) |
| **`oneui3`** (this branch) | One UI 3.1 (Android 11) |

Based on LineageOS
[android_kernel_samsung_msm8226](https://github.com/LineageOS/android_kernel_samsung_msm8226)
`lineage-16.0` (commit `8861784d`, Linux 3.4.113),

## Build

Toolchain: AOSP `arm-linux-androideabi-4.9`
(`platform/prebuilts/gcc/linux-x86/arm/arm-linux-androideabi-4.9`, tag `android-9.0.0_r61`).

```bash
git clone --depth 1 -b android-9.0.0_r61 \
  https://android.googlesource.com/platform/prebuilts/gcc/linux-x86/arm/arm-linux-androideabi-4.9 \
  ../arm-linux-androideabi-4.9
./build_kernel.sh                         # with root (BakaSU)
./build_kernel.sh s3neo_noroot_defconfig  # without root
```

Output: `out/arch/arm/boot/zImage`. The GitHub Actions workflow runs by itself only for `main`;
for this branch start it manually (Actions > Run workflow).

## Credits

- LineageOS and the s3ve3g maintainers for the kernel and device support
- Baka-SU / ReSukiSU / KernelSU developers for root
- Samsung for the original kernel source
- The Linux kernel developers for the backported changes

## License

GPL-2.0, see [COPYING](COPYING). BakaSU is licensed under GPL-2.0 (`drivers/kernelsu/LICENSE`).
