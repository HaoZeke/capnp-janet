make-image records a native capnp cfunction as a symbol only when the :value table of make-image-dict maps that cfunction to the symbol and the marshaled value contains that cfunction.
Without that entry, janet -c panics and writes no image.
A put on the make-image-dict binding does not record the cfunction.
