@0xd1c3a2b4e5f60741;
# Annotations on every target kind, with values of every kind.

struct V { x @0 :Int32; tags @1 :List(Text); }
enum Color { red @0; green @1; }

annotation t(*) :Text;
annotation sv(*) :V;
annotation lv(*) :List(Int32);
annotation flag(*) :Void;
annotation f32(*) :Float32;
annotation f64(*) :Float64;
annotation raw(*) :Data;
annotation color(*) :Color;
annotation on(*) :Bool;
annotation ap(*) :AnyPointer;
annotation fieldOnly(field, group) :UInt16;
annotation meta(annotation) :Text;
annotation tagged(struct) :Text $meta("about tagged");

$t("file");

enum E $t("enum") { a @0 $t("enumerant") $color(green); b @1; }

interface I $t("iface") {
  m @0 (p :Int32 $t("param")) -> (r :Int32 $t("result")) $t("method");
}

struct S $sv((x = 5, tags = ["p", "q"])) $lv([1, -2]) $flag $tagged("s")
    $f32(0.1) $f64(-2.5) $raw(0x"00ff") $on(true) $ap(.vc) {
  f @0 :Int32 $t("field") $fieldOnly(7);
  g :group $t("group") { y @1 :Int32; }
}

const c :Int32 = 1 $t("const");
const vc :V = (x = 9, tags = ["z"]);
