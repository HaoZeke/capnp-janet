The README and the install page require Janet 1.38 for janet --install.
Janet 1.38 is the first release with that flag.
Janet 1.38 through 1.41 put the last JANET_PATH entry in (dyn :syspath).
Janet 1.42 puts the first entry there, and every entry stays on the search path.
