#!/bin/sh
# GNU make as the `make` package installs it, on a system whose compiler is `cc` (ports/make/README.md):
#   check.sh DIR package ZLIB.tar.gz                   a project, and zlib (make test-ports, step m)
#   check.sh DIR itself MAKE.tar.xz                    GNU make, twice (make test-selfhost, stage make)
# It needs nothing but the system's own programs, so it runs on Linux too. It works in DIR, which it leaves.
# One line for each part, "NAME ok"; what went wrong otherwise, and status 1.
set -u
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
*) fail "no part $part";;
esac

# configure and makefiles run `cc -o /dev/null`.
[ -c /dev/null ] || fail "/dev/null is no device any more"
echo "devices ok"
