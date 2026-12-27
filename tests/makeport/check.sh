#!/bin/sh
# GNU make as the `make` package installs it, on a system whose compiler is `cc` (ports/make/README.md):
#   check.sh DIR package ZLIB.tar.gz                   a project, and zlib (make test-ports, step m)
#   check.sh DIR itself MAKE.tar.xz                    GNU make, twice (make test-selfhost, stage make)
#   check.sh DIR busybox BUSYBOX.tar.bz2 CONFIG PATCH...   BusyBox, by the make that `itself` built (the same, stage busybox)
# It needs nothing but the system's own programs, so it runs on Linux too. It works in DIR, which it leaves.
# One line for each part, "NAME ok"; what went wrong otherwise, and status 1.
set -u
# BusyBox's tests, by the files that hold them: those that `make test-busybox` runs.
SUITE="cut sed grep tr sort uniq head tail expr seq basename dirname wc xargs tar"
mkdir -p "$1" && cd "$1" || exit 1
part=$2
shift 2
jobs=-j${JOBS:-4}

fail() {
    echo "make: FAIL $*"
    exit 1
}

case $part in
package)
zlib=$1

# ---- a project: parts side by side, then only what changed, and a failure that is one ----
mkdir p && cd p || exit 1
cat > Makefile <<'END'
OBJS = one.o two.o three.o
prog: $(OBJS)
	$(CC) -o $@ $(OBJS)
%.o: %.c all.h
	@echo compiling $<
	$(CC) -c -o $@ $<
bad:
	@false
.PHONY: bad
END
echo 'int one(void), two(void), three(void);' > all.h
for n in one two three; do
    cat > $n.c <<END
#include "all.h"
int $n(void) { return 14; }
END
done
echo 'int main(void) { return one() + two() + three(); }' >> three.c
make "$jobs" > log 2>&1 || fail "a project: $(tail -n 5 log)"
./prog
[ $? -eq 42 ] || fail "the program that it built"
[ "$(grep -c '^compiling' log)" -eq 3 ] || fail "three files, compiled once: $(cat log)"
make prog 2>&1 | grep -q "'prog' is up to date" || fail "a second time there is nothing to do"
sleep 1
touch two.c
[ "$(make | grep '^compiling')" = "compiling two.c" ] || fail "only what changed"
make bad > log 2>&1
[ $? -eq 2 ] || fail "a recipe that fails"
cd ..
echo "project ok"

# ---- zlib ----
gunzip -c "$zlib" | tar -xf - || fail "unpacking zlib"
cd zlib-* || fail "zlib's source"
./configure --static > ../log 2>&1 || fail "zlib's configure: $(tail -n 5 ../log)"
make "$jobs" test > ../log 2>&1 || fail "zlib: $(tail -n 5 ../log)"
grep -q 'zlib 64-bit test OK' ../log || fail "zlib's test: $(tail -n 5 ../log)"
ar t libz.a | grep -q '^inflate.o$' || fail "ar"
cd ..
echo "zlib ok"
;;
itself)
make=$1

# ---- itself, and by that one itself again ----
# The archive has no manual, and configure wants a makefile where that was (ports/make/README.md).
xz -dc "$make" | tar -xf - || fail "unpacking make"
cd make-* && mkdir doc && echo 'all clean:' > doc/Makefile.in || fail "make's source"
./configure --disable-nls --disable-load --without-guile --disable-dependency-tracking > ../log 2>&1 ||
    fail "make's configure: $(tail -n 5 ../log)"
make "$jobs" -C lib > ../log 2>&1 && make "$jobs" make >> ../log 2>&1 || fail "building make: $(tail -n 5 ../log)"
cp make ../make1
make clean > /dev/null || fail "make clean"
../make1 "$jobs" -C lib > ../log 2>&1 && ../make1 "$jobs" make >> ../log 2>&1 ||
    fail "building make with the one just built: $(tail -n 5 ../log)"
cmp make ../make1 || fail "the two builds differ"
./make --version | head -n 1
cd ..
echo "itself ok";;
busybox)
busybox=$1 config=$2
shift 2   # the patches are left

# ---- BusyBox, all that /bin has, and that one's shell and commands at work ----
mkdir busybox && bunzip2 -c "$busybox" | tar -xf - -C busybox || fail "unpacking BusyBox"
cd busybox/* || fail "BusyBox's source"
for change in "$@"; do
    patch -p1 < "$change" > ../../log 2>&1 || fail "patching BusyBox: $(cat ../../log)"
done
cp "$config" .config || fail "BusyBox's configuration"
# Its headers take attributes away from a compiler that does not say which gcc it is like.
KCONFIG_NOTIMESTAMP=1 ../../make1 "$jobs" CC="cc -D__GNUC__=3 -D__GNUC_MINOR__=2" HOSTCC=cc SKIP_STRIP=y > ../../log 2>&1 ||
    fail "BusyBox: $(tail -n 5 ../../log)"
# Its own tests, and the same with the BusyBox that the system has: they must say the same of both.
mkdir ../../theirs && cp -r testsuite .config ../../theirs/ && cp /bin/busybox ../../theirs/ || fail "a second copy"
for tree in "$PWD" "$PWD/../../theirs"; do
    (cd "$tree/testsuite" && ./runtest $SUITE 2>&1) | grep '^PASS\|^FAIL' > ../../suite.$(basename "$tree")
done
cd ../..
cmp suite.busybox-* suite.theirs || fail "BusyBox's tests: $(diff suite.theirs suite.busybox-*)"
[ "$(grep -c '^PASS' suite.theirs)" -gt 250 ] || fail "BusyBox's tests: too few: $(wc -l < suite.theirs)"
echo "busybox: $(grep -c '^PASS' suite.theirs) tests passed, by both"
echo "busybox ok";;
*) fail "no part $part";;
esac

# configure and makefiles run `cc -o /dev/null`.
[ -c /dev/null ] || fail "/dev/null is no device any more"
echo "devices ok"
