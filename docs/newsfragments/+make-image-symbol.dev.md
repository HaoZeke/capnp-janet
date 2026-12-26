The name make-image-dict is the :value table of that binding.
That table is the one captured when make-image was defined.
Replacing the :value entry leaves make-image on that captured table.
make-image records a native capnp cfunction as a symbol only when 2 conditions hold.
That captured table maps the cfunction to a symbol.
The image contains that mapped symbol.
Without that map, janet -c panics and writes no image.
The marshaled value contains that cfunction.
A put on the make-image-dict binding leaves the :value table unchanged.
