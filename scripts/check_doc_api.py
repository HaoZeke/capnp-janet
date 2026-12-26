#!/usr/bin/env python3
"""Fail when a public entry point is missing from the API reference."""

import os
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
INCLUDE = ROOT / "include" / "capnp-janet"
REFERENCE = ROOT / "docs" / "orgmode" / "reference.org"
JANET = ROOT / "src" / "janet_mod.c"


def strip_test_hooks(text):
    lines = text.splitlines(keepends=True)
    out = []
    skipping = False
    depth = 0
    for line in lines:
        stripped = line.strip()
        if not skipping and stripped.startswith("#ifdef CAPNP_JANET_TEST_HOOKS"):
            skipping = True
            depth = 1
            continue
        if skipping:
            if stripped.startswith("#if"):
                depth += 1
            elif stripped.startswith("#endif"):
                depth -= 1
                if depth == 0:
                    skipping = False
            continue
        out.append(line)
    return "".join(out)


def c_names():
    found = []
    pattern = re.compile(
        r"(?:CAPNP_JANET_EXPORT|static inline)\b[^;{]*?\b(capnp_[A-Za-z0-9_]+)\s*\("
    )
    for path in sorted(INCLUDE.glob("*.h")):
        for match in pattern.finditer(path.read_text()):
            name = match.group(1)
            if name not in found:
                found.append(name)
    return found


def janet_names():
    text = strip_test_hooks(JANET.read_text())
    start = text.find("static const JanetReg capnp_cfuns[]")
    end = text.find("{NULL, NULL, NULL}", start)
    if start < 0 or end < 0:
        raise SystemExit("could not find capnp_cfuns")
    return re.findall(r'\{"([a-z0-9?-]+)",\s*cfun_', text[start:end])


def method_names():
    text = JANET.read_text()
    found = []
    for block in re.findall(
        r"static const JanetMethod \w+\[\] = \{(.*?)\};", text, re.S
    ):
        for name in re.findall(r'\{"([a-z0-9?-]+)"', block):
            if name not in found:
                found.append(name)
    return found


CLAIM_FILES = (
    "docs/orgmode/guide.org",
    "docs/orgmode/tutorial.org",
    "docs/orgmode/architecture.org",
    "docs/orgmode/install.org",
    "docs/orgmode/reference.org",
    "docs/orgmode/parity.org",
    "docs/orgmode/wire.org",
    "docs/orgmode/contributing.org",
    "README.md",
    "CONTRIBUTING.md",
    "docs/newsfragments/+schema-nest-1.6.security.md",
    "docs/source/llms.txt",
    "docs/source/llms-full.txt",
    "interop/README.md",
    "docs/newsfragments/+make-image-symbol.dev.md",
)

