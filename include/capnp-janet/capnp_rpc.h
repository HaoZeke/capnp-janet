/* Two-party Cap'n Proto RPC vat.
 *
 * Answers the level 1 messages a peer sends to a capability this vat
 * hosts, and the level 2 persistence hooks. Provide, Accept, and Join
 * are answered with an Unimplemented message that echoes the message
 * received, as Cap'n Proto C++ 1.6.1 does. schema/rpc-threeparty.capnp
 * names a third vat for descriptors rpc-twoparty.capnp leaves empty.
 *
 * A connection is around a megabyte: the answer and question tables hold
 * their replies inline. That is the whole default thread stack on
 * Windows, so put one on the heap or in static storage rather than
 * declaring it as a local.
 *
 * The vat owns no transport. A caller feeds it whole framed messages and
 * receives whole framed messages back through the send callback, so it
 * works the same over a socket or a harness in one process.
 *
 * rpc.capnp is read and written by field offset here rather than through
 * generated code: capnpc-janet emits Janet, and the handful of RPC
 * message shapes are small enough that the offsets stay checkable
 * against the schema comments beside them.
 */

#ifndef CAPNP_JANET_RPC_H
#define CAPNP_JANET_RPC_H

#include <capnp-janet/capnp_builder.h>
#include <capnp-janet/capnp_message.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAPNP_RPC_MAX_EXPORTS 64
#define CAPNP_RPC_MAX_ANSWERS 64
#define CAPNP_RPC_MAX_ANSWER_BYTES 8192
#define CAPNP_RPC_MAX_QUESTIONS 64
#define CAPNP_RPC_MAX_PROVISIONS 32
#define CAPNP_RPC_MAX_INTRODUCTIONS 8
/* Long enough for a hostname; a longer one is refused, not truncated. */
#define CAPNP_RPC_MAX_HOST 64
#define CAPNP_RPC_MAX_JOINS 8
/* Capabilities one method may put in its results. */
#define CAPNP_RPC_MAX_RESULT_CAPS 16
/* Question ids one stream object can remember. The byte budget is
 * separate and defaults to 65536. */
#define CAPNP_RPC_STREAM_MAX_WINDOW 64
#define CAPNP_RPC_MAX_JOIN_PARTS 16

/* rpc.capnp Message union tags. */
enum {
  CAPNP_RPC_MSG_UNIMPLEMENTED = 0,
  CAPNP_RPC_MSG_ABORT = 1,
  CAPNP_RPC_MSG_CALL = 2,
  CAPNP_RPC_MSG_RETURN = 3,
  CAPNP_RPC_MSG_FINISH = 4,
  CAPNP_RPC_MSG_RESOLVE = 5,
  CAPNP_RPC_MSG_RELEASE = 6,
  CAPNP_RPC_MSG_BOOTSTRAP = 8,
  CAPNP_RPC_MSG_PROVIDE = 10,
  CAPNP_RPC_MSG_ACCEPT = 11,
  CAPNP_RPC_MSG_JOIN = 12,
  CAPNP_RPC_MSG_DISEMBARGO = 13
};

struct capnp_rpc_conn;

/* Handle one call on an exported capability. `results` is the empty
 * content pointer in the return Payload. Allocate the result struct
 * with capnp_builder_struct at whatever size the method returns, then
 * fill that body. Return 0 to answer, non-zero for an exception.
 * Capabilities the caller put in the params are released as rpc.c++
 * releases them: after a Return with no capability in it, after an
 * exception, and otherwise when the caller finishes the call.
 * The vat keeps state for the call on the stack of capnp_rpc_handle, so
 * the callback must return normally and must not longjmp out of
 * capnp_rpc_handle or capnp_rpc_recv_fd. */
typedef int (*capnp_rpc_dispatch_fn)(void *server, uint64_t interface_id,
                                     uint16_t method_id,
                                     const capnp_ptr_t *params,
                                     const capnp_bptr_t *results);

