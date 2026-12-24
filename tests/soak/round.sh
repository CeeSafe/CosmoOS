#!/bin/sh
# round.sh N URL: one round of `make test-soak` on the installed system (tests/boot/soak_test.py): files, programs,
# packages and the network, each checked, then what is left of memory and processes once it is quiet. Every failure
# is a line `SOAK: FAIL ...`; the last line is `SOAK: round N used=PAGES procs=COUNT failed=COUNT`.
N=$1
URL=$2
D=/root/soak
failed=0
bad() { echo "SOAK: FAIL round $N: $*"; failed=$((failed + 1)); }

files() {
    rm -rf $D/a $D/b
    mkdir -p $D/a/sub || { bad "mkdir"; return; }
    i=1
    while [ $i -le 40 ]; do
        head -c $((i * 3001)) /dev/urandom > $D/a/f$i || bad "write f$i"
        i=$((i + 1))
    done
    (cd $D/a && sha256sum f* > sums && mv f1 f2 f3 sub/ && mv sub/* . && ln -s f4 l4) || bad "the first tree"
    cp -r $D/a $D/b || bad "cp -r"
    sync
    # Written over in the middle, cut short and grown again: the copy still has what it had.
    dd if=/dev/zero of=$D/a/f40 bs=1000 seek=7 count=20 conv=notrunc 2> /dev/null || bad "dd"
    dd if=/dev/null of=$D/a/f39 bs=100 seek=1 2> /dev/null &&
        dd if=/dev/zero of=$D/a/f39 bs=1 seek=199999 count=1 conv=notrunc 2> /dev/null &&
        [ "$(tail -c +101 $D/a/f39 | tr -d '\0' | wc -c) $(wc -c < $D/a/f39)" = "0 200000" ] || bad "cut short and grown"
    (cd $D/b && sha256sum -c sums > /dev/null) || bad "the copy differs"
    cosmo-snap create soak-$N > /dev/null || bad "snapshot create"
    find $D/a -name 'f*[02468]' -exec rm {} + || bad "find -exec rm"
    [ "$(ls $D/a | grep -c '^f')" = 20 ] || bad "$(ls $D/a | grep -c '^f') files left of 20"
    (cd $D/b && tar -cf - .) | tar -tf - | wc -l | grep -qx 44 || bad "tar"
    cosmo-snap delete soak-$N > /dev/null || bad "snapshot delete"
    rm -rf $D/a $D/b || bad "rm -rf"
}

programs() {
    i=0
    while [ $i -lt 100 ]; do
        /bin/true || bad "true"
        i=$((i + 1))
    done
    [ "$(seq 1 5000 | sed 's/^/x/' | tr x y | sort -r | head -n 1)" = y999 ] || bad "a pipeline"
    sleep 600 & a=$!
    sleep 600 & b=$!
    (trap '' TERM; echo > $D/deaf; exec sleep 600) & c=$!
    until [ -e $D/deaf ]; do sleep 0.1; done
    kill $a; kill -9 $b; kill $c; kill -9 $c
    wait $a; [ $? = 143 ] || bad "SIGTERM"
    wait $b; [ $? = 137 ] || bad "SIGKILL"
    wait $c; [ $? = 137 ] || bad "SIGKILL past an ignored SIGTERM"
    # CosmoFS holds no fifo: it stands on /tmp.
    mkfifo /tmp/soak.fifo && { seq 1 20000 > /tmp/soak.fifo & sum=$(awk '{ s += $1 } END { print s }' /tmp/soak.fifo); wait $!; }
    [ "$sum" = 200010000 ] || bad "a fifo: $sum"
    rm -f /tmp/soak.fifo $D/deaf
}

packages() {
    [ $N != 1 ] || pkg update > $D/pkg.out 2>&1 || bad "pkg update: $(tail -n 1 $D/pkg.out)"
    pkg install demo-a > $D/pkg.out 2>&1 || bad "pkg install: $(tail -n 1 $D/pkg.out)"
    pkg list | grep -q '^demo-a' || bad "demo-a is not listed"
    pkg remove demo-a > $D/pkg.out 2>&1 || bad "pkg remove: $(tail -n 1 $D/pkg.out)"
}

network() {
    for i in 1 2 3 4; do
        (wget -q -O - "$URL/blob.bin" | sha256sum > $D/net$i) &
    done
    wait
    wget -q -O $D/want "$URL/blob.sha" || bad "wget"
    for i in 1 2 3 4; do
        cmp -s $D/net$i $D/want || bad "download $i differs"
    done
    ping -c 3 -i 0.2 10.0.2.2 > /dev/null || bad "ping"
    rm -f $D/net? $D/want
}

suite() {
    BBSUITE_BINARY=/bin/busybox sh $D/suite.sh > $D/suite.out 2>&1
    grep -qx "BBSUITE: done" $D/suite.out || bad "BusyBox's suite did not end"
    # The first round says which cases cannot pass here; each later one must say the same.
    grep '^FAIL: ' $D/suite.out | sort > $D/suite.new
    [ -f $D/suite.first ] || cp $D/suite.new $D/suite.first
    cmp -s $D/suite.new $D/suite.first || bad "BusyBox's suite: $(diff $D/suite.first $D/suite.new | grep '^[<>]' | head -n 3)"
    rm -f $D/suite.out $D/suite.new
}

value() { sysctl "$1" | sed 's/.* = //'; }

mkdir -p $D
files & network & wait
programs
packages
[ -f $D/suite.sh ] && suite
sync
# The harness ends its logins now (tests/boot/soak_test.py), and says so.
touch $D/quiet
while [ ! -e $D/go ]; do sleep 1; done
# Quiet, then the smallest of five looks: a buffer on its way out is not a leak.
least=999999999
for i in 1 2 3 4 5; do
    sleep 1
    used=$(($(value vm.pages_total) - $(value vm.pages_free) - $(value vm.cache_pages)))
    [ $used -lt $least ] && least=$used
done
echo "SOAK: round $N used=$least procs=$(value kernel.nprocs) failed=$failed"
