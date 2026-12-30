/* A host that calls capnp/rpc-handle holds Janet values in C frames that
 * Janet's collector does not scan, including the connection. A restorer
 * that throws must leave those values alive. */
#define CAPNP_JANET_WITH_JANET 1
#include <capnp-janet/capnp_janet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *read_fixture(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  uint8_t *buf;
  long sz;
  if (!f) {
    fprintf(stderr, "open %s failed\n", path);
    return NULL;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return NULL;
  }
  sz = ftell(f);
  if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return NULL;
  }
  buf = (uint8_t *)malloc((size_t)sz);
  if (!buf) {
    fclose(f);
    return NULL;
  }
  if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    free(buf);
    fclose(f);
    return NULL;
  }
  fclose(f);
  *out_len = (size_t)sz;
  return buf;
}

static void check_pcall(Janet fn, int32_t argc, const Janet *argv, Janet *out,
                        const char *what) {
  JanetFiber *fib = NULL;
  JanetSignal sig = janet_pcall(janet_unwrap_function(fn), argc, argv, out, &fib);
  if (sig != JANET_SIGNAL_OK) {
    fprintf(stderr, "%s failed (sig=%d)\n", what, (int)sig);
    exit(1);
  }
}

static void run_case(JanetTable *env, const uint8_t *boot, size_t boot_len,
                     const char *restorer_src, const char *expected_reason) {
  Janet setup_fn = janet_wrap_nil();
  Janet handle_fn = janet_wrap_nil();
  Janet reason_fn = janet_wrap_nil();
  Janet conn = janet_wrap_nil();
  Janet boot_val = janet_wrap_nil();
  Janet out = janet_wrap_nil();
  JanetTable *sentinel = NULL;
  const uint8_t *sentinel_str = NULL;
  Janet args[2];
  char src[512];

  snprintf(src, sizeof src,
           "(fn [] (def c (capnp/rpc-connect)) "
           "(capnp/rpc-restore c %s) c)",
           restorer_src);
  if (janet_dostring(env, src, "setup", &setup_fn) != 0 ||
      !janet_checktype(setup_fn, JANET_FUNCTION)) {
    fprintf(stderr, "compile setup failed\n");
    exit(1);
  }
  if (janet_dostring(env, "(fn [c b] (capnp/rpc-handle c b))", "handle",
                     &handle_fn) != 0) {
    fprintf(stderr, "compile handle failed\n");
    exit(1);
  }
  if (janet_dostring(
          env,
          "(fn [c] "
          "  (def frames (capnp/rpc-flush c)) "
          "  (assert (= 1 (length frames))) "
          "  (def root (capnp/root (capnp/message-from-buffer (frames 0)))) "
          "  (def ret (capnp/getp root 0)) "
          "  (assert (= 1 (capnp/get-u16 ret 6 0))) "
          "  (capnp/get-text (capnp/getp ret 0) 0))",
          "reason", &reason_fn) != 0) {
    fprintf(stderr, "compile reason failed\n");
    exit(1);
  }

  /* conn, boot_val and sentinel live only on the C stack across janet_pcall,
   * while capnp_rpc_handle writes the Return frame into conn. */
  check_pcall(setup_fn, 0, NULL, &conn, "setup");
  boot_val = janet_stringv(boot, (int32_t)boot_len);
  sentinel = janet_table(4);
  sentinel_str = janet_cstring("still-alive-across-restore-error");
  janet_table_put(sentinel, janet_ckeywordv("marker"),
                  janet_wrap_string(sentinel_str));

  args[0] = conn;
  args[1] = boot_val;
  check_pcall(handle_fn, 2, args, &out, "rpc-handle");

  {
    Janet got = janet_table_get(sentinel, janet_ckeywordv("marker"));
    if (!janet_checktype(got, JANET_STRING) ||
        strcmp((const char *)janet_unwrap_string(got),
               "still-alive-across-restore-error") != 0) {
      fprintf(stderr, "sentinel corrupted\n");
      exit(1);
    }
  }

  args[0] = conn;
  check_pcall(reason_fn, 1, args, &out, "read-reason");
  if (!janet_checktype(out, JANET_STRING) ||
      strcmp((const char *)janet_unwrap_string(out), expected_reason) != 0) {
    fprintf(stderr, "unexpected reason: %s (want %s)\n",
            janet_checktype(out, JANET_STRING)
                ? (const char *)janet_unwrap_string(out)
                : "<non-string>",
            expected_reason);
    exit(1);
  }
}