/* Send one framed message to the peer. Return 0 on success. */
typedef int (*capnp_rpc_send_fn)(void *ctx, const uint8_t *data, size_t len);

/* A Return already sent, kept until the peer sends `Finish`.
 *
 * Promise pipelining is the reason: a caller may address a capability
 * inside an answer before it has seen the answer, so the answer has to
 * still be here when the pipelined call arrives.
 */
typedef struct capnp_rpc_answer {
  /* Nonzero while in use. 2 marks a call that asked for
   * sendResultsTo.yourself: the Return in `frame` waits for a
   * takeFromOtherQuestion to collect it. */
  int used;
  uint32_t question_id;
  uint8_t frame[CAPNP_RPC_MAX_ANSWER_BYTES];
  size_t len;
} capnp_rpc_answer_t;

typedef struct capnp_rpc_export {
  int used;
  int refcount;
  void *server;
  capnp_rpc_dispatch_fn dispatch;
} capnp_rpc_export_t;

/* A question this vat asked, from send until both its Return has arrived
 * and the caller has finished it, as in rpc.c++. */
typedef struct capnp_rpc_question {
  /* Nonzero while in use. Bit 2 marks a call sent with
   * sendResultsTo.yourself, whose Return must be resultsSentElsewhere;
   * bit 4 marks one finished before its Return; bit 8 one whose Return
   * said `noFinishNeeded`. */
  int used;
  uint32_t question_id;
  int answered;
  int failed;
  uint8_t reply[CAPNP_RPC_MAX_ANSWER_BYTES];
  size_t reply_len;
} capnp_rpc_question_t;

/* Provision fields stay in the connection layout. Provide and Accept
 * are answered with Unimplemented. The first slot holds the named-export
 * restorer; nothing else writes these slots. */
typedef struct capnp_rpc_provision {
  int used;
  uint64_t nonce;
  void *server;
  capnp_rpc_dispatch_fn dispatch;
  int export_id;
  uint32_t question_id;
  int embargoed;
  uint32_t accept_question_id;
} capnp_rpc_provision_t;

/* An introduction recorded from a thirdPartyHosted descriptor and not
 * yet picked up.
 *
 * A payload can name a capability hosted by a third vat, as a
 * `thirdPartyHosted` CapDescriptor carrying where to go and a vine. The
 * vine is an ordinary import through the introducer, so calls work
 * before we ever reach the third party; that is the fallback the spec
 * gives level 1 and 2 receivers, and the vine stays until the pickup
 * finishes. Connecting is the network layer's job, so the vat records
 * the introduction and hands it over.
 */
typedef struct capnp_rpc_introduction {
  int used;
  uint64_t nonce;
  uint32_t vine_id;
  uint16_t port;
  char host[CAPNP_RPC_MAX_HOST];
} capnp_rpc_introduction_t;

/* Client-side flow control for `-> stream` methods. `window` is the
 * byte budget for unacknowledged calls, counted like capnp-C++
 * WindowFlowController (default 65536). The wire is ordinary Call and
 * Return. After any stream call fails, later sends fail immediately
 * and the failure surfaces at finish. */
typedef struct capnp_rpc_stream {
  int window;
  int nout;
  uint32_t qids[CAPNP_RPC_STREAM_MAX_WINDOW];
  int failed;
  uint32_t first_failure;
  int have_failure;
} capnp_rpc_stream_t;

/* Join fields stay in the connection layout. Join is answered with
 * Unimplemented, and nothing writes these slots.
 */
typedef struct capnp_rpc_join {
  int used;
  uint32_t join_id;
  int part_count;
  int nseen;
  int seen[CAPNP_RPC_MAX_JOIN_PARTS];
  uint32_t qids[CAPNP_RPC_MAX_JOIN_PARTS];
  int eids[CAPNP_RPC_MAX_JOIN_PARTS];
} capnp_rpc_join_t;

/* Per-vat storage shared by connections that point at the same vat.
 * A connection with no other vat uses its own.
 */
