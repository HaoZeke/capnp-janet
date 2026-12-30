# Every path that reads a float from message data into Janet returns
# Janet's canonical NaN for any NaN payload, so Janet's NaN boxing never
# reads the payload as a tagged value. Wire bytes stay unchanged.
(import capnp)

(defn f64->bits [v]
  (def b (capnp/new-builder))
  (def r (capnp/init-root b 1 0))
  (capnp/set-f64 r 0 v)
  (def m (capnp/message-from-buffer (capnp/finish-builder b)))
  (int/u64 (capnp/get-u64 (capnp/root m) 0)))

(def canon-nan-bits (f64->bits math/nan))

(defn check-nan [label v]
  (assert (= :number (type v)) (string label ": expected :number, got " (type v)))
  (assert (nan? v) (string label ": expected NaN"))
  (assert (= "nan" (string/format "%q" v))
          (string label ": expected formatted nan, got " (string/format "%q" v)))
  (assert (= canon-nan-bits (f64->bits v))
          (string label ": non-canonical NaN bits " (f64->bits v)
                  " != " canon-nan-bits)))

(defn check-f64-bits [label v want-bits]
  (assert (= :number (type v)) (string label ": expected :number"))
  (assert (not (nan? v)) (string label ": unexpected NaN"))
  (assert (= want-bits (f64->bits v))
          (string label ": bits mismatch " (f64->bits v) " != " want-bits)))

(defn u32-le-bytes [words]
  (def buf (buffer/new (* 4 (length words))))
  (each w words
    (var x (int/u64 w))
    (for _ 0 4
      (buffer/push-byte buf (int/to-number (band x (int/u64 0xff))))
      (set x (brshift x 8))))
  buf)

(defn u64-le-bytes [words]
  (def buf (buffer/new (* 8 (length words))))
  (each w words
    (var x w)
    (for _ 0 8
      (buffer/push-byte buf (int/to-number (band x (int/u64 0xff))))
      (set x (brshift x 8))))
  buf)

# Dangerous 64-bit NaN patterns: canonical, tag-colliding (buffer, nil,
# boolean, string, abstract, pointer), negative, signaling, payloaded.
(def nan64-words
  [(int/u64 "0x7FF8000000000000")
   (int/u64 "0x7FFE000000000000")
   (int/u64 "0xFFFFFFFFFFFFFFFF")
   (int/u64 "0xFFF8000000000000")
   (int/u64 "0xFFF8000000000001")
   (int/u64 "0x7FF0000000000001")
   (int/u64 "0xFFF0000000000001")
   (int/u64 "0x7FF8000000000001")
   (int/u64 "0x7FF9000000000001")
   (int/u64 "0x7FFA000000000000")
   (int/u64 "0xFFFF800000000001")
   (int/u64 "0xFFFF000000000000")])

# Dangerous 32-bit NaN patterns: canonical, payloaded, 0x7FF00000 (widens
# to 0x7FFE000000000000), all-ones, negative, signaling.
(def nan32-words
  [0x7FC00000
   0x7FC01234
   0x7FF00000
   0xFFFFFFFF
   0xFFC00000
   0xFFC00001
   0x7F800001
   0xFF800001])

(def n64 (length nan64-words))
(def n32 (length nan32-words))

(defn build-test-frame []
  (def b (capnp/new-builder))
  # Data words: n64 f64 slots, n32 f32 slots (4 words), 2 XOR slots (-1.75),
  # 7 non-NaN slots.
  (def dwords (+ n64 4 2 7))
  (def r (capnp/init-root b dwords 4))
  (for i 0 n64
    (capnp/set-u64 r (* i 8) (nan64-words i)))
  (def f32-base (* n64 8))
  (for i 0 n32
    (capnp/set-u32 r (+ f32-base (* i 4)) (nan32-words i)))
  # XOR default reproducer: wire -1.75 read with default -2.25 gives
  # 0x7FFE000000000000 (f64) and 0x7FF00000 (f32).
  (def xor64-off (+ f32-base (* n32 4)))
  (def xor32-off (+ xor64-off 8))
  (capnp/set-f64 r xor64-off -1.75)
  (capnp/set-f32 r xor32-off -1.75)
  # Non-NaN floats must stay bit-exact.
  (def finite-base (+ xor64-off 16))
  (capnp/set-f64 r finite-base 0.0)
  (capnp/set-u64 r (+ finite-base 8) (int/u64 "0x8000000000000000")) # -0.0
  (capnp/set-f64 r (+ finite-base 16) 1.5)
  (capnp/set-f64 r (+ finite-base 24) -1.75)
  (capnp/set-f64 r (+ finite-base 32) math/inf)
  (capnp/set-f64 r (+ finite-base 40) (- math/inf))
  (capnp/set-u64 r (+ finite-base 48) (int/u64 1)) # smallest positive subnormal
  # Pointer 0: primitive List(Float64) with exact NaN bit patterns.
  (capnp/list-bytes r 0 :f64 (u64-le-bytes nan64-words))
  # Pointer 1: primitive List(Float32) with exact NaN bit patterns.
  (capnp/list-bytes r 1 :f32 (u32-le-bytes nan32-words))
  # Pointer 2: composite struct list with f64 at 0, f32 at 8, -1.75 at 16/24.
  (def sl (capnp/init-struct-list r 2 n64 4 0))
  (for i 0 n64
    (def el (capnp/struct-list-at sl i))
    (capnp/set-u64 el 0 (nan64-words i))
    (capnp/set-u32 el 8 (nan32-words (% i n32)))
    (capnp/set-f64 el 16 -1.75)
    (capnp/set-f32 el 24 -1.75))
  # Pointer 3: List(Float64) containing -0.0, +inf, -inf, 1.5.
  (capnp/set-list-f64 r 3 @[(- 0.0) math/inf (- math/inf) 1.5])
  (capnp/finish-builder b))