# Old sentences the pages used to state. A regression of any one fails the check.
FORBIDDEN = (
    "do not upgrade",
    "do **not** upgrade",
    "no orphans yet",
    "Orphans are not implemented",
    "capnp/build-demo",
    "Public headers under `src/`",
    "An offset past the data section",
    "not a whole word",
    "longer than =CAPNP_RPC_MAX_HOST=",
    "Nesting deeper than 64 while encoding or decoding",
    "add(-20, 22)",
    "C++ 1.4.0 rejects that store",
    "A length below 8 bytes",
    "A chain of 33 nested objects decodes",
    "A chain of 33 empty objects",
    "A chain of 34 empty objects",
    "decodes in a chain of 32 objects",
    "two steps on a limit of 64",
    "at 33 objects",
    "Each longer empty",
    "=JsonCodec= decodes that chain",
    "struct that contains it",
    "The traversal charge is one word tighter",
    "Decode of 34 nested objects",
    "Null pointers are removed",
    "Null pointer slots are removed",
    "is one word tighter",
    "is one word looser",
    "canonicalizes here and in C++ 1.4.0",
    "EzRpcServer",
    "one-word struct",
    "outer struct fill it",
    "a value in the next four",
    "or a value of another type to answer the call",
    "A number other than 0 is the exception path",
    "return a non-zero number",
    "grows by each later segment's size",
    "while an export remains",
    "carries no rpath",
    "keeps =$ORIGIN= on the installed program",
    "Finish for every outstanding call",
    "leaves that reason in the Return frame",
    "Sends Finish for each outstanding call",
    "returns before the peer answers",
    "Ubuntu's Meson 1.3.2 installs that program with no rpath.",
    "Ubuntu's Meson 1.3.2 installs capnpc-janet with no rpath.",
    "The Ubuntu package is 1.3.2-1ubuntu1.",
    "=results= are valid only for the call.",
    "is valid only for that call",
    "The id is text and is valid only",
    "Returns false outside a handler.",
    "Outside a handler the call returns false and changes nothing.",
    "The fill function passed to =capnp/rpc-call= returns false when it runs outside those calls.",
    "charges the struct's data words.",
    "-1 outside a dispatch.",
    "Returns 0 during a dispatch and during a restorer call.",
    "Returns -1 outside those calls.",
    "Same answer.",
    "and returns =CAPNP_ERR_ARG=.",
    "The call panics with =capnp/rpc-stream-finish: a call failed=.",
    "registers the native =capnp/*= cfunctions again before",
    "module is the CLI path: =(import capnp)=, then =janet -c=.",
    "each native =capnp/*= cfunction as its symbol.",
    "absent from a =.jimage= until that registration.",
    "lists those 2 calls.",
    "=make-image= stores the Janet function and records",
    "Put each cfunction into =make-image-dict= with its symbol as the value before =make-image=.",
    "=capnp_janet_lookup_into= on that table binds the call.",
    "maps the cfunction to the symbol",
    "maps that cfunction to the symbol",
    "interfaces, and list helpers.",
    "=make-image= reads the =:value= table of =make-image-dict=.",
    "=load-image= reads the =:value= table of =load-image-dict=.",
    "only when that =:value= table maps the cfunction to the symbol",
    "only when the :value table of make-image-dict maps",
    "only when that =:value= table maps the cfunction to the symbol and the marshaled value contains that cfunction.",
    "A put on the =make-image-dict= binding does not record the cfunction.",
    "The same call on the =load-image-dict= binding stores each cfunction on the binding and leaves the =:value= table unchanged.",
    "=capnp_janet_register= leaves those cfunctions out of that file.",
    "=rpc_fill_cb= returns 0 when the Janet call succeeds.",
    "An interface adds that interface id and its methods.",
    "The methods table is added when that interface or a superclass declares a method.",
    "The walk starts at that interface and then enters superclasses depth first, in direct superclass list order, and it stops after 64 interfaces have been entered.",
    "The walk starts at that interface.",
    "A struct in that file gets typed readers and builders.",
    "A list adds a helper.",
    "=capnp_janet_lookup_into= on the =:value= table of =load-image-dict= binds the call.",
    "That table is the one captured when =load-image= was defined.",
    "That table is the one captured when =make-image= was defined.",
    "and =make-image= panics with that string.",
    "Without that map, janet -c panics and writes no image.",
    "The symbol for that cfunction is absent from that table.",
    "The symbol for that cfunction is absent from that captured table.",
    "That map is absent.",
    "that map is absent",
    "of that binding.",
    "when the reason is non-null, the type is in 0 through 65535, and the copy succeeds.",
    "when the reason is null, when the type is outside that range, or when the copy fails.",
    "when the reason is non-null and the type is in 0 through 65535.",
    "when the reason is null, or when the type is outside that range.",
    "and type is from 0 through 65535.",
    "and does not copy it.",
    "without copying =reason=.",
    "keeps and later frees.",
)

