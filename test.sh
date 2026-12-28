#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Copyright (C) 2026 theofficialgman
#
# test.sh: run on the Switch. alias4.c with the layer: every row except "control" must be 0 wrong. Driver wipe off unless noted.
cd ~/r35/vkdiscard; sed '/^for m in/,$d' workarounds.sh > /tmp/wa.sh; . /tmp/wa.sh >/dev/null # not in a pipe: it pins clocks and exports the wipe setting
echo "wipe option ${__GL_0xbc1a2e:?}, DEP ${DEP:?}, GPU min $(cat /sys/class/devfreq/57000000.gpu/min_freq 2>/dev/null)"
sed 's/{"X8D24",125,1,4}/{"D32S8",130,1,4}/g' alias4.c > alias4s.c; gcc -O2 -w -I$HOME/r35/inc alias4s.c -o alias4s -l:libvulkan.so.1 -lm || exit 1
i=/etc/vulkan/implicit_layer.d/libVkLayer_aliasfix.so; [ ! -e $i ] || cmp -s $i ~/r35/aliasfix/libVkLayer_aliasfix.so || echo "WARNING: the loader uses the installed layer, which is a different build"
export VK_LAYER_PATH=$HOME/r35/aliasfix VK_INSTANCE_LAYERS=VK_LAYER_SWITCHROOT_aliasfix ALIASFIX_STATS=1
t(){ local n=$1 p=$2 r=$3; shift 3; echo "$n: $(env "$@" timeout 100 ./$p $r 2>&1 | awk '/^BAD/{n++} /^aliasfix/{s=$0} /^gap/{g=$5} /^TOTAL/{w=$NF} END{printf "wrong %s in %d pairs, gap %s us | %s",w,n,g,s}')"; }
t "control, fill disabled" alias4 1 ALIASFIX_BUFFERS=0 ALIASFIX_DISABLE_FILL=1
t "images" alias4 4 ALIASFIX_BUFFERS=0
t "images, two command buffers" alias4 2 ALIASFIX_BUFFERS=0 TWOCB=1
t "images, attachment layouts" alias4 1 ALIASFIX_BUFFERS=0 LAY=1
W0=$__GL_0xbc1a2e; export __GL_0xbc1a2e=1; t "images, driver wipe on" alias4 2 ALIASFIX_BUFFERS=0; export __GL_0xbc1a2e=$W0
t "images with D32S8" alias4s 2 ALIASFIX_BUFFERS=0
t "same-format images" alias4 2 ALIASFIX_BUFFERS=0 TWIN=1
t "image then buffer" alias4 6 BUF=1
t "buffer then image" alias4 6 BUF=2
for i in 1 2 3 4 5 6; do t "images, fresh start $i" alias4 1 ALIASFIX_BUFFERS=0; done