(def frame (build-test-frame))
(def f32-base (* n64 8))
(def xor64-off (+ f32-base (* n32 4)))
(def xor32-off (+ xor64-off 8))
(def finite-base (+ xor64-off 16))

(each [label open]
  [["copy" (fn [f] (capnp/message-from-buffer f))]
   ["view" (fn [f] (capnp/message-view-buffer (buffer f)))]]
  (def r (capnp/root (open frame)))
  # 1. Struct get-f64 / :f64 and wire-byte preservation.
  (for i 0 n64
    (def off (* i 8))
    (check-nan (string label "/get-f64/" i) (capnp/get-f64 r off))
    (check-nan (string label "/:f64/" i) (:f64 r off))
    (assert (= (nan64-words i) (capnp/get-u64 r off))
            (string label "/wire-u64/" i)))
  # 2. Struct get-f32 / :f32 and wire-byte preservation.
  (for i 0 n32
    (def off (+ f32-base (* i 4)))
    (check-nan (string label "/get-f32/" i) (capnp/get-f32 r off))
    (check-nan (string label "/:f32/" i) (:f32 r off))
    (assert (= (nan32-words i) (capnp/get-u32 r off))
            (string label "/wire-u32/" i)))
  # 3. XOR-with-default producing non-canonical NaN.
  (check-nan (string label "/xor-f64") (capnp/get-f64 r xor64-off -2.25))
  (check-nan (string label "/xor-f32") (capnp/get-f32 r xor32-off -2.25))
  (check-nan (string label "/dflt-nan-f64") (capnp/get-f64 r 9999 math/nan))
  (check-nan (string label "/dflt-nan-f32") (capnp/get-f32 r 9999 math/nan))
  # 4. Non-NaN floats stay bit-exact.
  (check-f64-bits (string label "/+0") (capnp/get-f64 r finite-base) (int/u64 0))
  (check-f64-bits (string label "/-0") (capnp/get-f64 r (+ finite-base 8))
                  (int/u64 "0x8000000000000000"))
  (check-f64-bits (string label "/1.5") (capnp/get-f64 r (+ finite-base 16))
                  (f64->bits 1.5))
  (check-f64-bits (string label "/-1.75") (capnp/get-f64 r (+ finite-base 24))
                  (f64->bits -1.75))
  (check-f64-bits (string label "/+inf") (capnp/get-f64 r (+ finite-base 32))
                  (int/u64 "0x7FF0000000000000"))
  (check-f64-bits (string label "/-inf") (capnp/get-f64 r (+ finite-base 40))
                  (int/u64 "0xFFF0000000000000"))
  (check-f64-bits (string label "/subnorm") (capnp/get-f64 r (+ finite-base 48))
                  (int/u64 1))
  # 5. Primitive List(Float64) and List(Float32), plus wire bytes via list-bytes.
  (def lf64 (capnp/getp r 0))
  (assert (= (string (u64-le-bytes nan64-words)) (string (capnp/list-bytes lf64)))
          (string label "/list-bytes-f64"))
  (for i 0 n64
    (check-nan (string label "/list-get-f64/" i) (capnp/list-get-f64 lf64 i))
    (check-nan (string label "/:f64-at/" i) (:f64-at lf64 i)))
  (check-nan (string label "/list-get-f64-oob-dflt")
             (capnp/list-get-f64 lf64 999 math/nan))

  (def lf32 (capnp/getp r 1))
  (assert (= (string (u32-le-bytes nan32-words)) (string (capnp/list-bytes lf32)))
          (string label "/list-bytes-f32"))
  (for i 0 n32
    (check-nan (string label "/list-get-f32/" i) (capnp/list-get-f32 lf32 i))
    (check-nan (string label "/:f32-at/" i) (:f32-at lf32 i)))
  (check-nan (string label "/list-get-f32-oob-dflt")
             (capnp/list-get-f32 lf32 999 math/nan))

  # 6. Struct-list elements.
  (def sl (capnp/getp r 2))
  (for i 0 n64
    (def el (capnp/list-getp sl i))
    (check-nan (string label "/sl-f64/" i) (capnp/get-f64 el 0))
    (check-nan (string label "/sl-f32/" i) (capnp/get-f32 el 8))
    (check-nan (string label "/sl-f64-xor/" i) (capnp/get-f64 el 16 -2.25))
    (check-nan (string label "/sl-f32-xor/" i) (capnp/get-f32 el 24 -2.25)))
  (for i 0 n64
    (check-nan (string label "/list-get-field-f64/" i)
               (capnp/list-get-field-f64 sl i 0))
    (check-nan (string label "/list-get-field-f32/" i)
               (capnp/list-get-field-f32 sl i 8))
    (check-nan (string label "/list-get-field-f64-xor/" i)
               (capnp/list-get-field-f64 sl i 16 -2.25))
    (check-nan (string label "/list-get-field-f32-xor/" i)
               (capnp/list-get-field-f32 sl i 24 -2.25)))

  # 7. Finite primitive list stays bit-exact.
  (def lfin (capnp/getp r 3))
  (check-f64-bits (string label "/lfin/-0") (capnp/list-get-f64 lfin 0)
                  (int/u64 "0x8000000000000000"))
  (check-f64-bits (string label "/lfin/+inf") (capnp/list-get-f64 lfin 1)
                  (int/u64 "0x7FF0000000000000"))
  (check-f64-bits (string label "/lfin/-inf") (capnp/list-get-f64 lfin 2)
                  (int/u64 "0xFFF0000000000000"))
  (check-f64-bits (string label "/lfin/1.5") (capnp/list-get-f64 lfin 3)
                  (f64->bits 1.5)))