typedef struct capnp_rpc_vat {
  capnp_rpc_provision_t provisions[CAPNP_RPC_MAX_PROVISIONS];
} capnp_rpc_vat_t;

typedef struct capnp_rpc_conn {
  capnp_rpc_export_t exports[CAPNP_RPC_MAX_EXPORTS];
  capnp_rpc_answer_t answers[CAPNP_RPC_MAX_ANSWERS];
  capnp_rpc_question_t questions[CAPNP_RPC_MAX_QUESTIONS];
  /* Shared with this vat's other connections when one is attached;
   * otherwise `own_vat` below. */
  capnp_rpc_vat_t *vat;
  capnp_rpc_vat_t own_vat;
  capnp_rpc_introduction_t introductions[CAPNP_RPC_MAX_INTRODUCTIONS];
  uint32_t next_question_id;
  capnp_rpc_join_t joins[CAPNP_RPC_MAX_JOINS];
  void *bootstrap;
  capnp_rpc_dispatch_fn bootstrap_dispatch;
  capnp_rpc_send_fn send;
  void *send_ctx;
} capnp_rpc_conn_t;

CAPNP_JANET_EXPORT void capnp_rpc_init(capnp_rpc_conn_t *c, capnp_rpc_send_fn send,
                    void *send_ctx);
/* Free the stored answers and replies longer than
 * CAPNP_RPC_MAX_ANSWER_BYTES, which live on the heap. Call before the
 * connection goes away or is passed to capnp_rpc_init again. */
CAPNP_JANET_EXPORT void capnp_rpc_free(capnp_rpc_conn_t *c);
/* Without a bootstrap, a Bootstrap is answered as capnp-C++ answers it:
 * a new promise export, then a Resolve breaking it with "This vat does
 * not expose any public/bootstrap interfaces." */
CAPNP_JANET_EXPORT void capnp_rpc_set_bootstrap(capnp_rpc_conn_t *c, void *server,
                             capnp_rpc_dispatch_fn dispatch);

/* A capability this vat hosts. The vat does not own `server`; the
 * caller keeps it alive while an export of it remains, the same rule
 * as capnp_rpc_set_bootstrap. A null server is no capability. */
typedef struct capnp_rpc_capability {
  void *server;
  capnp_rpc_dispatch_fn dispatch;
} capnp_rpc_capability_t;

/* Restore one Cap'n Proto 0.4 named export. `object_id` is text and
 * is valid only for this call. An empty text is the default object
 * id. The C callback returns the hosted server, or a null server to
 * decline. The Janet callback returns a Janet function. A cfunction
 * is rejected. capnp_rpc_fail during the call answers with that
 * exception, as a restorer that throws does. */
typedef capnp_rpc_capability_t (*capnp_rpc_restorer_fn)(
    void *ctx, const capnp_ptr_t *object_id);

/* Install that callback. With no restorer, a named Bootstrap is
 * refused before the id text is read. With a restorer, a zero-length
 * text is a failed Return. A text whose final byte differs from NUL
 * is a failed Return. The callback runs once the id has been read as
 * text, as SturdyRefRestorer<Text> does. A failed read skips the
 * callback. When the callback declines, the answer is the exception a
 * vat with no restorer returns for a named export. A Bootstrap with
 * no object id uses the server from capnp_rpc_set_bootstrap when one
 * is set. Otherwise the callback receives empty text. With neither a
 * bootstrap nor a restorer, the answer is the exception a vat with no
 * public interface returns. The Janet callback returns a Janet
 * function. A cfunction is rejected. */
CAPNP_JANET_EXPORT void capnp_rpc_set_restorer(capnp_rpc_conn_t *c, void *ctx,
                            capnp_rpc_restorer_fn restore);

/* Export a capability, or return the id it already holds; -1 when full. */
CAPNP_JANET_EXPORT int capnp_rpc_export(capnp_rpc_conn_t *c, void *server,
                     capnp_rpc_dispatch_fn dispatch);

