# Struct-list field calls against the two-call form.
# Usage: janet list_field.janet old|new
# old prints a transcript from (capnp/get-* (capnp/list-getp l i) ...) and
# (capnp/set-* (capnp/struct-list-at l i) ...). new prints the same
# transcript from capnp/list-get-field-* and capnp/struct-list-set-*.
# The runner diffs the two, and the old transcript of a base module.
(import capnp)

(def mode (get (dyn :args) 1))
(assert (index-of mode ["old" "new"]) "mode is old or new")
(def new? (= mode "new"))

(defn cf [name]
  (def v (get-in (curenv) [(symbol "capnp/" name) :value]))
  (assert v (string "missing capnp/" name))
  v)

(def kinds ["bool" "i8" "u8" "i16" "u16" "i32" "u32" "i64" "u64" "f32" "f64"])
(def getters (tabseq [k :in kinds] k (cf (string "get-" k))))
(def setters (tabseq [k :in kinds] k (cf (string "set-" k))))
(def field-getters
  (if new? (tabseq [k :in kinds] k (cf (string "list-get-field-" k))) @{}))
(def field-setters
  (if new? (tabseq [k :in kinds] k (cf (string "struct-list-set-" k))) @{}))

(def name-peg (peg/compile ~(* "capnp/" (some (+ :w "-")) ":")))
(def slot-peg (peg/compile ~(* "slot #" :d+)))

(defn norm [msg]
  (->> (string msg)
       (peg/replace-all name-peg "capnp/*:")
       (peg/replace-all slot-peg "slot #N")))

(def out @"")
(defn note [& parts]
  (buffer/push out (string/join (map string parts) " ") "\n"))

(defn outcome [f]
  (def [ok v] (protect (f)))
  (if ok
    (case (type v)
      :core/u64 (string "ok u64 " v)
      :core/s64 (string "ok s64 " v)
      :number (string/format "ok %q" v)
      :boolean (string/format "ok %q" v)
      "ok")
    (string "err " (norm v))))

(defn rd [kind l i off & dflt]
  (outcome
    (if new?
      (fn [] ((field-getters kind) l i off ;dflt))
      (fn [] ((getters kind) (capnp/list-getp l i) off ;dflt)))))

(defn wr [kind l i off v & dflt]
  (outcome
    (if new?
      (fn [] ((field-setters kind) l i off v ;dflt))
      (fn [] ((setters kind) (capnp/struct-list-at l i) off v ;dflt)))))

(defn hex [buf]
  (string/join (seq [b :in buf] (string/format "%02x" b))))

# CAPNP_JANET_BASE_MODULE may name a 0.3.4 module, whose get-f32 and
# get-f64 hand a NaN with a payload to Janet as a tagged value. No field
# read as a float below, raw or XOR its default, is a NaN with a payload.
# test/float_nan.janet covers those reads.
(def defaults
  {"bool" true "i8" -3 "u8" 200 "i16" -300 "u16" 60000 "i32" -70000
   "u32" 4000000000 "i64" (int/s64 "-9000000000000000000")
   "u64" (int/u64 "18000000000000000000") "f32" 0.5 "f64" 0.5})

(def read-offsets [0 1 2 3 4 6 7 8 12 15 16 17 23 24 63 64 100 -1 2147483647])
(def read-indexes [0 1 3 4 5 -1 100000])

(defn sweep-read [label l]
  (each kind kinds
    (each i read-indexes
      (each off read-offsets
        (note label kind i off (rd kind l i off))
        (note label kind i off "d" (rd kind l i off (defaults kind)))))))

(defn sweep-args [label l]
  (each kind ["u8" "u64" "bool" "f64"]
    (note label kind "idx-kw" (rd kind l :a 0))
    (note label kind "idx-float" (rd kind l 1.5 0))
    (note label kind "idx-big" (rd kind l 1e10 0))
    (note label kind "off-kw" (rd kind l 0 :a))
    (note label kind "off-float" (rd kind l 0 0.5))
    (note label kind "dflt-kw" (rd kind l 0 0 :a))))

