(import capnp)

(defn frame-sig [buf]
  # Little-endian first word. Number bitwise ops are 32 bits wide.
  (def n (length buf))
  (var s (int/u64 n))
  (when (>= n 8)
    (var w (int/u64 0))
    (for i 0 8
      (set w (bor w (blshift (int/u64 (buf i)) (* 8 i)))))
    (set s (bxor s w)))
  (when (> n 0)
    (set s (bxor s (int/u64 (buf (- n 1))))))
  s)

(defn push-u64-le [buf x]
  (var n x)
  (for i 0 8
    (buffer/push-byte buf (band n 0xff))
    (set n (brshift n 8))))

(defn scalar-frame []
  (def b (capnp/new-builder))
  (def root (capnp/init-root b 3 0))
  (capnp/set-u32 root 0 42)
  (capnp/set-u64 root 8 99)
  (capnp/set-f64 root 16 1.5)
  (capnp/set-bool root 32 true)
  (capnp/finish-builder b))

(assert (= (frame-sig (scalar-frame)) (int/u64 17179869207)) "scalar frame")

(def items @[1 4 7 10 13 16 19 22])
(defn list-frame [values]
  (def b (capnp/new-builder))
  (def root (capnp/init-root b 0 1))
  (capnp/set-list-u64 root 0 values)
  (capnp/finish-builder b))

(def raw @"")
(each x items (push-u64-le raw x))
(defn list-frame-bytes [buf]
  (def b (capnp/new-builder))
  (def root (capnp/init-root b 0 1))
  (capnp/list-bytes root 0 :u64 buf)
  (capnp/finish-builder b))
(def from-numbers (list-frame items))
(def from-buffer (list-frame-bytes raw))
(assert (= (string from-numbers) (string from-buffer)) "buffer list matches numbers")
(assert (= (frame-sig from-numbers) (int/u64 42949673048)) "8-element list frame")

(def lst (capnp/getp (capnp/root (capnp/message-view-buffer from-numbers)) 0))
(def copied (capnp/list-bytes lst))
(assert (= (string copied) (string raw)) "list-bytes")
(def reused (buffer/new (length raw)))
(capnp/list-bytes lst reused)
(assert (= (string reused) (string raw)) "list-bytes into a buffer")
(var loop-sum 0)
(for i 0 (capnp/list-len lst)
  (set loop-sum (+ loop-sum (capnp/list-get-u64 lst i))))
(assert (= loop-sum (+ ;items)) "element loop sum")

(defn blob-frame [s]
  (def b (capnp/new-builder))
  (def root (capnp/init-root b 0 2))
  (capnp/set-text root 0 s)
  (capnp/set-data root 1 s)
  (capnp/finish-builder b))

(def blob "hello")
(def msg (capnp/root (capnp/message-view-buffer (blob-frame blob))))
(def owned (capnp/get-text msg 0))
(def view (capnp/text-view msg 0))
(assert (= owned blob) "owned text")
(assert (= (length view) (length owned)) "text view length")
(assert (= (type owned) :string) "get-text still copies")
(assert (= (view 0) (owned 0)) "text view first")
(assert (= (view (- (length view) 1)) (owned (- (length owned) 1)))
        "text view last")
(def data-owned (capnp/get-data msg 1))
(def data-view (capnp/data-view msg 1))
(assert (= (type data-owned) :string) "get-data still copies")
(assert (= data-owned blob) "owned data")
(assert (= (length data-view) (length data-owned)) "data view length")
(assert (= (data-view 0) (data-owned 0)) "data view first")
(assert (= (data-view (- (length data-view) 1))
           (data-owned (- (length data-owned) 1)))
        "data view last")

(def empty-msg (capnp/root (capnp/message-view-buffer (blob-frame ""))))
(assert (= (length (capnp/text-view empty-msg 0)) 0) "empty text view")
(assert (= (capnp/get-text empty-msg 0) "") "empty owned text")
(assert (= (length (capnp/data-view empty-msg 1)) 0) "empty data view")

(defn panics? [f]
  (not (get (protect (f)) 0)))

(defn bool-numbers [values]
  (def b (capnp/new-builder))
  (def root (capnp/init-root b 0 1))
  (capnp/set-list-bool root 0 values)
  (capnp/finish-builder b))

(defn bool-bytes [buf &opt n]
  (def b (capnp/new-builder))
  (def root (capnp/init-root b 0 1))
  (if n
    (capnp/list-bytes root 0 :bool buf n)
    (capnp/list-bytes root 0 :bool buf))
  (capnp/finish-builder b))

(def three @[true false true])
(def from-bools (bool-numbers three))
(def blist (capnp/getp (capnp/root (capnp/message-view-buffer from-bools)) 0))
(assert (= 3 (capnp/list-len blist)) "3 bools")
(def braw (capnp/list-bytes blist))
(assert (= :buffer (type braw)) "list-bytes returns a buffer")
(assert (= 1 (length braw)) "3 bools are 1 byte")
(assert (= 5 (braw 0)) "bits 0 and 2")
(assert (panics? (fn [] (bool-bytes braw))) "bool write needs a count")
(def round (bool-bytes braw (capnp/list-len blist)))
(assert (= (string from-bools) (string round)) "bool round trip")
(def masked (bool-bytes @"\xff" 3))
(def mlist (capnp/getp (capnp/root (capnp/message-view-buffer masked)) 0))
(assert (= 3 (capnp/list-len mlist)) "masked length")
(assert (= 7 ((capnp/list-bytes mlist) 0)) "unused high bits cleared")
(assert (= (string masked) (string (bool-numbers @[true true true])))
        "masked bits match 3 numbers")
(def wide (buffer/new-filled 16 9))
(capnp/list-bytes blist wide)
(assert (= 1 (length wide)) "dest length becomes the payload")
(def odd (capnp/new-builder))
(def odd-root (capnp/init-root odd 0 1))
(assert (panics? (fn [] (capnp/list-bytes odd-root 0 :u16 @"\x01")))
        "odd u16 length")
(assert (= odd-root (capnp/list-bytes odd-root 0 :u8 @"ab"))
        "write returns the body")
