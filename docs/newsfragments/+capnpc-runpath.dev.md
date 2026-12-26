The install page names the measured Meson packages.
Ubuntu's Meson 1.3.2 installs capnpc-janet with no rpath.
The PyPI package meson 1.12.1 removes the build $ORIGIN/ entry on install.
The conda-forge package meson-1.12.1-pyh5ded981_0 skips RPATH fixing when install_rpath is empty.
That package keeps the build entry.
$ORIGIN for bin/capnpc-janet is the bin directory, so LD_LIBRARY_PATH still has to name libdir.
