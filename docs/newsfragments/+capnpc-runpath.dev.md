The install page says Ubuntu's Meson 1.3.2 installs capnpc-janet with no rpath.
Meson 1.12.1 keeps $ORIGIN on that program.
$ORIGIN is the bin directory, so LD_LIBRARY_PATH still has to name libdir.
