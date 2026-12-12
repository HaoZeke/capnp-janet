(import capnp)

(def msg (capnp/message-from-buffer
           (slurp "test/fixtures/addressbook_alice_bob.bin")))
(def people (capnp/getp (:root msg) 0))
(assert (= 2 (length people)) "address book length")
(assert (= "Alice" (:text (in people 0) 0)) "first name")
(assert (= 456 (:u32 (in people 1) 0)) "second id")
(assert (= nil (get people 99)) "past end")
(print (length people))
(print (:text (in people 0) 0))
(print (:u32 (in people 1) 0))
