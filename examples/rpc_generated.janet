# Reads the method table capnpc-janet writes for schema/adder.capnp.
# Run it from a directory that contains adder.janet, with capnp.so on
# JANET_PATH. Prints ordinal, parameter data words, parameter pointer
# words, and result data words for Adder.add.

(import adder)

(def add (adder/Adder-methods :add))
(when (not= (add :interface-id) (int/u64 "0xea01e10cbc414411"))
  (error "Adder interface id"))
(print (add :ordinal))
(print (add :params-dwords))
(print (add :params-pwords))
(print (add :results-dwords))
