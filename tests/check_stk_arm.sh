#!/bin/zsh
# SPDX-License-Identifier: GPL-2.0-only
# The same series as ARM code in Unicorn 2, one process. No firmware image, no camera.
# usage: check_stk_arm.sh WORK_FOLDER UNICORN_INCLUDE UNICORN_LIB [core folder] [modes folder]
set -e
here=${0:A:h}; work=${1:?}; inc=${2:?}; lib=${3:?}; core=${4:-$here/../payload/src}; src=${5:-$here/../payload/src}
bin=${$(rustc --print target-libdir):h}/bin
for f in $core/pro_stack_merge.c $src/pro_stk_pair.c $src/pro_stk_focus.c; do
  clang --target=armv7-none-eabi -mcpu=cortex-a7 -mfpu=vfpv4-d16 -mfloat-abi=softfp -marm -Os -ffreestanding -fno-builtin -fno-stack-protector \
    -ffunction-sections -fdata-sections -O2 -mno-unaligned-access -I$core -I$src -c $f -o $work/arm_${f:t:r}.o
done
$bin/rust-lld -flavor gnu -Ttext=0x10000 --section-start=.rodata=0x18000 -e pro_stk_merge -u pro_stk_pair -u pro_stk_focus \
  $work/arm_pro_stack_merge.o $work/arm_pro_stk_pair.o $work/arm_pro_stk_focus.o -o $work/arm_stk.elf
$bin/llvm-objcopy -O binary $work/arm_stk.elf $work/arm_stk.bin
at() { $bin/llvm-nm $work/arm_stk.elf | awk -v n=$1 '$3 == n { print "0x" $1 }' }
cc -std=gnu11 -O2 -Wall -Wextra -Wno-unused-function -I$core -I$src -I$inc $here/arm_stk_modes.c $src/pro_stk_pair.c $src/pro_stk_focus.c \
  $core/pro_stack_merge.c $lib -lm -o $work/arm_stk_modes
[[ -n $BUILD_ONLY ]] || nice -n 19 $work/arm_stk_modes $work/arm_stk.bin $(at pro_stk_merge) $(at pro_stk_pair) $(at pro_stk_focus)