# 8. RPC path: non-canonical NaNs in params and results.
(def client (capnp/rpc-connect))
(def server (capnp/rpc-connect))
(var server-checked false)
(capnp/rpc-serve server (fn [iface method params results]
  (check-nan "rpc/param-f64" (capnp/get-f64 params 0))
  (check-nan "rpc/param-f32" (capnp/get-f32 params 8))
  (check-nan "rpc/param-xor" (capnp/get-f64 params 16 -2.25))
  (check-nan "rpc/param-list-f64" (capnp/list-get-f64 (capnp/getp params 0) 0))
  (check-nan "rpc/param-list-f32" (capnp/list-get-f32 (capnp/getp params 1) 0))
  (check-nan "rpc/param-sl-f64"
             (capnp/get-f64 (capnp/list-getp (capnp/getp params 2) 0) 0))
  (check-nan "rpc/param-field-f64"
             (capnp/list-get-field-f64 (capnp/getp params 2) 0 0))
  (set server-checked true)
  (def res (capnp/alloc-struct results 2 2))
  (capnp/set-u64 res 0 (int/u64 "0xFFFFFFFFFFFFFFFF"))
  (capnp/set-u32 res 8 0x7FF00000)
  (capnp/list-bytes res 0 :f64 (u64-le-bytes [(int/u64 "0x7FFE000000000000")]))
  (capnp/list-bytes res 1 :f32 (u32-le-bytes [0xFFFFFFFF]))
  0))

(def boot (capnp/rpc-bootstrap client))
(each f (capnp/rpc-flush client) (capnp/rpc-handle server f))
(each f (capnp/rpc-flush server) (capnp/rpc-handle client f))
(def cap-id (capnp/rpc-answer-cap client boot))
(def q (capnp/rpc-call client cap-id (int/u64 "1") 0 3 3 (fn [params]
  (capnp/set-u64 params 0 (int/u64 "0x7FFE000000000000"))
  (capnp/set-u32 params 8 0x7FF00000)
  (capnp/set-f64 params 16 -1.75)
  (capnp/list-bytes params 0 :f64 (u64-le-bytes [(int/u64 "0xFFFFFFFFFFFFFFFF")]))
  (capnp/list-bytes params 1 :f32 (u32-le-bytes [0x7FF00000]))
  (def sl (capnp/init-struct-list params 2 1 1 0))
  (capnp/set-u64 (capnp/struct-list-at sl 0) 0
                 (int/u64 "0x7FFA000000000000")))))
