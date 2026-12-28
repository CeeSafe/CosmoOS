./configure --static --prefix="$PREFIX"
make -j4 libz.a
make install DESTDIR="$STAGE"
