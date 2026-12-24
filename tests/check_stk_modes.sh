#!/bin/zsh
# SPDX-License-Identifier: GPL-2.0-only
# Host tests of both modes on synthetic series. Offline, no camera, one process.
# usage: check_stk_modes.sh WORK_FOLDER [core folder] [modes folder], TESTS="full" for the full size
set -e
here=${0:A:h}; work=${1:?work folder}; core=${2:-$here/../payload/src}; src=${3:-$here/../payload/src}
nice -n 19 cc -std=gnu11 -O2 -Wall -Wextra -Werror ${=EXTRA} -I$core -I$src $here/test_stk_modes.c $src/pro_stk_pair.c \
  $src/pro_stk_focus.c $core/pro_stack_merge.c -lm -o $work/test_stk_modes
nice -n 19 $work/test_stk_modes ${=TESTS}
