The name make-image-dict is the :value table of the make-image-dict binding.
The name reads the current :value entry.
make-image keeps the table captured when make-image was defined.
That captured table starts as that :value entry.
Replacing the :value entry leaves make-image on that captured table.
make-image records a native capnp cfunction as a symbol only when 2 conditions hold.
That captured table maps the cfunction to a symbol.
The marshaled value contains that cfunction.
The image contains that mapped symbol.
janet -c panics and writes no image when 2 conditions hold.
The marshaled value contains that cfunction.
That captured table does not map that cfunction to a symbol.
A put on the make-image-dict binding leaves the :value table unchanged.
