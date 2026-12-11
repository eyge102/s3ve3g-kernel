#!/bin/bash
# Build the kernel for the Samsung Galaxy S3 Neo (s3ve3gxx).
# Usage: ./build_kernel.sh [s3neo_defconfig|s3neo_noroot_defconfig]
# Toolchain: AOSP arm-linux-androideabi-4.9 (prebuilts/gcc/linux-x86/arm/arm-linux-androideabi-4.9, android-9.0.0_r61)
set -e
DEFCONFIG=${1:-s3neo_defconfig}
export ARCH=arm
# absolute path: make runs inside the output directory (O=), relative paths would break
export CROSS_COMPILE=${CROSS_COMPILE:-$(realpath -m ../arm-linux-androideabi-4.9)/bin/arm-linux-androideabi-}
OUT=${OUT:-out}
mkdir -p $OUT

make O=$OUT HOSTCC="gcc -std=gnu11" $DEFCONFIG
make O=$OUT HOSTCC="gcc -std=gnu11" -j"$(nproc)" zImage
echo "zImage: $OUT/arch/arm/boot/zImage"
