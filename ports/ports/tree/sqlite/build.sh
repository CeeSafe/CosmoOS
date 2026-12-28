# SQLite's makefile makes one source of all, with a small Tcl that it brings and builds with cc.
./configure --disable-readline --disable-tcl
make sqlite3.c shell.c
options="-DSQLITE_THREADSAFE=1 -DSQLITE_DQS=0 -DSQLITE_ENABLE_FTS4 -DSQLITE_ENABLE_FTS5 -DSQLITE_ENABLE_RTREE
    -DSQLITE_ENABLE_GEOPOLY -DSQLITE_ENABLE_MATH_FUNCTIONS -DSQLITE_ENABLE_EXPLAIN_COMMENTS -DSQLITE_ENABLE_DBPAGE_VTAB
    -DSQLITE_ENABLE_DBSTAT_VTAB -DSQLITE_ENABLE_STMTVTAB -DSQLITE_ENABLE_BYTECODE_VTAB -DSQLITE_OMIT_LOAD_EXTENSION
    -DHAVE_USLEEP=1 -DHAVE_FDATASYNC=1"
mkdir -p "$STAGE$PREFIX/bin"
# shellcheck disable=SC2086 # a list of options
cc -O2 $options -I. shell.c sqlite3.c -o "$STAGE$PREFIX/bin/sqlite3" -lpthread -lm
