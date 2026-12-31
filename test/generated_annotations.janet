# Annotations from test/fixtures/annotations.capnp on every target kind,
# and the annotation declarations. Each expected value is what capnp
# 1.6.1 reads from the same CodeGeneratorRequest through SchemaLoader and
# prints with the dynamic API.
(import capnp)
(import ./codegen_util :as cg)

(def generated (cg/generate-from ["test/fixtures/annotations.capnp"]))
(import annotations :as a)
(cg/done generated)

(defn check [what got want]
  (unless (deep= got want)
    (errorf "%s: got %q, want %q" what got want)))

(defn value-of [what anns decl]
  (def hit (find |(= ($ :id) (decl :id)) anns))
  (unless hit (errorf "%s: no annotation %q" what (decl :id)))
  (hit :value))

(defn ann [what anns decl want]
  (check what (value-of what anns decl) want))

(defn u64 [s] (int/u64 s))

(def every [:file :const :enum :enumerant :struct :field :union :group
            :interface :method :param :annotation])
(defn decl [what d id type targets]
  (check (string what " id") (d :id) (u64 id))
  (check (string what " type") (d :type) type)
  (check (string what " targets") (d :targets) targets))

(decl "t" a/t-annotation "16705705105220248603" :text every)
(decl "sv" a/sv-annotation "12690025132482315256" :struct every)
(check "sv type-id" (a/sv-annotation :type-id) (u64 "14428080663508301940"))
(decl "lv" a/lv-annotation "16272630742697388387" :list every)
(decl "flag" a/flag-annotation "14629659081294231534" :void every)
(decl "f32" a/f32-annotation "18031856075508662089" :f32 every)
(decl "f64" a/f64-annotation "14089406896961758074" :f64 every)
(decl "raw" a/raw-annotation "18203839089573327832" :data every)
(decl "color" a/color-annotation "16175451743295671573" :enum every)
(check "color type-id" (a/color-annotation :type-id)
       (u64 "12119440080019055770"))
(decl "on" a/on-annotation "13483804119097219835" :bool every)
(decl "ap" a/ap-annotation "16780335348721199105" :any-pointer every)
(decl "fieldOnly" a/fieldOnly-annotation "17645043564738270830" :u16
      [:field :group])
(decl "meta" a/meta-annotation "11353636175953977852" :text [:annotation])
(decl "tagged" a/tagged-annotation "12412939549535569700" :text [:struct])

(ann "file $t" a/file-annotations a/t-annotation "file")
(ann "tagged $meta" a/tagged-annotations a/meta-annotation "about tagged")
(ann "E $t" a/E-annotations a/t-annotation "enum")
(ann "E.a $t" a/E-a-annotations a/t-annotation "enumerant")
(ann "E.a $color" a/E-a-annotations a/color-annotation (a/Color :green))
(ann "I.m$Params.p $t" a/I-m-Params-p-annotations a/t-annotation "param")
(ann "I.m$Results.r $t" a/I-m-Results-r-annotations a/t-annotation "result")
(ann "I $t" a/I-annotations a/t-annotation "iface")
(ann "I.m $t" a/I-m-annotations a/t-annotation "method")

(def sv (value-of "S $sv" a/S-annotations a/sv-annotation))
(check "S $sv x" (a/V-get-x sv) 5)
(def tags (a/V-get-tags sv))
(check "S $sv tags" (seq [i :range [0 (capnp/list-len tags)]]
                      (capnp/list-get-text tags i)) @["p" "q"])
(def lv (value-of "S $lv" a/S-annotations a/lv-annotation))
(check "S $lv" (seq [i :range [0 (capnp/list-len lv)]]
                 (capnp/list-get-i32 lv i)) @[1 -2])
(def ap (value-of "S $ap" a/S-annotations a/ap-annotation))
(check "S $ap as V x" (a/V-get-x ap) 9)
(def ap-tags (a/V-get-tags ap))
(check "S $ap as V tags" (seq [i :range [0 (capnp/list-len ap-tags)]]
                           (capnp/list-get-text ap-tags i)) @["z"])
(ann "S $flag" a/S-annotations a/flag-annotation nil)
(ann "S $tagged" a/S-annotations a/tagged-annotation "s")
(ann "S $f32" a/S-annotations a/f32-annotation 0.10000000149011612)
(ann "S $f64" a/S-annotations a/f64-annotation -2.5)
(ann "S $raw" a/S-annotations a/raw-annotation "\x00\xff")
(ann "S $on" a/S-annotations a/on-annotation true)
(ann "S.f $t" a/S-f-annotations a/t-annotation "field")
(ann "S.f $fieldOnly" a/S-f-annotations a/fieldOnly-annotation 7)
(ann "S.g $t" a/S-g-annotations a/t-annotation "group")
(ann "c $t" a/c-annotations a/t-annotation "const")
(print "ok generated annotations")