# Root with a composite list, primitive lists, a pointer list of structs,
# and a null pointer.
(defn reader-frame [first-words]
  (def b (if first-words (capnp/new-builder first-words) (capnp/new-builder)))
  (def r (capnp/init-root b 1 12))
  (capnp/set-u64 r 0 0x1234)
  (def l (capnp/init-struct-list r 0 5 2 1))
  (for i 0 5
    (def e (capnp/struct-list-at l i))
    (capnp/set-u64 e 0 (+ 1 (* (int/u64 "0xf102030405060708") (+ i 1))))
    (capnp/set-f64 e 8 (- (* i 1.25) 3))
    (capnp/set-text e 0 (string "t" i)))
  (capnp/set-list-u8 r 1 @[1 2 3 255 128])
  (capnp/set-list-u16 r 2 @[1 65535 32768 7 9])
  (capnp/set-list-u32 r 3 @[1 4286578687 2147483648 7 9])
  (capnp/set-list-u64 r 4 @[1 (int/u64 "18442240474073792511") 3 4 5])
  (capnp/set-list-bool r 5 @[true false true true false true false false true])
  (capnp/set-list-void r 6 5)
  (capnp/set-list-text r 7 @["a" "bb" "" "dddd" "e"])
  (def pl (capnp/init-ptr-list r 8 5))
  (for i 0 5
    (def slot (capnp/struct-list-at pl i))
    (def s (capnp/init-struct slot 0 2 0))
    (capnp/set-u32 s 0 (+ 100 i))
    (capnp/set-bool s 33 (odd? i)))
  (capnp/set-list-f64 r 9 @[0.5 -1 1e300 -0 3])
  (capnp/init-struct r 11 1 0)
  (capnp/finish-builder b))

(def list-slots
  [["composite" 0] ["u8" 1] ["u16" 2] ["u32" 3] ["u64" 4] ["bit" 5]
   ["void" 6] ["text" 7] ["ptrs" 8] ["f64" 9]])

(defn read-message [label frame open]
  (def msg (open frame))
  (def r (capnp/root msg))
  (each [name slot] list-slots
    (sweep-read (string label "/" name) (capnp/getp r slot)))
  (sweep-args (string label "/args") (capnp/getp r 0))
  # Not a list: a struct, a null pointer, a struct field, a number, and a
  # builder list.
  (def b (capnp/new-builder))
  (def bl (capnp/init-struct-list (capnp/init-root b 0 1) 0 2 1 0))
  (each [name v] [["struct" r] ["null" (capnp/getp r 10)]
                  ["inner" (capnp/getp r 11)] ["number" 7]
                  ["builder-list" bl] ["nil" nil]]
    (each kind ["u8" "u64" "bool" "f32"]
      (note label "wrong" name kind (rd kind v 0 0))
      (note label "wrong" name kind 1 (rd kind v 1 8 (defaults kind))))))

(each [label first-words] [["one" nil] ["multi" 1]]
  (def frame (reader-frame first-words))
  (note label "frame" (hex frame))
  (read-message (string label "/copy") frame capnp/message-from-buffer)
  (read-message (string label "/view") (buffer frame) capnp/message-view-buffer))

# The primitive list getters, the same in both modes, for the base
# comparison of their index checks.
(let [r (capnp/root (capnp/message-view-buffer (buffer (reader-frame 1))))]
  (each [name slot] list-slots
    (def l (capnp/getp r slot))
    (each kind kinds
      (def get (cf (string "list-get-" kind)))
      (each i [0 1 4 5 -1 -0 1.5 4294967295 4294967296 :x nil]
        (note "prim" name kind i (outcome (fn [] (get l i))))
        (note "prim" name kind i "d"
              (outcome (fn [] (get l i (defaults kind)))))))))

