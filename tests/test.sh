#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Copyright (C) 2026 theofficialgman
#
# test.sh: build the layer and the tests first (make, make tests). Every row except "control" must be 0 wrong.
# The build in the folder above is tested, not the installed one: the loader prefers an installed layer of the same name, so it gets another name.
cd "$(dirname "$0")"; D=$(cd .. && pwd); W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; unset DISPLAY
[ -e $D/libVkLayer_aliasfix.so ] && [ -e alias4 ] || { echo "run make and make tests first"; exit 1; }
sed -e 's/SWITCHROOT_aliasfix"/SWITCHROOT_aliasfix_test"/' -e "s|\./libVk|$D/libVk|" -e 's/"DISABLE_ALIASFIX"/"DISABLE_ALIASFIX_TEST"/' $D/VkLayer_aliasfix.json >$W/test.json
export DISABLE_ALIASFIX=1 VK_LAYER_PATH=$W VK_INSTANCE_LAYERS=VK_LAYER_SWITCHROOT_aliasfix_test VK_TEGRA_DC_PRESENT_DISABLE=1 ALIASFIX_STATS=1 DEP=1 __GL_0xbc1a2e=0
bad=0
t(){ local n=$1 p=$2 r=$3 o; shift 3; o=$(env "$@" timeout 100 ./$p $r 2>&1 | awk '/^BAD/{n++} /^aliasfix/{s=$0} /^gap/{g=$5} /^TOTAL/{w=$NF} END{printf "wrong %s in %d pairs, gap %s us | %s",w==""?"?":w,n,g,s==""?"LAYER NOT LOADED":s}'); echo "$n: $o"
  [[ $o != *"NOT LOADED"* && ( $n = control* || $o = "wrong 0 "* ) ]] || bad=$((bad+1)); }
t "control, fill disabled" alias4 1 ALIASFIX_BUFFERS=0 ALIASFIX_DISABLE_FILL=1
t "images" alias4 4 ALIASFIX_BUFFERS=0
t "images, two command buffers" alias4 2 ALIASFIX_BUFFERS=0 TWOCB=1
t "images, attachment layouts" alias4 1 ALIASFIX_BUFFERS=0 LAY=1
t "images, driver wipe on" alias4 2 ALIASFIX_BUFFERS=0 __GL_0xbc1a2e=1
t "images with D32S8" alias4s 2 ALIASFIX_BUFFERS=0
t "same-format images" alias4 2 ALIASFIX_BUFFERS=0 TWIN=1
t "image then buffer" alias4 6 BUF=1
t "buffer then image" alias4 6 BUF=2
for i in 1 2 3 4 5 6; do t "images, fresh start $i" alias4 1 ALIASFIX_BUFFERS=0; done
o(){ local r; r=$("$@" 2>/dev/null | tail -1); echo "$*: $r"; [[ $r = *"0 wrong" || $r = "0 of "* || $r = "no "* ]] || bad=$((bad+1)); } # "no ...": the driver lacks the extension
o ./fdprops; o ./hostmem; o ./placed
for a in "" ded sub split "ded sub" imageless "imageless sub" dyn "dyn ded" "dyn sub" "dyn split"; do o ./resolve $a; done
echo "$bad rows with errors"; [ $bad = 0 ]
