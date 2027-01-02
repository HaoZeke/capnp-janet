# Pointer slot indexes outside 0..65535 are rejected, never truncated to
# a 16-bit slot number. The same holds for other integer arguments.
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

# A :text index of pwords or more names a word past the pointer section.
(each [dwords pwords idx] [[0 0 0] [0 1 1] [1 1 5] [2 2 2] [0 1 65535]]
  (def [ok v] (protect (capnp/build-message dwords pwords [[:text idx "x"]])))
  (assert (not ok)
          (string/format "build-message %d %d text %d: expected an error, got %q"
                         dwords pwords idx v))
  (assert (string/find "pointer index exceeds the struct section" v) (string v)))
(def texts
  (capnp/root (capnp/message-from-buffer
                (capnp/build-message 1 2 [[:text 1 "last"] [:text 0 "first"]]))))
(assert (= "first" (capnp/get-text texts 0)))
(assert (= "last" (capnp/get-text texts 1)))

# Integer arguments outside the range of the C parameter raise an error
# instead of wrapping or truncating.
(defn out-of-range [label thunk]
  (def [ok v] (protect (thunk)))
  (assert (not ok) (string/format "%s: expected an error, got %q" label v))
  (assert (string/find "out of range" v)
          (string/format "%s: unexpected error %q" label v)))

(each v [-1 65536 1.5 math/inf math/nan]
  (out-of-range (string/format "build-message u16 %q" v)
                |(capnp/build-message 1 0 [[:u16 0 v]])))
(each v [-1 4294967296 1.5 math/-inf]
  (out-of-range (string/format "build-message u32 %q" v)
                |(capnp/build-message 1 0 [[:u32 0 v]])))
(each off [0.5 2147483648 1e300 math/nan]
  (out-of-range (string/format "build-message offset %q" off)
                |(capnp/build-message 1 0 [[:u32 off 1]])))
(def built
  (capnp/root (capnp/message-from-buffer
                (capnp/build-message 1 0 [[:u32 0 4294967295] [:u16 4 65535]]))))
(assert (= 4294967295 (capnp/get-u32 built 0)) "u32 maximum")
(assert (= 65535 (capnp/get-u16 built 4)) "u16 maximum")

# Defaults of the 8- and 16-bit field getters are checked against the
# field width before the XOR.
(def fb (capnp/new-builder))
(def fbody (capnp/init-root fb 1 1))
(capnp/set-u16 fbody 0 0x1234)
(def flist (capnp/init-struct-list fbody 0 1 1 0))
(capnp/struct-list-set-u16 flist 0 0 0x1234)
(def froot (capnp/root (capnp/message-from-buffer (capnp/finish-builder fb))))
(def fsl (capnp/getp froot 0))
(each [name get list-get bad good want]
  [["u8" capnp/get-u8 capnp/list-get-field-u8 [256 -1 0.5 1e10 math/nan] 255 0xcb]
   ["i8" capnp/get-i8 capnp/list-get-field-i8 [128 -129 0.5] -128 -76]
   ["u16" capnp/get-u16 capnp/list-get-field-u16 [65536 -1 0.5] 65535 0xedcb]
   ["i16" capnp/get-i16 capnp/list-get-field-i16 [32768 -32769 0.5] -32768
    (- 0x1234 32768)]]
  (each d bad
    (out-of-range (string/format "get-%s default %q" name d) |(get froot 0 d))
    (out-of-range (string/format "list-get-field-%s default %q" name d)
                  |(list-get fsl 0 0 d)))
  (assert (= want (get froot 0 good)) (string "get-" name " default " good))
  (assert (= want (list-get fsl 0 0 good))
          (string "list-get-field-" name " default " good)))

(def conn (capnp/rpc-connect))
(each cap [-1 4294967296 0.5]
  (out-of-range (string/format "rpc-call cap %q" cap)
                |(capnp/rpc-call conn cap 1 0 0 0)))
(each m [-1 65536]
  (out-of-range (string/format "rpc-call method %q" m)
                |(capnp/rpc-call conn 0 1 m 0 0)))
(each w [-1 65536]
  (out-of-range (string/format "rpc-call dwords %q" w)
                |(capnp/rpc-call conn 0 1 0 w 0))
  (out-of-range (string/format "rpc-call pwords %q" w)
                |(capnp/rpc-call conn 0 1 0 0 w)))
(each q [-1 4294967296]
  (each [name f] [["rpc-answered?" capnp/rpc-answered?]
                  ["rpc-failed?" capnp/rpc-failed?]
                  ["rpc-answer" capnp/rpc-answer]
                  ["rpc-finish" capnp/rpc-finish]
                  ["rpc-answer-cap" capnp/rpc-answer-cap]]
    (out-of-range (string/format "%s %q" name q) |(f conn q))))
(def stream (capnp/rpc-stream 2))
(out-of-range "rpc-stream-send cap" |(capnp/rpc-stream-send conn stream -1 1 0 0 0))
(out-of-range "rpc-stream-send method" |(capnp/rpc-stream-send conn stream 0 1 65536 0 0))
(out-of-range "rpc-stream-send dwords" |(capnp/rpc-stream-send conn stream 0 1 0 -1 0))
(out-of-range "rpc-stream-send pwords" |(capnp/rpc-stream-send conn stream 0 1 0 0 65536))
(each port [-1 65536]
  (out-of-range (string/format "rpc-listen-tcp %d" port)
                |(capnp/rpc-listen-tcp "127.0.0.1" port))
  (out-of-range (string/format "rpc-dial-tcp %d" port)
                |(capnp/rpc-dial-tcp "127.0.0.1" port)))
(print "ok")
