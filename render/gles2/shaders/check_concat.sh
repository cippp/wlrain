#!/bin/sh -eu

# glslang on the concatenation of a fragment shader and its helper sources,
# which is what the renderer compiles (see link_fx_program). The helpers declare
# uniforms and functions the shader uses, so the shader alone is not a valid
# program: checking it alone would either fail or, worse, pass for the wrong
# reason.
#
# Usage: check_concat.sh <out> <glslang> <source>...

out=$1
glslang=$2
shift 2

cat "$@" > "$out"

# The output name is not one glslang classifies by suffix, so the stage is given
# explicitly: every shader checked this way is a fragment shader.
# glslang prints log messages to stdout, remap to stderr
exec "$glslang" -S frag "$out" >&2
