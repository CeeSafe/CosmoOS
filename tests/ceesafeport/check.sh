#!/bin/sh
# check.sh DIR SEED.tar.gz SOURCES.tar - ceesafec as the `ceesafec` package installs it, on a system whose compiler is `cc`
# (docs/pkg/testing.md, "test-ports", step e; tests/boot/ports_test.py). It needs nothing but the system's own programs, so it
# runs on Linux too. SEED.tar.gz is the C the compiler makes of itself; SOURCES.tar has work.cee, sources of the kernel's, and
# `list`: a line for each, "DIGEST SOURCE FLAGS...", with the SHA-256 of the C that the build's own ceesafec makes of it. It
# works in DIR, which it makes and leaves. One line for each part, "NAME ok"; what went wrong otherwise, and status 1.
set -u
mkdir "$1" && cd "$1" || exit 1
seed=$2 sources=$3
ceesafec=ceesafec

fail() {
    echo "ceesafec: FAIL $*"
    exit 1
}

tar -xf "$sources" || fail "unpacking the sources"

# ---- a program: threads, sockets and a check at run time, linked both ways; and one that is refused ----
ran() { # ran PROGRAM: what work.cee prints, then it stops at the index
    "$1" > out 2> err
    [ $? -eq 134 ] || fail "$1's status: $(cat err)"
    [ "$(cat out)" = "threads 1000
sockets 48
past the end" ] || fail "$1 printed: $(cat out)"
    grep -q 'index out of bounds at work.cee' err || fail "$1's message: $(cat err)"
}
ceesafec build -o work work.cee > log 2>&1 || fail "building work.cee: $(tail -n 5 log)"
ran ./work
ceesafec build --cflag -static -o work-static work.cee > log 2>&1 || fail "building work.cee, static: $(tail -n 5 log)"
ran ./work-static
cat > wrong.cee <<'END'
fn main() {
    let line = String.create();
    let taken = move line;
    Console.writeLine(line.length);
}
END
ceesafec check wrong.cee > log 2>&1 && fail "a value used after its move was accepted"
grep -q 'error\[N' log || fail "its message: $(cat log)"
echo "program ok"

# ---- the kernel's sources: the same C as on the machine that built this system ----
same() { # same NAME: "$ceesafec" makes of each source what `list` says
    n=0
    while read -r digest source flags; do
        # shellcheck disable=SC2086 # flags is a list of words
        "$ceesafec" build $flags --emit c -o "$1-$n" "$source" > log 2>&1 || fail "$1: $source: $(tail -n 5 log)"
        [ "$(sha256sum < "$1-$n/main.c")" = "$digest  -" ] || fail "$1: the C of $source differs from the build's"
        n=$((n + 1))
    done < list
    echo "$1: $n sources, the same C"
}
same kernel
echo "kernel ok"

# ---- the compiler from its C, by the system's compiler; and that one again ----
mkdir seed && gunzip -c "$seed" | tar -xf - -C seed || fail "unpacking the seed"
(cd seed/ceesafec-*-seed && cc -std=c11 -I . ./*.c -o ../../ceesafec2 -lm -lpthread) > log 2>&1 ||
    fail "building ceesafec: $(tail -n 5 log)"
echo 'int main(void) { return 0; }' > one.c
cc -c -o /dev/full one.c 2> log && fail "cc said nothing of a disk with no room"
grep -q 'No space left' log || fail "cc, of a disk with no room: $(cat log)"
[ "$(./ceesafec2 --version)" = "$(ceesafec --version)" ] || fail "the version of the one built here"
ceesafec=./ceesafec2
same itself
./ceesafec2 build -o work2 work.cee > log 2>&1 || fail "building work.cee by the one built here: $(tail -n 5 log)"
ran ./work2
echo "itself ok"
