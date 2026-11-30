capnp_dyn stays incomplete in the installed headers. The library allocates it and callers only hold a pointer, so its layout is not part of the ABI.
