# (native path) with one argument loads into a table that no root holds.
# The bindings must survive the load and later collections, and match the
# two-argument form.
(def path (get (dyn :args) 1))

(def env (native path))
(gccollect)
(for i 0 20000 (buffer/new 64))
(gccollect)
(def names (sort (keys env)))
(assert (= path (get env :native)) "native path recorded")
(assert (get env 'new-builder) "new-builder bound")

(def env2 (native path (make-env)))
(assert (deep= names (sort (keys env2))) "same bindings as the two-argument form")

(def new-builder (get-in env ['new-builder :value]))
(def init-root (get-in env ['init-root :value]))
(def set-u32 (get-in env ['set-u32 :value]))
(def finish-builder (get-in env ['finish-builder :value]))
(def b (new-builder))
(set-u32 (init-root b 1 0) 0 7)
(assert (= 24 (length (finish-builder b))) "framed message")
(print "ok native load")
