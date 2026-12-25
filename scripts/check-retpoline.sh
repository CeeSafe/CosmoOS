#!/bin/sh
# check-retpoline.sh - No indirect jump or call in the x86-64 kernel or a
# module goes through the predictor that user code trains
# (docs/kernel/security/speculation.md).
#
# -mretpoline says so to the compiler; this says it of the built images,
# where a hand-written assembly file or an inline asm block would show up,
# or a file built without the flag. The only indirect transfers left are
# returns.
#
# Usage: check-retpoline.sh <objdump> <image>...
set -eu
objdump=${1:?usage: check-retpoline.sh <objdump> <image>...}
shift
command -v "$objdump" >/dev/null 2>&1 || objdump=objdump
command -v "$objdump" >/dev/null 2>&1 || { echo "check-retpoline: no objdump; skipped"; exit 0; }
for image in "$@"; do
    "$objdump" -d --no-show-raw-insn "$image" | awk -v image="$(basename "$image")" '
        /^[0-9a-f]+ <.*>:$/ { fn = $2; next }
        { lines++ }
        /[ \t](jmp|call)q?[ \t]+\*/ { sub(/^[ \t]*/, ""); print "check-retpoline: " image ": " fn " " $0; bad++ }
        END {
            if (!lines) { print "check-retpoline: " image ": nothing disassembled"; exit 1 }
            if (bad) { print "check-retpoline: " image ": " bad " indirect branch(es) without a retpoline"; exit 1 }
        }
    '
done
echo "check-retpoline: no indirect jump or call in $# image(s)"