/* Handle one framed message. 0 when handled, non-zero on a bad frame.
 * CAPNP_ERR_IO means the peer sent Abort: every unanswered question
 * fails, and the Abort is answered once with a remote exception of the
 * same type unless this vat has sent an Abort of its own. A reason that
 * already starts with the remote prefix is echoed unchanged.
 * CAPNP_ERR_KIND also covers an
 * Unimplemented reply to anything but Resolve, which ends the
 * connection with an Abort carrying the rpc.c++ reason.
 * A Return that rpc.c++ refuses, including one naming no question we
 * hold, also ends it with CAPNP_ERR_KIND, after an Abort carrying the
 * rpc.c++ reason. So does a Call or Bootstrap rpc.c++ refuses: one
 * naming an export we lack, an unknown target or sendResultsTo arm, or
 * a question id still in use. So does a Release of an export we lack, or
 * of more references than it has, and a Disembargo loopback: this vat
 * exports no promise for one to name. A Disembargo with any other
 * context aborts too. So does a Resolve naming an
 * import that a Return or a running call's params handed us as
 * senderHosted, and that is not yet released. */
CAPNP_JANET_EXPORT int capnp_rpc_handle(capnp_rpc_conn_t *c, const uint8_t *data, size_t len);
/* Reports that no complete frame is waiting. rpc.c++ checks the target
 * of a senderLoopback Disembargo once its event loop is idle, so after
 * the first call that abort waits for the next call here, which sends
 * it and returns CAPNP_ERR_KIND. capnp_rpc_recv_fd calls this itself. */
CAPNP_JANET_EXPORT int capnp_rpc_idle(capnp_rpc_conn_t *c);

/* RpcSystem::setFlowLimit. Each call counts the words of its Call
 * message until the call returns. When the count exceeds `words` as a
 * message is about to be read, reading stops, a Finish included, until
 * a call returns or the limit changes and the count is below `words`.
 * As in rpc.c++, a call this vat answers at once still counts at the
 * next read and returns right after it. A call with
 * sendResultsTo.yourself counts until its results are taken or it is
 * finished, and one with onlyPromisePipeline until it is finished;
 * a Finish that asks for the cancellation workaround keeps it counted
 * until the next idle report. SIZE_MAX, the default, is no limit. */
CAPNP_JANET_EXPORT int capnp_rpc_set_flow_limit(capnp_rpc_conn_t *c, size_t words);
/* The check rpc.c++ makes before reading each message. CAPNP_OK when
 * the next message may be read, CAPNP_ERR_FLOW when the flow limit
 * holds it back. While held back the vat is idle, so this runs
 * capnp_rpc_idle and returns its error, if any. capnp_rpc_recv_fd calls
 * this first; a caller feeding capnp_rpc_handle calls it before each
 * frame. */
CAPNP_JANET_EXPORT int capnp_rpc_flow_check(capnp_rpc_conn_t *c);

/* --- client side -------------------------------------------------- */

/* Write a call's parameter struct. */
/* Return nonzero when the callback failed. The call is not sent, so
 * the builder can be freed before the error is raised again. */
typedef int (*capnp_rpc_fill_fn)(void *ctx, const capnp_bptr_t *params);

/* Ask for the peer's bootstrap capability. Returns the questionId, or
 * (uint32_t)-1 when the question table is full. */
CAPNP_JANET_EXPORT uint32_t capnp_rpc_send_bootstrap(capnp_rpc_conn_t *c);

/* Call a method on an imported capability. `fill` may be NULL.
 *
 * The caller gives the parameter struct's dimensions because only it
 * knows the method signature; a size guessed here silently drops any
 * field past the end. */
CAPNP_JANET_EXPORT uint32_t capnp_rpc_send_call(capnp_rpc_conn_t *c, uint32_t imported_cap,
                             uint64_t interface_id, uint16_t method_id,
                             uint16_t params_dwords, uint16_t params_pwords,
                             capnp_rpc_fill_fn fill, void *fill_ctx);