# Corrected claims. Each must stay in the named page.
REQUIRED = (
    ("docs/orgmode/guide.org", "A void element becomes an empty struct"),
    ("docs/orgmode/guide.org", "A bit list returns =CAPNP_ERR_DEPTH="),
    ("docs/orgmode/wire.org", "A =List(Void)= upgrades to empty structs"),
    ("docs/orgmode/wire.org", "byte i/8 of the list body"),
    ("docs/orgmode/parity.org", "Void upgrades to an empty struct"),
    ("docs/orgmode/reference.org", "capnp_builder_disown"),
    ("docs/orgmode/contributing.org", "=include/capnp-janet/="),
    ("CONTRIBUTING.md", "`include/capnp-janet/`"),
    ("docs/orgmode/reference.org", "A chain of 64 empty objects decodes"),
    ("docs/orgmode/reference.org", "A chain of 65 empty objects returns =CAPNP_ERR_KIND="),
    ("docs/orgmode/reference.org", "A leaf ={\"v\":1}= does not add a level"),
    ("docs/orgmode/reference.org", "64 empty parentheses decode, and depth 65 is a parse error"),
    ("docs/orgmode/reference.org", "counts as 1 more level"),
    ("docs/orgmode/reference.org", "A leaf inside 63 groups decodes"),
    ("docs/orgmode/reference.org", "64 empty JSON objects decode, and 65 fail"),
    ("docs/orgmode/parity.org", "64 empty parentheses decode, and depth 65 is a parse error"),
    ("docs/orgmode/parity.org", "64 empty JSON objects decode, and 65 fail"),
    ("docs/orgmode/parity.org", "A chain of 64 empty objects decodes"),
    ("docs/orgmode/parity.org", "A chain of 65 empty objects returns =CAPNP_ERR_KIND="),
    ("docs/orgmode/parity.org", "the struct that references it"),
    ("docs/orgmode/parity.org", "176 bytes"),
    ("docs/newsfragments/+schema-nest-1.6.security.md", "64 empty parentheses decode"),
    ("docs/newsfragments/+schema-nest-1.6.security.md", "depth 65 is a parse error"),
    ("docs/newsfragments/+schema-nest-1.6.security.md", "counts as 1 more level"),
    ("docs/newsfragments/+schema-nest-1.6.security.md", "64 empty JSON objects decode, and 65 fail"),
    ("docs/newsfragments/+schema-nest-1.6.security.md", "A leaf inside 63 groups decodes"),
    ("docs/newsfragments/+schema-nest-1.6.security.md", "the struct that references it"),
    ("docs/newsfragments/+schema-nest-1.6.security.md", "34 Hold JSON rows for a nested group follow Cap'n Proto 1.6.1 and are larger than the Cap'n Proto 1.4.0 bytes"),
    ("docs/orgmode/reference.org", "json: ?v?:1"),
    ("docs/orgmode/reference.org", "A length of 0 returns =CAPNP_OK="),
    ("docs/orgmode/reference.org", "Lengths 1 through 7 return =CAPNP_ERR_FRAMING="),
    ("docs/orgmode/reference.org", "9 zero bytes return =CAPNP_OK="),
    ("docs/orgmode/reference.org", "An =nsegs= of 0 returns =CAPNP_ERR_FRAMING="),
    ("docs/orgmode/reference.org", "A host name of 64 bytes or longer"),
    ("docs/orgmode/reference.org", "past the data section returns =CAPNP_OK="),
    ("docs/orgmode/parity.org", "8388606"),
    ("docs/orgmode/parity.org", "8388605"),
    ("docs/orgmode/parity.org", "8388603"),
    ("docs/orgmode/parity.org", "8388601"),
    ("docs/orgmode/parity.org", "Length 8388603 returns =CAPNP_ERR_TRAVERSAL="),
    (
        "docs/orgmode/parity.org",
        "A double-far zero-size composite of 8388602 elements returns =CAPNP_ERR_TRAVERSAL=",
    ),
    (
        "docs/orgmode/parity.org",
        "A double-far body of 43 words returns =CAPNP_ERR_TRAVERSAL=",
    ),
    (
        "docs/orgmode/parity.org",
        "Length 46 returns 0 from =capnp_canonicalize=. The bytes are =00000000000001000100000070010000=",
    ),
    ("docs/orgmode/parity.org", "360 elements"),
    ("docs/orgmode/parity.org", "368 elements"),
    ("docs/orgmode/parity.org", "344 elements"),
    ("docs/orgmode/parity.org", "Length 46"),
    ("docs/orgmode/parity.org", "traversal_left"),
    (
        "docs/orgmode/parity.org",
        "The bytes are =01000000f0ffff03=. C++ 1.4.0 =MessageBuilder::setRoot= of an =AnyPointer= copy writes those bytes.",
    ),
    (
        "docs/orgmode/parity.org",
        "A root =List(Void)= of length 8388607 returns =CAPNP_ERR_TRAVERSAL=. =MessageBuilder::setRoot= of an =AnyPointer= copy throws =Exceeded message traversal limit=. =AnyStruct::canonicalize= throws that schema mismatch.",
    ),
    (
        "docs/orgmode/parity.org",
        "The bytes are =0100000007000000f4ffff0100000000=. =MessageBuilder::setRoot= of an =AnyPointer= copy writes those bytes.",
    ),
    (
        "docs/orgmode/parity.org",
        "A root zero-size composite of 8388606 elements returns =CAPNP_ERR_TRAVERSAL=. =MessageBuilder::setRoot= of an =AnyPointer= copy throws =Exceeded message traversal limit=.",
    ),
    ("docs/orgmode/parity.org", "pointerwas expected"),
    ("docs/orgmode/parity.org", "MessageReader::isCanonical"),
    ("docs/orgmode/parity.org", "MessageBuilder::setRoot"),
    ("docs/orgmode/parity.org", "add(20, 22)"),
    ("docs/orgmode/guide.org", "interop/rpc_peer_server.c++"),
    ("README.md", "1 data word and 1 pointer word"),
    ("docs/orgmode/guide.org", "use 2 of those words"),
    ("docs/orgmode/guide.org", "at byte 4 of 1 data word"),
    ("docs/orgmode/guide.org", "adds defaults and a union"),
    ("docs/orgmode/parity.org", "StructBuilder::setDataField"),
    ("docs/orgmode/guide.org", "000000000000020000000000000000000100000018000000"),
    ("docs/orgmode/guide.org", "Trailing null pointer slots are truncated"),
    (
        "docs/orgmode/guide.org",
        "charges the struct data words and pointer words.",
    ),
    ("docs/orgmode/reference.org", "000000000000020000000000000000000100000018000000"),
    ("docs/orgmode/reference.org", "Trailing null pointer slots are truncated"),
    ("docs/orgmode/reference.org", "A chain of 64 objects with that leaf"),
    ("docs/orgmode/parity.org", "000000000100010000000000000000000100000007000000f0ffff0100000000"),
    ("docs/orgmode/parity.org", "2752 elements"),
    ("docs/orgmode/parity.org", "near zero-size composite of 45 elements"),
    ("docs/orgmode/guide.org", "00000000000001000100000007000000f0ffff0100000000"),
    ("docs/orgmode/guide.org", "Return nil or 0 to answer the call."),
    ("docs/orgmode/guide.org", "Every Janet type other than number answers the call."),
    (
        "docs/orgmode/guide.org",
        "A Janet number other than 0 makes the dispatch return -1.",
    ),
    (
        "docs/orgmode/guide.org",
        "With no earlier =capnp/rpc-fail=, the exception reason is =method failed=.",
    ),
    ("docs/orgmode/guide.org", "=(int/s64 1)= and =(int/u64 1)= answer the call."),
    (
        "docs/orgmode/guide.org",
        "0 after =capnp/rpc-fail= answers the call and leaves that exception unsent.",
    ),
    (
        "docs/orgmode/guide.org",
        "nil after =capnp/rpc-fail= from this handler answers the call.",
    ),
    (
        "docs/orgmode/guide.org",
        "=capnp/rpc-fail= returns true from the handler and from the restorer when type is from 0 through 65535.",
    ),
    (
        "docs/orgmode/guide.org",
        "A negative type returns false from those calls and changes nothing.",
    ),
    (
        "docs/orgmode/guide.org",
        "A type above 65535 returns false from those calls and changes nothing.",
    ),
    (
        "docs/orgmode/guide.org",
        "It returns false outside those calls and changes nothing.",
    ),
    (
        "docs/orgmode/guide.org",
        "=capnp/rpc-fail= returns false from the fill function passed to =capnp/rpc-call= when that fill runs outside the handler and the restorer.",
    ),
    (
        "docs/orgmode/guide.org",
        "=capnp/rpc-fail= returns true when that fill runs inside the handler or the restorer.",
    ),
    (
        "docs/orgmode/guide.org",
        "The type for that true result is 0 through 65535.",
    ),
    (
        "docs/orgmode/guide.org",
        "A negative type returns false from that fill and changes nothing.",
    ),
    (
        "docs/orgmode/guide.org",
        "A type above 65535 returns false from that fill and changes nothing.",
    ),
    (
        "docs/orgmode/guide.org",
        "The Janet return value of that fill function is discarded.",
    ),
    (
        "docs/orgmode/guide.org",
        "The C fill callback returns 0 when the Janet call succeeds.",
    ),
    ("docs/orgmode/guide.org", "The struct closes when the fill function returns."),
    ("docs/orgmode/guide.org", "capnp/builder: value is no longer valid"),
    (
        "docs/orgmode/guide.org",
        "The caller owns the server pointer and keeps it alive.",
    ),
    ("docs/orgmode/guide.org", "=capnp_rpc_free= leaves that pointer stored."),
    ("docs/orgmode/guide.org", "=object-id= is a copy of the Bootstrap text."),
    ("docs/orgmode/guide.org", "You may keep that copy."),
    ("docs/orgmode/guide.org", "=capnp/rpc-fail=, then nil, sends that exception."),
    (
        "docs/orgmode/reference.org",
        "The caller keeps =server= alive.",
    ),
    (
        "docs/orgmode/reference.org",
        "=capnp_rpc_free= leaves that pointer stored.",
    ),
    (
        "docs/orgmode/reference.org",
        "=capnp_rpc_free= leaves the bootstrap pointer stored.",
    ),
    (
        "docs/orgmode/reference.org",
        "The stored pointer remains when 0 exports are in use.",
    ),
    (
        "docs/orgmode/reference.org",
        "A later use of that struct panics with =capnp/builder: value is no longer valid=.",
    ),
    (
        "docs/orgmode/reference.org",
        "return a Janet number other than 0 to send that exception.",
    ),
    (
        "docs/orgmode/reference.org",
        "=capnp/rpc-fail= and then nil sends that",
    ),
    (
        "docs/orgmode/reference.org",
        "=params= is a copy of the call parameters and you may keep it.",
    ),
    (
        "docs/orgmode/reference.org",
        "You allocate the result with =capnp/alloc-struct=.",
    ),
    (
        "docs/orgmode/reference.org",
        "The slot closes when the handler returns.",
    ),
    (
        "docs/orgmode/reference.org",
        "A later use of that slot panics with =capnp/builder: value is no longer valid=.",
    ),
    (
        "docs/orgmode/reference.org",
        "A struct allocated from that slot panics with the same string.",
    ),
    (
        "docs/orgmode/reference.org",
        "The id is a copy of the Bootstrap text.",
    ),
    (
        "docs/orgmode/reference.org",
        "You may keep that copy.",
    ),
    (
        "docs/orgmode/reference.org",
        "Returns true from that handler and from the restorer when type is from 0 through 65535.",
    ),
    (
        "docs/orgmode/reference.org",
        "A negative type returns false from those calls and changes nothing.",
    ),
    (
        "docs/orgmode/reference.org",
        "A type above 65535 returns false from those calls and changes nothing.",
    ),
    (
        "docs/orgmode/reference.org",
        "Returns false outside those calls and changes nothing.",
    ),
    (
        "docs/orgmode/reference.org",
        "=capnp/rpc-fail= returns false from the fill function passed to =capnp/rpc-call= when that fill runs outside the handler and the restorer.",
    ),
    (
        "docs/orgmode/reference.org",
        "=capnp/rpc-fail= returns true when that fill runs inside the handler or the restorer.",
    ),
    (
        "docs/orgmode/reference.org",
        "The type for that true result is 0 through 65535.",
    ),
    (
        "docs/orgmode/reference.org",
        "A negative type returns false from that fill and changes nothing.",
    ),
    (
        "docs/orgmode/reference.org",
        "A type above 65535 returns false from that fill and changes nothing.",
    ),
    (
        "docs/orgmode/reference.org",
        "The Janet return value of that fill function is discarded.",
    ),
    (
        "docs/orgmode/reference.org",
        "The C fill callback returns 0 when the Janet call succeeds.",
    ),
    (
        "docs/orgmode/reference.org",
        "Returns 0 during a dispatch and during a restorer call when 3 conditions hold.",
    ),
    (
        "docs/orgmode/reference.org",
        "The reason is non-null.",
    ),
    (
        "docs/orgmode/reference.org",
        "The type is in 0 through 65535.",
    ),
    (
        "docs/orgmode/reference.org",
        "The copy succeeds.",
    ),
    (
        "docs/orgmode/reference.org",
        "A failed copy returns -1.",
    ),
    (
        "docs/orgmode/reference.org",
        "Outside a dispatch and outside a restorer the return is -1.",
    ),
    (
        "docs/orgmode/reference.org",
        "A null reason returns -1.",
    ),
    (
        "docs/orgmode/reference.org",
        "A type outside that range returns -1.",
    ),
    (
        "docs/orgmode/reference.org",
        "=reason= is a =malloc= string.",
    ),
    (
        "docs/orgmode/reference.org",
        "A 0 return stores that string as the recorded exception.",
    ),
    (
        "docs/orgmode/reference.org",
        "That stored string is freed later.",
    ),
    (
        "docs/orgmode/reference.org",
        "A -1 return frees a non-null =reason= before the call returns.",
    ),
    (
        "docs/orgmode/reference.org",
        "A -1 return leaves an earlier recorded exception in place.",
    ),
    (
        "docs/orgmode/reference.org",
        "Returns 0 during a dispatch and during a restorer call when 2 conditions hold.",
    ),
    (
        "docs/orgmode/reference.org",
        "The image file holds the symbol.",
    ),
    (
        "docs/orgmode/reference.org",
        "The host registration supplies the cfunction at unmarshal.",
    ),
    (
        "docs/orgmode/reference.org",
        "=capnp_janet_register= leaves those cfunctions out of the =.jimage=.",
    ),
    (
        "docs/orgmode/reference.org",
        "=capnp_rpc_fail= during the call answers with that exception when the callback returns a null server.",
    ),
    (
        "docs/orgmode/reference.org",
        "A returned server leaves that exception unsent.",
    ),
    (
        "docs/orgmode/architecture.org",
        "A segment opened for the object and its 1-word pad adds its capacity to that sum.",
    ),
    (
        "docs/orgmode/architecture.org",
        "The double-far object segment and the pad segment leave that sum unchanged.",
    ),
    ("docs/orgmode/architecture.org", "which is =2^29 - 1=."),
    (
        "docs/orgmode/architecture.org",
        "=(import capnp)= and then =janet -c= panics with =no registry value and cannot marshal=.",
    ),
    (
        "docs/orgmode/install.org",
        "Ubuntu's package meson 1.3.2-1ubuntu1 and the PyPI package meson 1.12.1 remove the build =$ORIGIN/= entry on install.",
    ),
    (
        "docs/orgmode/install.org",
        "With gcc 13.3.0, that install has no =RPATH= and no =RUNPATH=.",
    ),
    (
        "docs/orgmode/install.org",
        "With conda-forge gcc 15.3.0, that install keeps =RPATH= as the pixi =lib= directory.",
    ),
    (
        "docs/orgmode/install.org",
        "conda-forge gcc 15.3.0 stores =RPATH= as =$ORIGIN/= plus the pixi =lib= directory on the build-tree program.",
    ),
    (
        "docs/orgmode/install.org",
        "The conda-forge package =meson-1.12.1-pyh5ded981_0= skips that rewrite when =install_rpath= is empty.",
    ),
    (
        "docs/orgmode/install.org",
        "The install log says =Skipping RPATH fixing=.",
    ),
    (
        "docs/orgmode/install.org",
        "gcc 13.3.0 stores =RUNPATH= as =$ORIGIN/= on the build-tree program.",
    ),
    (
        "docs/orgmode/guide.org",
        "A Return with =noFinishNeeded= drops the local copy and sends no frame.",
    ),
    (
        "docs/orgmode/guide.org",
        "=examples/rpc_adder.janet= returns a struct with 0 capabilities, so that Return sets =noFinishNeeded=.",
    ),
    (
        "docs/orgmode/guide.org",
        "A call that is still unanswered sends 1 Finish frame.",
    ),
    (
        "docs/orgmode/guide.org",
        "A call that failed sends 1 Finish frame.",
    ),
    (
        "docs/orgmode/guide.org",
        "=capnp_rpc_stream_finish= returns without waiting for another peer message.",
    ),
    (
        "docs/orgmode/guide.org",
        "=capnp/rpc-failed?= returns whether the question failed.",
    ),
    (
        "docs/orgmode/reference.org",
        "A Return with =noFinishNeeded= drops the local copy and sends no frame.",
    ),
    (
        "docs/orgmode/reference.org",
        "Either outcome makes this function return =CAPNP_ERR_ARG=.",
    ),
    (
        "docs/orgmode/reference.org",
        "The Janet call panics with =capnp/rpc-stream-finish: a call failed=.",
    ),
    ("docs/orgmode/wire.org", "whole number of words"),
    ("README.md", "capnp_message_t message = {0}"),
    ("README.md", "`List(Void)` upgrades to empty structs"),
    (
        "docs/orgmode/tutorial.org",
        "=(import capnp)= and then =janet -c= panics with =no registry value and cannot marshal=.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The name =make-image-dict= is the =:value= table of the =make-image-dict= binding.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "=make-image= keeps the table captured when =make-image= was defined.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "=make-image= panics with that string when 2 conditions hold.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The marshaled value contains 1 of those cfunctions.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "That captured table does not map that cfunction to a symbol.",
    ),
    (
        "docs/newsfragments/+make-image-symbol.dev.md",
        "janet -c panics and writes no image when 2 conditions hold.",
    ),
    (
        "docs/newsfragments/+make-image-symbol.dev.md",
        "The marshaled value contains that cfunction.",
    ),
    (
        "docs/newsfragments/+make-image-symbol.dev.md",
        "That captured table does not map that cfunction to a symbol.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "Replacing the =:value= entry leaves =make-image= on that captured table.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The name reads the current =:value= entry.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "Put each cfunction into that captured table with its symbol as the value before =make-image=.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "It records a native =capnp/*= cfunction as a symbol only when 2 conditions hold.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "That captured table maps the cfunction to a symbol.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The marshaled value contains that cfunction.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The image contains that mapped symbol.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The name =load-image-dict= is the =:value= table of the =load-image-dict= binding.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "=load-image= keeps the table captured when =load-image= was defined.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "That captured table starts as that =:value= entry.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "Replacing the =:value= entry leaves =load-image= on that captured table.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "=(unmarshal image load-image-dict)= reads the current =:value= entry.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "A put on the =make-image-dict= binding leaves the =:value= table unchanged.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "A missing registry entry unmarshals as nil.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "=capnp_janet_lookup_into= on that captured table binds the call.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "=capnp_janet_lookup_into= on the =load-image-dict= binding stores each cfunction on the binding and leaves the =:value= table unchanged.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "=(unmarshal image (env-lookup env))= binds the call after =capnp_janet_register=.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The [[file:reference.org][reference]] lists =capnp_janet_register=, =capnp_janet_env=, and =capnp_janet_lookup_into=.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "Those 3 calls are under Janet registration.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "A scalar, enum, text, data, or struct field gets a reader and a builder.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "An interface field gets 0 readers and 0 builders.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "A union adds a selector.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "A group adds an initializer.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "A scalar default is an argument on its reader.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "A list of a scalar, an enum, text, a struct, or a list adds a helper.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "A list of an interface adds 1 reader and 0 builders.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "An interface declared in the requested file adds that interface id.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "1 walk enters at most 64 interfaces.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "Entering an interface reads that interface's methods.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The walk starts at the interface declared in the requested file.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The walk then enters superclasses depth first, in direct superclass list order.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The walk enters each interface at most 1 time.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The walk stops after 64 interfaces have been entered.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The methods table is added when that walk reads a method.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "The direct superclass ids are added when that interface declares a superclass.",
    ),
    (
        "docs/orgmode/tutorial.org",
        "That file has 0 interface forms.",
    ),
    (
        "docs/orgmode/parity.org",
        "34 Hold JSON rows for a nested group follow Cap'n Proto 1.6.1 and are larger than the Cap'n Proto 1.4.0 bytes",
    ),
)


def flat(text):
    return " ".join(text.split())


# Janet names are hyphenated, so a regex word boundary splits
# capnp/init-struct from capnp/init-struct-list in the wrong place.
# The name ends where the next character is outside this set.
def janet_mentioned(doc, name):
    return (
        re.search(
            r"(?<![A-Za-z0-9-])capnp/%s(?![A-Za-z0-9-])" % re.escape(name),
            doc,
        )
        is not None
    )


def c_strings(data):
    found = []
    cur = bytearray()
    for byte in data:
        if 32 <= byte < 127:
            cur.append(byte)
            continue
        if len(cur) >= 4:
            found.append(bytes(cur))
        cur.clear()
    if len(cur) >= 4:
        found.append(bytes(cur))
    return found


def fixture_problems():
    path = ROOT / "test" / "fixtures" / "doc-bounds" / "node-request.bin"
    problems = []
    if not path.is_file():
        return ["missing %s" % path]
    data = path.read_bytes()
    relative = b"test/fixtures/doc-bounds/node.capnp"
    if relative not in data:
        problems.append("fixture display name lost the relative path")
    for item in c_strings(data):
        if (
            item.startswith(b"/")
            or b"agent/" in item
            or b"/home" in item
            or b"/workspace" in item
        ):
            problems.append(
                "fixture display name contains an absolute path: %s" % item.decode()
            )
    return problems


def readme_goal_problems(text):
    problems = []
    start = text.find("**Explicit non-goals")
    if start < 0:
        return ["README.md is missing the non-goals heading"]
    end = text.find("\nTests:", start)
    section = text[start:] if end < 0 else text[start:end]
    if "List(Void)" in section:
        problems.append(
            "README non-goals list includes List(Void), which does not refuse"
        )
    if "CAPNP_ERR_KIND" not in section:
        problems.append("README non-goals list has no CAPNP_ERR_KIND refusal")
    return problems


# The peer's member declarations name the vat-network type and the RPC
# system type. A 1.4.0 include tree, when one is present, is where the
# class spellings are read. The docs have to carry both names.
PEER_TYPE_PAGES = (
    "docs/orgmode/parity.org",
    "docs/orgmode/guide.org",
    "interop/README.md",
    "docs/source/llms-full.txt",
)

CAPNP_14_INCLUDES = (
    "/tmp/capnp-1.4.0/include",
    "/tmp/capnproto-1.4.0/c++/src",
    "/opt/capnp-1.4.0/include",
    "/usr/local/include",
)


def peer_type_names():
    path = ROOT / "interop" / "rpc_peer_server.c++"
    text = path.read_text()
    network = None
    rpc = None
    for line in text.splitlines():
        match = re.search(
            r"\bcapnp::([A-Za-z_][A-Za-z0-9_]*)\s+network\s*;", line
        )
        if match:
            network = match.group(1)
        if re.search(r"\brpc\s*;", line):
            match = re.search(
                r"\bcapnp::([A-Za-z_][A-Za-z0-9_]*)\s*<", line
            )
            if match:
                rpc = match.group(1)
    if not network or not rpc:
        raise SystemExit("could not read peer types from %s" % path)
    return network, rpc


def capnp_14_include():
    roots = []
    env = os.environ.get("CAPNP_1_4_INCLUDE", "")
    if env:
        roots.append(pathlib.Path(env))
    roots.extend(pathlib.Path(item) for item in CAPNP_14_INCLUDES)
    for root in roots:
        for common in (root / "capnp" / "common.h", root / "common.h"):
            if not common.is_file():
                continue
            text = common.read_text(errors="replace")
            major = re.search(r"#define\s+CAPNP_VERSION_MAJOR\s+1\b", text)
            minor = re.search(r"#define\s+CAPNP_VERSION_MINOR\s+4\b", text)
            if major and minor:
                return common.parent
    return None


def header_class_spellings(names):
    include = capnp_14_include()
    if include is None:
        return None
    spellings = {}
    for path in sorted(include.glob("*.h")):
        text = path.read_text(errors="replace")
        for match in re.finditer(r"\bclass\s+([A-Za-z_][A-Za-z0-9_]*)\b", text):
            spellings.setdefault(match.group(1), match.group(1))
    resolved = []
    for name in names:
        spelling = spellings.get(name)
        if spelling is None:
            raise SystemExit(
                "Cap'n Proto 1.4.0 headers do not declare class %s" % name
            )
        resolved.append(spelling)
    return tuple(resolved)


def documented_peer_types():
    peer = peer_type_names()
    headers = header_class_spellings(peer)
    if headers is not None:
        return headers
    return peer


def peer_claim_problems(texts):
    problems = []
    names = documented_peer_types()
    for path in PEER_TYPE_PAGES:
        text = flat(texts.get(path, ""))
        for name in names:
            if name not in text:
                problems.append("%s is missing %r" % (path, name))
    return problems


def example_paths():
    if len(sys.argv) == 1:
        build = ROOT / "build"
        return build / "hello", build / "wire_tour"
    if len(sys.argv) != 3:
        raise SystemExit("usage: check_doc_api.py [hello wire_tour]")
    return pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])


def run_example(path):
    if not path.is_file():
        return "", "missing example program %s" % path
    proc = subprocess.run(
        [str(path)],
        cwd=str(ROOT),
        capture_output=True,
        text=True,
        timeout=30,
        check=False,
    )
    if proc.returncode != 0:
        return proc.stdout, "%s exited %d" % (path.name, proc.returncode)
    return proc.stdout, None


def number_word(token):
    names = {
        "one": 1,
        "two": 2,
        "three": 3,
        "four": 4,
        "five": 5,
        "six": 6,
        "seven": 7,
        "eight": 8,
        "nine": 9,
    }
    if token.isdigit():
        return int(token)
    return names.get(token.lower())


def printed_number(text, key):
    match = re.search(r"(?<![A-Za-z0-9-])%s=(\d+)\b" % re.escape(key), text)
    if not match:
        return None
    return int(match.group(1))


def compare_print(problems, label, text, key, token):
    want = number_word(token)
    got = printed_number(text, key)
    if want is None:
        problems.append("%s guide token %r has no word count" % (label, token))
    elif got is None:
        problems.append("%s printed no %s" % (label, key))
    elif got != want:
        problems.append(
            "%s guide %s is %d and the example printed %d" % (label, key, want, got)
        )


def layout_problems(texts):
    problems = []
    guide = flat(texts.get("docs/orgmode/guide.org", ""))
    hello = re.search(
        r"examples/hello\.c\b.*?struct has (\w+) data word and (\w+) pointer word",
        guide,
    )
    wire = re.search(
        r"examples/wire_tour\.c\b.*?starts with a (\w+)-word first segment\."
        r".*?use (\w+) of those words\."
        r".*?child is (\w+) data words",
        guide,
    )
    hello_bin, wire_bin = example_paths()
    hello_out, hello_err = run_example(hello_bin)
    wire_out, wire_err = run_example(wire_bin)
    if hello_err:
        problems.append(hello_err)
    if wire_err:
        problems.append(wire_err)
    if hello is None:
        problems.append("guide has no hello.c word counts")
    elif hello_err is None:
        compare_print(problems, "hello", hello_out, "data-words", hello.group(1))
        compare_print(problems, "hello", hello_out, "pointer-words", hello.group(2))
    if wire is None:
        problems.append("guide has no wire_tour.c word counts")
    elif wire_err is None:
        compare_print(
            problems, "wire_tour", wire_out, "first-segment-words", wire.group(1)
        )
        compare_print(problems, "wire_tour", wire_out, "used-words", wire.group(2))
        compare_print(problems, "wire_tour", wire_out, "child-data-words", wire.group(3))
    return problems


# The news fragment uses this sentence for the record and for the panic.
REQUIRED_COPIES = (
    (
        "docs/newsfragments/+make-image-symbol.dev.md",
        "The marshaled value contains that cfunction.",
        2,
    ),
)


def claim_problems(texts):
    problems = []
    for path, text in texts.items():
        text = flat(text)
        for phrase in FORBIDDEN:
            if flat(phrase) in text:
                problems.append("%s still says %r" % (path, phrase))
    for path, phrase in REQUIRED:
        text = flat(texts.get(path, ""))
        if flat(phrase) not in text:
            problems.append("%s is missing %r" % (path, phrase))
    for path, phrase, count in REQUIRED_COPIES:
        text = flat(texts.get(path, ""))
        found = text.count(flat(phrase))
        if found < count:
            problems.append(
                "%s has %d of %d copies of %r" % (path, found, count, phrase)
            )
    problems.extend(peer_claim_problems(texts))
    return problems


def main():
    if not REFERENCE.is_file():
        print("missing", REFERENCE, file=sys.stderr)
        return 1
    texts = {}
    for rel in CLAIM_FILES:
        path = ROOT / rel
        if path.is_file():
            texts[rel] = path.read_text()
    problems = claim_problems(texts)
    problems.extend(layout_problems(texts))
    problems.extend(fixture_problems())
    problems.extend(readme_goal_problems(texts.get("README.md", "")))
    if problems:
        print("doc claims failed:")
        for problem in problems:
            print(" ", problem)
        return 1
    doc = REFERENCE.read_text()
    missing = []
    for name in c_names():
        if not re.search(r"\b%s\b" % re.escape(name), doc):
            missing.append(name)
    for name in janet_names():
        if not janet_mentioned(doc, name):
            missing.append("capnp/" + name)
    # Removing the exact capnp/init-struct mentions must fail this check.
    # capnp/init-struct-list still contains that string as a prefix.
    stripped = re.sub(
        r"(?<![A-Za-z0-9-])capnp/init-struct(?![A-Za-z0-9-])",
        "capnp/removed-name",
        doc,
    )
    if janet_mentioned(stripped, "init-struct"):
        print(
            "capnp/init-struct still matches after its own mentions are removed"
        )
        return 1
    for name in method_names():
        if "=%s=" % name not in doc:
            missing.append("method %s" % name)
    if missing:
        print("API reference is missing %d names:" % len(missing))
        for name in missing:
            print(" ", name)
        return 1
    print(
        "doc api: %d C names, %d Janet names, %d methods"
        % (len(c_names()), len(janet_names()), len(method_names()))
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