(each f (capnp/rpc-flush client) (capnp/rpc-handle server f))
(each f (capnp/rpc-flush server) (capnp/rpc-handle client f))
(assert server-checked "rpc handler ran")
(def resp (capnp/rpc-answer client q))
(check-nan "rpc/resp-f64" (capnp/get-f64 resp 0))
(check-nan "rpc/resp-f32" (capnp/get-f32 resp 8))
(check-nan "rpc/resp-list-f64" (capnp/list-get-f64 (capnp/getp resp 0) 0))
(check-nan "rpc/resp-list-f32" (capnp/list-get-f32 (capnp/getp resp 1) 0))

# 9. Generated code path (when capnp CLI is available).
(defn- find-on-path [name]
  (var hit nil)
  (each d (string/split ":" (or (os/getenv "PATH") ""))
    (def c (string d "/" name))
    (when (and (not hit) (not (empty? d)) (= :file (os/stat c :mode)))
      (set hit c)))
  hit)

(when (and (find-on-path "capnp") (os/getenv "CAPNP_JANET_BUILD"))
  (def build (os/getenv "CAPNP_JANET_BUILD"))
  (def plugin (string build "/capnpc-janet"))
  (when (= :file (os/stat plugin :mode))
    (def tmp (string (or (os/getenv "TMPDIR") "/tmp") "/capnp-janet-nan-"
                     (string/join (map |(string/format "%02x" $)
                                       (os/cryptorand 8)))))
    (os/mkdir tmp)
    (defer (do
             (each f (os/dir tmp) (os/rm (string tmp "/" f)))
             (os/rmdir tmp))
      (spit (string tmp "/nan_schema.capnp")
            (string "@0xe1a2b3c4d5f60708;\n"
                    "struct NanBox {\n"
                    "  a @0 :Float64;\n"
                    "  b @1 :Float32;\n"
                    "  c @2 :Float64 = -2.25;\n"
                    "  d @3 :Float32 = -2.25;\n"
                    "  lf64 @4 :List(Float64);\n"
                    "  lf32 @5 :List(Float32);\n"
                    "}\n"))
      (def env (os/environ))
      (def old-ld (or (get env "LD_LIBRARY_PATH") ""))
      (put env "LD_LIBRARY_PATH"
           (if (empty? old-ld) build (string build ":" old-ld)))
      (def back (os/cwd))
      (os/cd tmp)
      (def rc (os/execute ["capnp" "compile" (string "-o" plugin)
                           "nan_schema.capnp"] :p {:env env}))
      (os/cd back)
      (assert (= rc 0) "capnp compile nan_schema.capnp")
      (array/insert module/paths 0
                    [(string tmp "/:all:.janet") :source (fn [p] p)])
      (def gmod (require "nan_schema"))
      (def gb (capnp/new-builder))
      (def gr (capnp/init-root gb 3 2))
      (capnp/set-u64 gr 0 (int/u64 "0x7FFE000000000000"))
      (capnp/set-u32 gr 8 0x7FF00000)
      (capnp/set-f32 gr 12 -1.75)
      (capnp/set-f64 gr 16 -1.75)
      (capnp/list-bytes gr 0 :f64 (u64-le-bytes nan64-words))
      (capnp/list-bytes gr 1 :f32 (u32-le-bytes nan32-words))
      (def gm (capnp/message-from-buffer (capnp/finish-builder gb)))
      (def root (capnp/root gm))
      (check-nan "codegen/get-a" ((get-in gmod ['NanBox-get-a :value]) root))
      (check-nan "codegen/get-b" ((get-in gmod ['NanBox-get-b :value]) root))
      (check-nan "codegen/get-c-xor" ((get-in gmod ['NanBox-get-c :value]) root))
      (check-nan "codegen/get-d-xor" ((get-in gmod ['NanBox-get-d :value]) root))
      (def gl64 ((get-in gmod ['NanBox-get-lf64 :value]) root))
      (def gl32 ((get-in gmod ['NanBox-get-lf32 :value]) root))
      (for i 0 n64
        (check-nan (string "codegen/lf64-at/" i)
                   ((get-in gmod ['NanBox-get-lf64-at :value]) gl64 i)))
      (for i 0 n32
        (check-nan (string "codegen/lf32-at/" i)
                   ((get-in gmod ['NanBox-get-lf32-at :value]) gl32 i))))))

(print "ok float nan")
