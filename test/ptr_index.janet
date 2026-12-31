# Pointer slot indexes outside 0..65535 are rejected, never truncated to
# a 16-bit slot number.
(import capnp)

(def b (capnp/new-builder))
(def body (capnp/init-root b 0 2))
(capnp/set-text body 0 "slot zero")
(capnp/set-data body 1 @"slot one")
(def root (capnp/root (capnp/message-from-buffer (capnp/finish-builder b))))

(defn rejects [label f idx]
  (def [ok v] (protect (f root idx)))
  (assert (not ok) (string/format "%s %d: expected an error, got %q" label idx v))
  (assert (string/find "pointer index out of range" v)
          (string/format "%s %d: unexpected error %q" label idx v)))

(each idx [65536 65537 -65536 -1 2147483647 -2147483648]
  (rejects "get-text" capnp/get-text idx)
  (rejects "getp" capnp/getp idx)
  (rejects "get-data" capnp/get-data idx)
  (rejects "text-view" capnp/text-view idx)
  (rejects "data-view" capnp/data-view idx))

(assert (= "slot zero" (capnp/get-text root 0)))
(assert (= "" (capnp/get-text root 2)) "slot past the section reads as default")
(assert (= "" (capnp/get-text root 65535)) "last slot reads as default")
(assert (= :null (capnp/kind (capnp/getp root 65535))))
(assert (= "slot one" (capnp/get-data root 1)))

(def [ok v] (protect (capnp/build-message 0 1 [[:text 65536 "x"]])))
(assert (not ok) "build-message text slot 65536")
(assert (string/find "pointer index out of range" v) (string v))
(print "ok")