/* A capability a call passes in its params: one of this vat's exports,
 * sent as senderHosted, or one of the peer's, sent back to it as
 * receiverHosted. A capability pointer in the params names its index in
 * the call's `caps`. */
enum { CAPNP_RPC_CAP_EXPORT = 0, CAPNP_RPC_CAP_IMPORT = 1 };
typedef struct capnp_rpc_cap_ref {
  int kind;
  uint32_t id;
} capnp_rpc_cap_ref_t;

/* From inside a dispatch function: list `cap` in the capTable of the
 * results being built, and return its index for capnp_builder_set_cap.
 * Returns -1 outside a dispatch, for an export this connection lacks,
 * or past CAPNP_RPC_MAX_RESULT_CAPS. Each export sent takes a reference
 * the peer gives back with Release or Finish.releaseResultCaps. */
CAPNP_JANET_EXPORT int capnp_rpc_result_cap(const capnp_rpc_cap_ref_t *cap);

/* Exception.type values. */
enum {
  CAPNP_RPC_EXCEPTION_FAILED = 0,
  CAPNP_RPC_EXCEPTION_OVERLOADED = 1,
  CAPNP_RPC_EXCEPTION_DISCONNECTED = 2,
  CAPNP_RPC_EXCEPTION_UNIMPLEMENTED = 3
};

/* From inside a dispatch function that then returns non-zero: answer the
 * call with an exception of `type` carrying `reason`, which is copied.
 * Without it the exception is "method failed" of type failed. Returns
 * -1 outside a dispatch. */
CAPNP_JANET_EXPORT int capnp_rpc_fail(int type, const char *reason);
/* Same answer, but `reason` is a malloc'd string this call keeps and
 * later frees, so the answer reuses that buffer. A literal still goes
 * through capnp_rpc_fail. */
CAPNP_JANET_EXPORT int capnp_rpc_fail_owned(int type, char *reason);

/* capnp_rpc_fail with the exception capnp-C++ raises for a method its
 * server does not implement: type unimplemented, naming the interface
 * as `interface_name` (for example "adder.capnp:Adder"), its type id,
 * and the method. */
CAPNP_JANET_EXPORT int capnp_rpc_unimplemented(const char *interface_name,
                                               uint64_t interface_id,
                                               uint16_t method_id);

/* A call, addressed to an imported capability or, for promise
 * pipelining, to the capability that question `target`'s results hold
 * at the end of `transform`. Each transform entry is a getPointerField
 * step, the pointer index to follow. The question must still be ours:
 * asked and not yet finished. */
typedef struct capnp_rpc_call {
  int promised;
  uint32_t target;
  const uint16_t *transform;
  uint32_t transform_len;
  uint64_t interface_id;
  uint16_t method_id;
  uint16_t params_dwords;
  uint16_t params_pwords;
  capnp_rpc_fill_fn fill;
  void *fill_ctx;
  const capnp_rpc_cap_ref_t *caps;
  uint32_t ncaps;
  /* sendResultsTo.yourself: the peer keeps the results for a later
   * Return.takeFromOtherQuestion and answers resultsSentElsewhere. */
  int results_to_yourself;
} capnp_rpc_call_t;

/* Send `call`. Returns the questionId, or (uint32_t)-1 when the table
 * is full, the promised question or an exported cap is unknown, or
 * `fill` failed. Each export sent gains a reference, which the peer
 * gives back with Release. */
CAPNP_JANET_EXPORT uint32_t capnp_rpc_send_call_ex(capnp_rpc_conn_t *c,
                                                   const capnp_rpc_call_t *call);

/* Tell the peer we are done with an answer, and drop our copy. After the
 * Return has arrived the result capabilities stay imported
 * (releaseResultCaps = false); before it, the peer releases them, and
 * the question waits in the table for that Return. A Return that said
 * `noFinishNeeded` only drops the copy, as rpc.c++ sends nothing then. */
CAPNP_JANET_EXPORT int capnp_rpc_send_finish(capnp_rpc_conn_t *c, uint32_t question_id);

