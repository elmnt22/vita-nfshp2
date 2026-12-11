#!/bin/sh
# Regenerates src/ecstasy/ecstasy_gxm.inc from ecstasy_gl.inc (run from native/hp2).
set -e
cp src/ecstasy/ecstasy_gl.inc src/ecstasy/ecstasy_gxm.inc
for n in 1 2 3 4 5; do python tools/gxmconv/conv$n.py src/ecstasy/ecstasy_gxm.inc; done