static Janet cfun_host_direct(int32_t argc, Janet *argv) {
  Janet env_val;
  JanetTable *env;
  Janet connect_fn, restore_fn, handle_fn, flush_fn;
  Janet conn, restorer, boot_val, frames;
  Janet call_args[2];
  janet_fixarity(argc, 3);
  env_val = argv[0];
  restorer = argv[1];
  boot_val = argv[2];
  env = janet_unwrap_table(env_val);
  if (janet_resolve(env, janet_csymbol("capnp/rpc-connect"), &connect_fn) !=
          JANET_BINDING_DEF ||
      janet_resolve(env, janet_csymbol("capnp/rpc-restore"), &restore_fn) !=
          JANET_BINDING_DEF ||
      janet_resolve(env, janet_csymbol("capnp/rpc-handle"), &handle_fn) !=
          JANET_BINDING_DEF ||
      janet_resolve(env, janet_csymbol("capnp/rpc-flush"), &flush_fn) !=
          JANET_BINDING_DEF) {
    janet_panic("missing capnp rpc bindings");
  }
  /* conn lives only in this C frame while capnp/rpc-handle calls the
   * restorer that throws. */
  conn = janet_unwrap_cfunction(connect_fn)(0, NULL);
  call_args[0] = conn;
  call_args[1] = restorer;
  janet_unwrap_cfunction(restore_fn)(2, call_args);
  call_args[0] = conn;
  call_args[1] = boot_val;
  janet_unwrap_cfunction(handle_fn)(2, call_args);
  call_args[0] = conn;
  frames = janet_unwrap_cfunction(flush_fn)(1, call_args);
  return frames;
}

int main(int argc, char **argv) {
  const char *fixture =
      argc > 1 ? argv[1] : "test/fixtures/rpc-bootstrap-named.bin";
  size_t boot_len = 0;
  uint8_t *boot = read_fixture(fixture, &boot_len);
  JanetTable *env;
  if (!boot)
    return 1;

  janet_init();
  env = janet_core_env(NULL);
  janet_gcroot(janet_wrap_table(env));
  capnp_janet_register(env);

  run_case(env, boot, boot_len, "(fn [_] (error \"boom\"))", "boom");
  run_case(env, boot, boot_len, "(fn [_] (error [1 2 3]))", "(1 2 3)");
  run_case(env, boot, boot_len, "(fn [_] (error @{:k (fn [] 1)}))",
           "could not print error");

  /* A CFunction inside a fiber holds conn only in a C local. */
  {
    Janet fn = janet_wrap_nil();
    Janet out = janet_wrap_nil();
    Janet args[2];
    janet_def(env, "host-direct", janet_wrap_cfunction(cfun_host_direct), NULL);
    if (janet_dostring(
            env,
            "(fn [e b] "
            "  (def frames (host-direct e (fn [_] (error \"direct\")) b)) "
            "  (assert (= 1 (length frames))) "
            "  (def root (capnp/root (capnp/message-from-buffer (frames 0)))) "
            "  (def ret (capnp/getp root 0)) "
            "  (assert (= 1 (capnp/get-u16 ret 6 0))) "
            "  (capnp/get-text (capnp/getp ret 0) 0))",
            "host-direct-check", &fn) != 0) {
      fprintf(stderr, "compile host-direct-check failed\n");
      return 1;
    }
    args[0] = janet_wrap_table(env);
    args[1] = janet_stringv(boot, (int32_t)boot_len);
    check_pcall(fn, 2, args, &out, "host-direct");
    if (!janet_checktype(out, JANET_STRING) ||
        strcmp((const char *)janet_unwrap_string(out), "direct") != 0) {
      fprintf(stderr, "host-direct unexpected reason\n");
      return 1;
    }
  }

  if (janet_dostring(env, "(gccollect)", "gc", NULL) != 0) {
    fprintf(stderr, "gccollect failed\n");
    return 1;
  }
  janet_gcunroot(janet_wrap_table(env));
  janet_deinit();
  free(boot);
  puts("ok rpc restore gc");
  return 0;
}