/* Drop `count` references to an import. Each descriptor of a Return
 * naming it counts one; once all are dropped a Resolve naming it is no
 * longer refused. */
CAPNP_JANET_EXPORT int capnp_rpc_send_release(capnp_rpc_conn_t *c, uint32_t import_id,
                           uint32_t count);

CAPNP_JANET_EXPORT int capnp_rpc_is_answered(capnp_rpc_conn_t *c, uint32_t question_id);
CAPNP_JANET_EXPORT int capnp_rpc_is_failed(capnp_rpc_conn_t *c, uint32_t question_id);

/* Results of an answered question. Returns CAPNP_OK and fills `msg_out`
 * / `out` on success. The caller frees `msg_out` with
 * capnp_message_free. */
/* The import id of a capability an answer returned, or -1 when the
 * answer carries none. A returned capability arrives as a pointer into
 * the answer's capTable; calling it needs the id the descriptor beside
 * it names, which is what this reads. */
CAPNP_JANET_EXPORT int capnp_rpc_answer_cap_id(capnp_rpc_conn_t *c, uint32_t question_id);

/* Entry `index` of an answer's capTable, the index a capability pointer
 * in its results names: an import for a capability the peer hosts, or
 * an export of ours the peer handed back. Returns 0 and fills `out`, or
 * -1 when there is no such entry. */
CAPNP_JANET_EXPORT int capnp_rpc_answer_cap(capnp_rpc_conn_t *c, uint32_t question_id,
                                            uint32_t index,
                                            capnp_rpc_cap_ref_t *out);

CAPNP_JANET_EXPORT int capnp_rpc_answer_content(capnp_rpc_conn_t *c, uint32_t question_id,
                             capnp_message_t *msg_out, capnp_ptr_t *out);

/* Introductions recorded from a payload and not yet picked up. Copies
 * up to `cap` into `out` (may be NULL) and returns how many are waiting. */
CAPNP_JANET_EXPORT int capnp_rpc_pending_introductions(capnp_rpc_conn_t *c,
                                    capnp_rpc_introduction_t *out, int cap);

/* Finish the pickup for `nonce`: releases the vine. Call this only once
 * the third party has handed the capability over; releasing early drops
 * the fallback path with nothing in its place. Returns 0 on success, -1
 * when no such introduction is recorded. */
CAPNP_JANET_EXPORT int capnp_rpc_introduction_done(capnp_rpc_conn_t *c, uint64_t nonce);

/* Write a `thirdPartyHosted` descriptor into the builder `cd`: where the
 * recipient should go, the nonce to present there, and the vine we
 * export so calls work in the meantime. */
CAPNP_JANET_EXPORT int capnp_rpc_write_third_party_cap(capnp_rpc_conn_t *c, capnp_bptr_t *cd,
                                    const char *host, uint16_t port,
                                    uint64_t nonce, uint32_t vine_id);

/* --- stream flow control ------------------------------------------- */

/* `window` is a byte budget. A value below 1 selects 65536. */
CAPNP_JANET_EXPORT void capnp_rpc_stream_init(capnp_rpc_stream_t *s, int window);

/* Send one stream call. CAPNP_ERR_ARG when the byte window is full or
 * the stream has failed. Outstanding calls are left unfinished. */
CAPNP_JANET_EXPORT int capnp_rpc_stream_send(capnp_rpc_conn_t *c, capnp_rpc_stream_t *s,
                          uint32_t imported_cap, uint64_t interface_id,
                          uint16_t method_id, uint16_t params_dwords,
                          uint16_t params_pwords, capnp_rpc_fill_fn fill,
                          void *fill_ctx);

/* Wait for every outstanding call. CAPNP_OK when all succeeded. */
CAPNP_JANET_EXPORT int capnp_rpc_stream_finish(capnp_rpc_conn_t *c, capnp_rpc_stream_t *s);

#ifdef __cplusplus
}
#endif

#endif /* CAPNP_JANET_RPC_H */