# An aliased buffer that moves keeps reading. One that shrinks panics.
(each [label first-words] [["one" nil] ["multi" 1]]
  (def buf (buffer (reader-frame first-words)))
  (def l (capnp/getp (capnp/root (capnp/message-view-buffer buf)) 0))
  (note "stale" label "before" (rd "u64" l 2 0) (rd "f64" l 4 8))
  (buffer/push buf (string/repeat "x" 100000))
  (note "stale" label "moved" (rd "u64" l 2 0) (rd "f64" l 4 8 1.0))
  (buffer/popn buf 100000)
  (note "stale" label "restored" (rd "u64" l 2 0))
  (buffer/popn buf 8)
  (each kind kinds
    (note "stale" label "shrunk" kind (rd kind l 2 0) (rd kind l 9 0)))
  (buffer/clear buf)
  (note "stale" label "cleared" (rd "u64" l 0 0) (rd "bool" l -1 0)))

# Builder side.
(def values
  {"bool" [true false nil 1]
   "i8" [-128 127 128 -129 1.5 :x]
   "u8" [0 255 256 -1 1.5 :x]
   "i16" [-32768 32767 32768 -1 :x]
   "u16" [0 65535 65536 -1 :x]
   "i32" [-2147483648 2147483647 2147483648 :x]
   "u32" [0 4294967295 4294967296 -1 :x]
   "i64" [(int/s64 "-9223372036854775808") (int/s64 "9223372036854775807") -1 1.5 :x]
   "u64" [(int/u64 "18446744073709551615") 0 -1 1.5 :x]
   "f32" [1.5 -0 1e40 :x]
   "f64" [math/nan -1e300 math/inf :x]})

(def write-offsets [0 1 2 3 4 6 7 8 9 12 15 16 17 23 24 64 -1 4294967296])
(def write-indexes [0 2 3 4 -1 1.5 :x])

(defn sweep-write [label l]
  (each kind kinds
    (each i write-indexes
      (each off write-offsets
        (each v (values kind)
          (note label kind i off v (wr kind l i off v))
          (note label kind i off v "d"
                (wr kind l i off v (defaults kind))))))))

(each [label first-words] [["one" nil] ["multi" 1]]
  (def b (if first-words (capnp/new-builder first-words) (capnp/new-builder)))
  (def r (capnp/init-root b 0 3))
  (def l (capnp/init-struct-list r 0 4 2 1))
  (sweep-write (string label "/composite") l)
  (def pl (capnp/init-ptr-list r 1 3))
  (note label "ptr-list" (wr "u64" pl 0 0 1) (wr "bool" pl 2 0 true)
        (wr "u8" pl 3 0 1))
  (def zl (capnp/init-struct-list r 2 3 0 0))
  (note label "empty-struct" (wr "u8" zl 0 0 1) (wr "bool" zl 1 0 false))
  (each [name v] [["body" r] ["number" 3] ["nil" nil]
                  ["reader" (capnp/root (capnp/message-from-buffer
                                          (reader-frame nil)))]]
    (note label "wrong" name (wr "u64" v 0 0 1) (wr "bool" v 0 0 true)))
  (note label "bytes" (hex (capnp/finish-builder b))))

# A builder list from an RPC fill is valid only during the fill.
(def client (capnp/rpc-connect))
(def server (capnp/rpc-connect))
(capnp/rpc-serve server (fn [iface method params results] nil))
(def boot (capnp/rpc-bootstrap client))
(each frame (capnp/rpc-flush client) (capnp/rpc-handle server frame))
(each frame (capnp/rpc-flush server) (capnp/rpc-handle client frame))
(def cap-id (capnp/rpc-answer-cap client boot))
(var saved nil)
(defn fill [params]
  (def l (capnp/init-struct-list params 0 3 1 0))
  (set saved l)
  (note "scope" "live" (wr "u64" l 1 0 77) (wr "u32" l 3 0 1)
        (wr "bool" l 2 64 true)))
(capnp/rpc-call client cap-id (int/u64 "1") 0 0 1 fill)
(note "scope" "frames"
      (string/join (map hex (capnp/rpc-flush client)) ","))
(each kind kinds
  (note "scope" "dead" kind (wr kind saved 0 0 ((values kind) 0))
        (wr kind saved 9 0 ((values kind) 0))))

(prin out)
(flush)
