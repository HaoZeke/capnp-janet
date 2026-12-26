The install page names the measured Meson packages.
Ubuntu's package meson 1.3.2-1ubuntu1 and the PyPI package meson 1.12.1 remove the build $ORIGIN/ entry on install.
With gcc 13.3.0, that install has no RPATH and no RUNPATH.
With conda-forge gcc 15.3.0, that install keeps RPATH as the pixi lib directory.
The conda-forge package meson-1.12.1-pyh5ded981_0 skips RPATH fixing when install_rpath is empty.
That package keeps the build entry.
$ORIGIN for bin/capnpc-janet is the bin directory, so LD_LIBRARY_PATH still has to name libdir.
