#!/bin/sh
# /usr/lib/pkg/build - `pkg build` and `pkg keygen` (docs/pkg/design.md, "Built on the system"): a port built on this
# system from its recipe, as a user that is nobody else, into a package signed with this system's own key.
#
#   pkg keygen                       the key: /etc/pkg/build.key, and its public half where pkg looks for those it trusts
#   pkg build [--no-test] NAME|DIR   the port in /usr/share/ports/NAME, or in DIR
#
# What the recipe names is looked at before anything of it runs: a package that is missing and a source whose SHA-256
# is another's stop it. The port's own commands run as the user pkgbuild, without privileges, in a directory of their
# own; when they are done and none of that user's processes is left, the files that the package takes are copied out,
# read as that user too, into a directory that is root's, and packed from there by pkgpack.
set -u
umask 022
export LC_ALL=C PATH=/usr/bin:/bin:/usr/sbin:/sbin
unset CDPATH ENV IFS

ports=/usr/share/ports
key=/etc/pkg/build.key
pub=/etc/pkg/keys/build.pub
state=/var/lib/pkg
builder=pkgbuild
lock=/run/pkg-build.lock
locked=
uid=

die() {
    echo "pkg build: $*" >&2
    exit 1
}

# ---- the user that builds ----

# as COMMAND...: as the build user, with no privilege, an environment of its own and nothing to read from.
as() {
    priv -d all -u "$uid" -g "$gid" -- env -i LC_ALL=C TZ=UTC HOME="$work/home" TMPDIR="$work/tmp" \
        PATH=/usr/bin:/bin:/usr/sbin:/sbin "$@" < /dev/null
}

find_builder() {
    if ! uid=$(id -u $builder 2> /dev/null); then
        grep -q "^$builder:" /etc/group || addgroup -S $builder || die "no group $builder could be made"
        adduser -S -D -H -h / -s /bin/false -G $builder $builder || die "no user $builder could be made"
        uid=$(id -u $builder) || die "no user $builder"
    fi
    gid=$(id -g $builder)
    [ "$uid" -gt 0 ] && [ "$gid" -gt 0 ] || die "the user $builder is root"
}

# None of its processes is left when this is over: what they wrote stays as it is from then on. The list of processes
# must have this one in it: one that could not be read is not one with nothing of the build user's.
quiet() {
    tries=0
    while :; do
        left=$(awk -v uid="$uid" -v me=$$ '
            $1 == "Pid:" { pid = $2 }
            $1 == "Uid:" { seen = seen || pid == me; if ($2 == uid || $3 == uid || $4 == uid) n++ }
            END { print seen ? n + 0 : "unknown" }' /proc/[0-9]*/status 2> /dev/null)
        [ "$left" != 0 ] || return 0
        [ $tries -lt 100 ] || die "processes of the build do not end: $left"
        tries=$((tries + 1))
        priv -d all -u "$uid" -g "$gid" -- /bin/sh -c 'kill -KILL -1' < /dev/null > /dev/null 2>&1
        sleep 0.1
    done
}

finish() {
    status=$?
    trap - EXIT
    if [ -n "$locked" ]; then
        [ -z "$uid" ] || quiet
        rm -rf "$state/build"
        rmdir $lock
    fi
    exit $status
}

# ---- the recipe ----

# field KEY: the values of every line `KEY: VALUE`, one a line, without comments and the blanks at the ends.
field() {
    sed -n "s/#.*//; s/[[:space:]]*\$//; s/^[[:space:]]*$1[[:space:]]*:[[:space:]]*//p" "$recipe"
}

# one KEY: the value of a line that is there once.
one() {
    field "$1" > "$top/value"
    [ "$(wc -l < "$top/value")" -le 1 ] || die "$port: two lines '$1:'"
    cat "$top/value"
}

# older A B: whether version A comes before B: numbers between dots, and a revision behind a hyphen.
older() {
    awk -v a="$1" -v b="$2" 'BEGIN {
        split(a, x, "-"); split(b, y, "-")
        n = split(x[1], p, "."); m = split(y[1], q, ".")
        for (i = 1; i <= n || i <= m; i++)
            if (p[i] + 0 != q[i] + 0)
                exit !(p[i] + 0 < q[i] + 0)
        exit !(x[2] + 0 < y[2] + 0)
    }'
}

