# Kernel for the Samsung Galaxy S3 Neo (s3ve3g)

Kernel source of the **One UI 1 (Android 9) port for the Galaxy S3 Neo** (GT-I9301I / GT-I9301Q, s3ve3gxx).

Based on LineageOS
[android_kernel_samsung_msm8226](https://github.com/LineageOS/android_kernel_samsung_msm8226)
`lineage-16.0` (commit `8861784d`, Linux 3.4.113), with the changes below as separate commits.

## Changes on top of LineageOS

| Area | Change |
|---|---|
| Boot | Seed the non-blocking random pool from the MSM hardware RNG; `getrandom(GRND_RANDOM)` does not block after init |
| Samsung userspace | Silent netlink sink for protocol 28 (Samsung EPM), stops a respawn loop in `vold` |
| Touch keys | Backlight only on key press (1.5 s), never with the display off, in offline charging or before Android has booted |
| Keys | In offline charging the home key also acts as the power key (phones with a broken power button) |
| Camera | Keep `cam_vio` during the sensor power sequence and restore the sensor id; rear flash LED and torch levels |
| Display | Splash handoff before IOMMU attach; screen modes and night mode through PCC; video mode bandwidth limit for 3 MDP pipes |
| Sensors | Default accelerometer calibration (MPU6500) |
| CPU | Emulation of ARMv8 AArch32 VFP instructions (VSEL, VMAXNM/VMINNM, VRINT\*, VCVT{A,N,P,M}) used by some One UI libraries |
| Power | `/sys/power/cpufreq_min_limit` for Samsung framework boosts |
| Charging | Restore the charger state after the ARB (chg-gone) workaround: the phone did not charge from a PC USB port |
| LED | Brighter default current for the charging/notification LED (AN30259A) |
| Root | [BakaSU](https://github.com/Baka-SU/BakaSU) (KernelSU) with manual hooks for Linux 3.4, in `drivers/kernelsu` |

SELinux is **enforcing**.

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

Output: `out/arch/arm/boot/zImage`. The GitHub Actions workflow builds both configurations.

## Credits

- LineageOS and the s3ve3g maintainers for the kernel and device support
- Baka-SU / ReSukiSU / KernelSU developers for root
- Samsung for the original kernel source

## License

GPL-2.0, see [COPYING](COPYING). BakaSU is licensed under GPL-2.0 (`drivers/kernelsu/LICENSE`).
