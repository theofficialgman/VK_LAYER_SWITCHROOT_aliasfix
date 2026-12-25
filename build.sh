#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Copyright (C) 2026 theofficialgman
#
# build.sh [include dir]: build the layer next to its manifest
cd "$(dirname "$0")"; ${CXX:-g++} -std=c++17 -O2 -Wall -Wno-unused-parameter -Wno-missing-field-initializers -fPIC -shared -fvisibility=hidden ${1:+-I$1} aliasfix.cpp -o libVkLayer_aliasfix.so -static-libstdc++ -static-libgcc -Wl,-Bsymbolic -Wl,-z,defs -Wl,--exclude-libs,ALL -pthread