# met NAME [OP VERSION]: whether an installed package is that.
met() {
    have=$(pkg list | awk -v n="$1" '$1 == n { print $2 }')
    [ -n "$have" ] || return 1
    case ${2:-} in
    '') ;;
    '=') ! older "$have" "$3" && ! older "$3" "$have" ;;
    '>') older "$3" "$have" ;;
    '<') older "$have" "$3" ;;
    '>=') ! older "$have" "$3" ;;
    '<=') ! older "$3" "$have" ;;
    *) return 1 ;;
    esac
}

# A path in the recipe, of the port's directory or of the package: relative, and without a part "..".
inside() {
    case /$1/ in
    //* | */../* | */./* | *//*) die "$port: not a path: '$1'" ;;
    esac
}

# ---- keygen ----

keygen() {
    [ $# = 0 ] || die "usage: pkg keygen"
    mkdir -p /etc/pkg/keys
    /usr/lib/pkg/pkgpack keygen $key $pub || exit 1
    echo "pkg: $key signs what is built here; pkg takes packages by $pub"
}

# ---- build ----

build() {
    test=yes
    if [ "${1:-}" = --no-test ]; then
        test=
        shift
    fi
    [ $# = 1 ] || die "usage: pkg build [--no-test] NAME|DIR"
    port=$1
    dir=$1
    [ "${dir#*/}" != "$dir" ] || dir=$ports/$dir
    [ -f "$dir/port" ] || die "$port: no $dir/port"
    [ -f $key ] || die "no key to sign with: run 'pkg keygen' once"

    mkdir $lock 2> /dev/null || die "another build runs here ($lock)"
    locked=yes
    find_builder
    quiet
    top=$state/build
    rm -rf "$top"
    mkdir -p "$top/port" "$state/sources" "$state/built" || die "no directory to build in"
    # The port as it is now, whoever may change it meanwhile; and the build user's own directory.
    cp -r "$dir/." "$top/port/" || die "$port: not read"
    recipe=$top/port/port
    work=$top/work
    mkdir "$work" "$work/src" "$work/stage" "$work/home" "$work/tmp" "$top/root"
    chown "$uid:$gid" "$work" "$work/src" "$work/stage" "$work/home" "$work/tmp"

    bad=$(sed 's/#.*//' "$recipe" | awk -F: '
        /^[[:space:]]*$/ { next }
        { key = $1; gsub(/[[:space:]]/, "", key) }
        NF < 2 || key !~ /^(name|version|summary|prefix|depends|needs|provides|requires|source|patch|build|test|program|file|staged)$/ {
            print NR; exit }')
    [ -z "$bad" ] || die "$port: line $bad of its recipe is none that a recipe has"
    name=$(one name) version=$(one version) summary=$(one summary) prefix=$(one prefix)
    [ -n "$name" ] && [ -n "$version" ] && [ -n "$summary" ] || die "$port: no name, version or summary"
    case $name$version in
    *[!a-z0-9+._-]* | [!a-z0-9]*) die "$port: a name or a version that no package has" ;;
    esac
    # `under` is what the package's paths begin with: "usr/", or nothing where the prefix is the root.
    prefix=${prefix:-/usr}
    [ "${prefix#/}" != "$prefix" ] || die "$port: its prefix is not absolute"
    prefix=${prefix#/}
    [ -z "$prefix" ] || inside "$prefix"
    under=${prefix:+$prefix/}

    # What it needs: `depends` when it runs, `needs` when it is built.
    { field depends; field needs; } | sed 's/\([<>=]\{1,2\}\)/ \1 /' > "$top/needs"
    missing=
    while read -r need op want; do
        # shellcheck disable=SC2086 # no operator is no argument
        met "$need" $op $want || missing="$missing $need$op$want"
    done < "$top/needs"
    [ -z "$missing" ] || die "$name: not installed:$missing (pkg install them first)"

    # Its sources, each looked at before it is unpacked. One that was fetched before is kept under its SHA-256.
    field source > "$top/sources"
    while read -r url sum rest; do
        file=${url##*/}
        case $sum in
        *[!0-9a-f]*) sum= ;;
        esac
        [ ${#sum} = 64 ] && [ -n "$file" ] && [ -z "$rest" ] || die "$name: a source is 'URL SHA256'"
        kept=$state/sources/$sum
        if [ ! -f "$kept" ]; then
            echo "pkg build: $name: fetching $url"
            cosmo-fetch "$url" "$kept.part" || { rm -f "$kept.part"; die "$name: $url was not fetched"; }
            mv "$kept.part" "$kept"
        fi
        got=$(sha256sum < "$kept")
        if [ "${got%% *}" != "$sum" ]; then
            rm -f "$kept"
            die "$name: $file is not the one that the recipe names: its SHA-256 is ${got%% *}, not $sum"
        fi
        cp "$kept" "$top/port/$file" || die "$name: $file was not kept"
        case $file in
        *.tar | *.tar.* | *.tgz | *.txz) as tar -C "$work/src" -xf "$top/port/$file" || die "$name: $file does not unpack" ;;
        esac
    done < "$top/sources"

    # The commands run in the one directory that the archives had, if they had one, else beside what they had.
    here=$work/src
    set -- "$work"/src/*
    if [ $# = 1 ] && [ -d "$1" ] && [ ! -L "$1" ]; then
        here=$1
    fi
    field patch > "$top/patches"
    while read -r file; do
        inside "$file"
        echo "pkg build: $name: $file"
        as patch -d "$here" -p1 -i "$top/port/$file" || die "$name: $file does not fit"
    done < "$top/patches"

    script=$(one build) check=$(one test)
    [ -z "$script" ] || run "$script" build
    field program > "$top/programs"
    while read -r to files; do
        inside "$to"
        as mkdir -p "$work/stage/$under$(dirname "$to")"
        # shellcheck disable=SC2086 # the sources are a list of names
        (cd "$top/port" && as cc -O2 -o "$work/stage/$under$to" $files) || die "$name: $to was not built"
        echo "staged: $to 0755" >> "$recipe"
    done < "$top/programs"
    [ -z "$check" ] || [ -z "$test" ] || run "$check" test
    quiet

    # The package's files, with their modes, by their paths' order: the port's own, and those that the build installed.
    : > "$top/list"
    field file > "$top/files"
    while read -r to from mode rest; do
        inside "$to"
        inside "$from"
        [ -z "$rest" ] || die "$name: a file is 'PATH SOURCE [MODE]'"
        [ -f "$top/port/$from" ] || die "$name: it has no $from"
        mkdir -p "$top/root/$under$(dirname "$to")"
        cp "$top/port/$from" "$top/root/$under$to" || die "$name: $to was not copied"
        echo "$under$to ${mode:-0644}" >> "$top/list"
    done < "$top/files"
    field staged > "$top/staged"
    : > "$top/taken"
    while read -r path mode rest; do
        inside "${path%/}"
        [ -n "$mode" ] && [ -z "$rest" ] || die "$name: what is staged is 'PATH MODE'"
        case $path in
        */) as sh -c 'cd "$1" && find "$2" -type f' - "$work/stage" "$under${path%/}" > "$top/found" ||
            die "$name: the build made no $under$path" ;;
        *) echo "$under$path" > "$top/found" ;;
        esac
        cat "$top/found" >> "$top/taken"
        sed "s/\$/ $mode/" "$top/found" >> "$top/list"
    done < "$top/staged"
    if [ -s "$top/taken" ]; then
        chmod 644 "$top/taken"
        { as tar -C "$work/stage" -cf - -T "$top/taken" || : > "$top/untaken"; } | tar -C "$top/root" -oxf - &&
            [ ! -e "$top/untaken" ] || die "$name: not everything that the recipe names was built"
    fi
    {
        echo "name: $name"
        echo "version: $version"
        echo "summary: $summary"
        field depends | sed 's/^/depends: /'
        field provides | sed 's/^/provides: /'
        field requires | sed 's/^/requires: /'
        sort "$top/list" | sed 's/^/file: /'
    } > "$top/package"
    out=$state/built/$name-$version.cpk
    /usr/lib/pkg/pkgpack pack $key "$top/package" "$top/root" "$out" || exit 1
    echo "pkg build: $name $version: $out"
}

# run SCRIPT WHAT: one of the port's own scripts, in the sources' directory. STAGE is where it installs to.
run() {
    inside "$1"
    echo "pkg build: $name: $1"
    # shellcheck disable=SC2016 # the build user's shell expands these
    as PORT="$top/port" STAGE="$work/stage" PREFIX="/$prefix" CC=cc \
        sh -c 'cd "$1" && exec sh -e "$2"' - "$here" "$top/port/$1" || die "$name: its $2 failed"
}

trap finish EXIT
trap 'exit 1' HUP INT TERM
[ "$(id -u)" = 0 ] || die "only root builds packages: it starts the build as another user"
what=${1:-}
[ $# = 0 ] || shift
case $what in
build) build "$@" ;;
keygen) keygen "$@" ;;
*) die "usage: pkg build [--no-test] NAME|DIR | pkg keygen" ;;
esac
