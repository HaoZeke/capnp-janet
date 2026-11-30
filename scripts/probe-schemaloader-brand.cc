/* Writes the brand and void-superclass fixtures and prints what
 * SchemaLoader::load does with each. The depth fixture is the nesting
 * at which load() throws, saved under the depth-32 name.
 */
#include <capnp/message.h>
#include <capnp/schema-loader.h>
#include <capnp/schema.capnp.h>
#include <capnp/serialize.h>
#include <kj/exception.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include <functional>
#include <string>
namespace schema = capnp::schema;
static uint64_t rd(const uint8_t *p) { uint64_t v; memcpy(&v,p,8); return v; }
static void wr(uint8_t *p, uint64_t v) { memcpy(p,&v,8); }
static void set_prefix(schema::Node::Builder n, const char *disp) {
  n.setDisplayName(disp);
  std::string s(disp);
  auto p = s.rfind(':');
  n.setDisplayNamePrefixLength(p == std::string::npos ? 0 : (uint32_t)(p + 1));
}
static std::vector<uint8_t> builder_bytes(capnp::MallocMessageBuilder &b) {
  auto segs = b.getSegmentsForOutput();
  std::vector<std::vector<uint8_t>> parts;
  for (auto seg : segs) {
    std::vector<uint8_t> s(seg.size()*8u);
    memcpy(s.data(), seg.begin(), s.size());
    parts.push_back(std::move(s));
  }
  uint32_t n = (uint32_t)parts.size();
  uint32_t hdr = 1u + n; if (hdr & 1u) hdr++;
  std::vector<uint8_t> out(hdr*4u);
  uint32_t nm1 = n-1; memcpy(out.data(), &nm1, 4);
  for (uint32_t i=0;i<n;i++) { uint32_t w=(uint32_t)(parts[i].size()/8u); memcpy(out.data()+4+4*i,&w,4); }
  for (auto &p: parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
static std::vector<uint8_t> seg0(const std::vector<uint8_t> &flat) {
  uint32_t nm1; memcpy(&nm1, flat.data(), 4);
  uint32_t n=nm1+1, words; memcpy(&words, flat.data()+4, 4);
  uint32_t hdr=1+n; if (hdr&1) hdr++;
  size_t off=(size_t)hdr*4u;
  return std::vector<uint8_t>(flat.begin()+off, flat.begin()+off+(size_t)words*8u);
}
static std::vector<uint8_t> pack1(const std::vector<uint8_t> &seg) {
  uint32_t words=(uint32_t)(seg.size()/8u);
  std::vector<uint8_t> out(8);
  uint32_t z=0; memcpy(out.data(), &z, 4); memcpy(out.data()+4, &words, 4);
  out.insert(out.end(), seg.begin(), seg.end());
  return out;
}
static std::vector<uint8_t> pack2(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b) {
  uint32_t hdr=4; /* n=2, nm1=1, two sizes, already even */
  std::vector<uint8_t> out(16);
  uint32_t nm1=1, wa=(uint32_t)(a.size()/8u), wb=(uint32_t)(b.size()/8u);
  memcpy(out.data(), &nm1, 4);
  memcpy(out.data()+4, &wa, 4);
  memcpy(out.data()+8, &wb, 4);
  uint32_t pad=0; memcpy(out.data()+12, &pad, 4);
  out.insert(out.end(), a.begin(), a.end());
  out.insert(out.end(), b.begin(), b.end());
  return out;
}
static void load_flat(const char *title, const std::vector<uint8_t> &flat) {
  printf("== %s len %zu ==\n", title, flat.size());
  auto words = kj::arrayPtr(reinterpret_cast<const capnp::word*>(flat.data()), flat.size()/8);
  capnp::FlatArrayMessageReader reader(words);
  auto req = reader.getRoot<schema::CodeGeneratorRequest>();
  capnp::SchemaLoader loader;
  uint32_t i=0;
  for (auto node: req.getNodes()) {
    printf(" load[%u] id=%llu name=%s\n", i, (unsigned long long)node.getId(), node.getDisplayName().cStr());
    try { loader.load(node); printf("  OK\n"); }
    catch (const kj::Exception &e) { printf("  THROW %s\n", e.getDescription().cStr()); }
    i++;
  }
  for (uint64_t id: {200ull, 12290ull}) {
    KJ_IF_MAYBE(s, loader.tryGet(id))
      printf(" try %llu which=%u name=%s\n", (unsigned long long)id, (unsigned)s->getProto().which(), s->getProto().getDisplayName().cStr());
    else
      printf(" try %llu MISSING\n", (unsigned long long)id);
  }
}
static void add_later(schema::Node::Builder n) {
  n.setId(200);
  set_prefix(n, "probe.capnp:Later");
  auto st=n.initStruct();
  st.setDataWordCount(1); st.setPointerCount(0);
  auto f=st.initFields(1)[0];
  f.setName("x"); f.setCodeOrder(0); f.getOrdinal().setExplicit(0);
  auto slot=f.initSlot(); slot.initType().setUint32(); slot.initDefaultValue().setUint32(0);
}
static void add_iface_brand(schema::Node::Builder n, int nest) {
  n.setId(12290);
  set_prefix(n, "probe.capnp:BadIface");
  auto ib=n.initInterface();
  ib.initMethods(0);
  auto sc=ib.initSuperclasses(1);
  sc[0].setId(400);
  std::function<void(schema::Brand::Builder,int)> rec = [&](schema::Brand::Builder b, int d) {
    auto scopes=b.initScopes(1);
    scopes[0].setScopeId(0x0B0B0B0B0B0B0B0Bull);
    if (d<=0) { scopes[0].setInherit(); return; }
    auto binds=scopes[0].initBind(1);
    auto st=binds[0].initType().initStruct();
    st.setTypeId(1);
    rec(st.initBrand(), d-1);
  };
  rec(sc[0].initBrand(), nest);
}
static int find_scope(std::vector<uint8_t> &seg) {
  for (size_t i=0;i+8<=seg.size();i+=8)
    if (rd(seg.data()+i)==0x0B0B0B0B0B0B0B0Bull) return (int)(i/8);
  return -1;
}
/* list pointer whose target is `at` */
static int find_list_to(std::vector<uint8_t> &seg, int at) {
  int hit=-1;
  for (size_t i=0;i+8<=seg.size();i+=8) {
    uint64_t w=rd(seg.data()+i);
    if ((w&3ull)!=1ull) continue;
    uint32_t lo=(uint32_t)w;
    int32_t raw=(int32_t)(lo>>2);
    if (raw & (1<<29)) raw |= ~((1<<30)-1);
    int target=(int)i/8 + 1 + raw;
    if (target==at) { hit=(int)(i/8); printf(" list@%d -> %d es %u cnt %u\n", hit, at, (unsigned)((w>>32)&7), (unsigned)(w>>35)); }
  }
  return hit;
}
static void writef(const char *p, const std::vector<uint8_t> &b) {
  FILE *f=fopen(p,"wb"); fwrite(b.data(),1,b.size(),f); fclose(f); printf("wrote %s %zu\n", p, b.size());
}
int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : "test/fixtures/schema-parity";
  auto make=[&](int nest) {
    capnp::MallocMessageBuilder b;
    auto req=b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes=req.initNodes(2);
    add_later(nodes[0]);
    add_iface_brand(nodes[1], nest);
    return builder_bytes(b);
  };
  {
    auto flat=make(0);
    auto seg=seg0(flat);
    int scope=find_scope(seg);
    printf("scope word %d\n", scope);
    /* tag is the word before the element for a 1-word struct (scopeId only, inherit is void in union). */
    int tag=scope-1;
    int lp=find_list_to(seg, tag);
    printf("scopes list %d tag %d\n", lp, tag);
    auto oob=seg;
    uint64_t w=rd(oob.data()+lp*8);
    uint32_t hi=(uint32_t)(w>>32);
    uint32_t lo=(w&3u) | (0x100000u<<2);
    wr(oob.data()+lp*8, (uint64_t)lo | ((uint64_t)hi<<32));
    auto fo=pack1(oob);
    load_flat("brand-oob", fo);
    writef((std::string(dir)+"/brand-oob.bin").c_str(), fo);
    auto bit=seg;
    wr(bit.data()+lp*8, 1ull | (1ull<<32)); /* list, offset 0, esize BIT, count 0 */
    auto fb=pack1(bit);
    load_flat("brand-bit", fb);
    writef((std::string(dir)+"/brand-bit.bin").c_str(), fb);
    auto fz=seg;
    wr(fz.data()+lp*8, 2ull | (1ull<<32)); /* far seg 1 */
    auto ff=pack2(fz, {});
    load_flat("brand-fzero", ff);
    writef((std::string(dir)+"/brand-fzero.bin").c_str(), ff);
  }
  for (int d=1; d<=40; d+=1) {
    auto flat=make(d);
    auto words=kj::arrayPtr(reinterpret_cast<const capnp::word*>(flat.data()), flat.size()/8);
    capnp::FlatArrayMessageReader reader(words);
    auto req=reader.getRoot<schema::CodeGeneratorRequest>();
    capnp::SchemaLoader loader;
    std::string msg;
    int idx=0;
    for (auto node: req.getNodes()) {
      try { loader.load(node); if (idx==1) printf("nest %d iface OK\n", d); }
      catch (const kj::Exception &e) {
        if (idx==1) msg=e.getDescription().cStr();
      }
      idx++;
    }
    if (!msg.empty()) {
      printf("nest %d iface THROW %.90s\n", d, msg.c_str());
      if (msg.find("deeply-nested")!=std::string::npos) {
        writef((std::string(dir)+"/brand-depth-32.bin").c_str(), flat);
        load_flat("brand-depth", flat);
        break;
      }
    }
  }
  {
    capnp::MallocMessageBuilder b;
    auto req=b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes=req.initNodes(1);
    nodes[0].setId(12290);
    set_prefix(nodes[0], "probe.capnp:BadIface");
    auto ib=nodes[0].initInterface();
    ib.initMethods(0);
    auto sc=ib.initSuperclasses(1);
    sc[0].setId(400);
    auto flat=builder_bytes(b);
    auto seg=seg0(flat);
    int hit=-1;
    for (size_t i=0;i+8<=seg.size();i+=8) {
      uint64_t w=rd(seg.data()+i);
      if ((w&3ull)==1ull && ((w>>32)&7ull)==7ull) { hit=(int)(i/8); printf("comp list @%d cnt %u\n", hit, (unsigned)(w>>35)); }
    }
    wr(seg.data()+hit*8, 1ull | ((uint64_t)4200000<<35));
    auto fv=pack1(seg);
    load_flat("void-4200000", fv);
    writef((std::string(dir)+"/super-void4200000.bin").c_str(), fv);
  }
  return 0;
}
