# Adder over a socket the Janet vat owns.
# The host writes one line, then accepts. The client prints the sum.
#
#   janet examples/rpc_socket.janet tcp serve
#   janet examples/rpc_socket.janet tcp call <port>
#   janet examples/rpc_socket.janet unix serve <path>
#   janet examples/rpc_socket.janet unix call <path>
#
# Host is 127.0.0.1. capnp_dial_tcp and capnp_listen_tcp parse an IPv4
# address. A Unix path must fit in sockaddr_un.sun_path.

(import capnp)

(def adder-id (int/u64 "0xea01e10cbc414411"))

(defn on-add [iface method params results]
  (def body (capnp/alloc-struct results 1 0))
  (def a (capnp/get-u64 params 0 0))
  (def b (capnp/get-u64 params 8 0))
  (capnp/set-u64 body 0 (+ a b)))

(defn fill-add [params]
  (capnp/set-u64 params 0 20)
  (capnp/set-u64 params 8 22))

(defn serve [conn]
  (capnp/rpc-serve conn on-add)
  # Bootstrap, then the add call. The result has no capability, so the
  # Return says noFinishNeeded and the client sends no Finish frame.
  (for i 0 2
    (capnp/rpc-recv conn)))

(defn call-adder [conn]
  (def boot (capnp/rpc-bootstrap conn))
  (capnp/rpc-recv conn)
  (def cap-id (capnp/rpc-answer-cap conn boot))
  (def call (capnp/rpc-call conn cap-id adder-id 0 2 0 fill-add))
  (capnp/rpc-recv conn)
  (def sum (capnp/get-u64 (capnp/rpc-answer conn call) 0 0))
  (print sum)
  (file/flush stdout)
  (capnp/rpc-finish conn call))

(def args (dyn :args))
(def transport (get args 1))
(def role (get args 2))

(cond
  (= role "serve")
  (case transport
    "tcp" (do
            (def [listener port] (capnp/rpc-listen-tcp "127.0.0.1" 0))
            (print port)
            (file/flush stdout)
            (serve (capnp/rpc-accept listener)))
    "unix" (do
             (def listener (capnp/rpc-listen-unix (get args 3)))
             (print "ready")
             (file/flush stdout)
             (serve (capnp/rpc-accept listener)))
    (error "transport is tcp or unix"))
  (= role "call")
  (case transport
    "tcp" (call-adder (capnp/rpc-dial-tcp "127.0.0.1"
                                          (scan-number (get args 3))))
    "unix" (call-adder (capnp/rpc-dial-unix (get args 3)))
    (error "transport is tcp or unix"))
  (error "role is serve or call"))
