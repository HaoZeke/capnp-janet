# Inherited methods from test/fixtures/iface.capnp, which capnpc-c++
# exposes on `Derived::Client`, each with the id of its own interface.
(import capnp)
(import ./codegen_util :as cg)

(def generated (cg/generate-from ["test/fixtures/iface.capnp"]))
(import iface :as i)
(cg/done generated)

(defn check [what got want]
  (unless (deep= got want)
    (errorf "%s: got %q, want %q" what got want)))

(check "superclasses" i/Derived-superclasses
       [i/Mid-interface-id i/Other-interface-id])
(check "method names" (sort (keys i/Derived-methods))
       @[:mid :other :ping :pong])
(check "own ping" (get-in i/Derived-methods [:ping :interface-id])
       i/Derived-interface-id)
(check "own ping ordinal" (get-in i/Derived-methods [:ping :ordinal]) 1)
(check "mid id" (get-in i/Derived-methods [:mid :interface-id])
       i/Mid-interface-id)
(check "mid shape" (get-in i/Derived-methods [:mid :params-dwords]) 1)
(check "other id" (get-in i/Derived-methods [:other :interface-id])
       i/Other-interface-id)
(check "Mid methods" (sort (keys i/Mid-methods)) @[:mid :ping])
(check "Mid ping id" (get-in i/Mid-methods [:ping :interface-id])
       i/Base-interface-id)

# Generic parameters, as the 1.6.1 CodeGeneratorRequest names them:
# Store parameters [(name = "K")], get implicitParameters [(name = "V")].
(check "Store generic" i/Store-generic true)
(check "Store parameters" i/Store-parameters @["K"])
(check "Store.get parameters" i/Store-get-parameters @["V"])

# A Derived server that implements mid and pong only, called through the
# generated client helper and by raw ids. The expected outcomes are those
# of a capnpc-c++ 1.6.1 Derived::Server implementing the same 2 methods.
(def client (capnp/rpc-connect))
(def server (capnp/rpc-connect))
(defn pump []
  (each frame (capnp/rpc-flush client) (capnp/rpc-handle server frame))
  (each frame (capnp/rpc-flush server) (capnp/rpc-handle client frame)))
(capnp/rpc-serve server
  (i/Derived-server
    {:mid (fn [params results]
            (i/Mid-mid-Results-set-y results
                                     (+ 1 (i/Mid-mid-Params-get-x params))))
     :pong (fn [params results] nil)}))
(def boot (capnp/rpc-bootstrap client))
(pump)
(def cap (capnp/rpc-answer-cap client boot))

(defn outcome [question]
  (pump)
  (if (capnp/rpc-failed? client question)
    :failed
    (capnp/rpc-answer client question)))

(def mid (i/Derived-call client cap :mid
                         (fn [p] (i/Mid-mid-Params-set-x p 41))))
(check "Mid.mid" (i/Mid-mid-Results-get-y (outcome mid)) 42)
(def pong (i/Derived-call client cap :pong))
(check "Derived.pong" (capnp/kind (outcome pong)) :struct)
(check "unknown method name"
       (protect (i/Derived-call client cap :nope)) [false "Derived has no method :nope"])

(def server-calls
  [["Derived.ping" i/Derived-interface-id 1
    "Method not implemented.; interfaceName = iface.capnp:Derived; typeId = 13153085179857465718; methodName = ping; methodId = 1"]
   ["Base.ping" i/Base-interface-id 0
    "Method not implemented.; interfaceName = iface.capnp:Base; typeId = 17371973173137777647; methodName = ping; methodId = 0"]
   ["Other.other" i/Other-interface-id 0
    "Method not implemented.; interfaceName = iface.capnp:Other; typeId = 15357510301148304345; methodName = other; methodId = 0"]
   ["Derived.7" i/Derived-interface-id 7
    "Method not implemented.; interfaceName = iface.capnp:Derived; typeId = 13153085179857465718; methodId = 7"]
   ["iface 1" (int/u64 "1") 0
    "Requested interface not implemented.; actualInterfaceName = iface.capnp:Derived; requestedTypeId = 1"]])
(each [what iface method reason] server-calls
  (capnp/rpc-call client cap iface method 0 0)
  (each frame (capnp/rpc-flush client) (capnp/rpc-handle server frame))
  (def frames (capnp/rpc-flush server))
  (def ret (capnp/getp (capnp/root (capnp/message-from-buffer (frames 0))) 0))
  (check (string what " is an exception") (capnp/get-u16 ret 6 0) 1)
  (def exc (capnp/getp ret 0))
  (check (string what " type") (capnp/get-u16 exc 4 0) 3)
  (check (string what " reason") (capnp/get-text exc 0) reason)
  (each frame frames (capnp/rpc-handle client frame)))
(print "ok generated iface")
