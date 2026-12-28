#!/bin/sh
# Builds scu_dsp_test. Usage: build.sh <core build dir> <output binary>
B=${1:-/tmp/bcorepic}; OUT=${2:-/tmp/scu_dsp_test}; R=$(cd "$(dirname "$0")/../.." && pwd)
exec ${CXX:-g++} -std=gnu++20 -O2 -DYmir_ENABLE_DEVLOG=0 -DYmir_EXTRA_INLINING=0 -DYmir_DEV_ASSERTIONS=0 -DYmir_LOCAL_BUILD=1 \
  -DYmir_DEV_BUILD=1 -DYmir_core_STATIC_DEFINE -DFMT_HEADER_ONLY \
  -I$R/libs/ymir-core/include -I$R/libs/ymir-core/src -I$B/libs/ymir-core/include -I$R/vendor/fmt/include \
  $R/tools/scu-dsp-tests/scu_dsp_test.cpp $R/libs/ymir-core/src/ymir/hw/scu/scu_dsp.cpp -o "$OUT"
