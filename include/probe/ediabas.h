#ifndef PROBE_EDIABAS_H
#define PROBE_EDIABAS_H

/*
 * PROBE host ABI for the BEST/2 VM (docs/native-abi.md section 4).
 *
 * Two modes, chosen by probe_ediabas_host_t.async:
 *  - sync (async = 0): the VM calls host.transport directly and every call returns
 *    PROBE_DONE or PROBE_ERROR. This is what POSIX / ESP32 / OS-9 use.
 *  - async (async = 1): the VM never calls a transport. Anything that touches the wire
 *    parks the VM and returns PROBE_WAIT_EXCHANGE; the host reads the request
 *    (probe_ediabas_req_*), does the I/O, answers with probe_ediabas_reply() and calls
 *    probe_ediabas_resume(). This is the WASM / Web Serial path.
 * Loops of `while (st == PROBE_WAIT_EXCHANGE) { service; st = resume }` work in both modes.
 *
 * Lifetime: job, args and bin passed to probe_ediabas_exec must stay valid until it
 * (or a later resume) returns something other than a WAIT status.
 */

#include <stddef.h>
#include <stdint.h>
#include "probe/status.h"
#include "ediabasx/ediabas.h"

typedef struct probe_ediabas probe_ediabas_t;

/* Sync host: what the blocking targets (POSIX, ESP32, OS-9) provide. All optional. */
/* Optional interface capabilities in async mode (a missing one behaves as the TS
   `assertCapability` / the NULL vtable slot does in sync mode). */
enum {
    PROBE_CAP_ANSWER_LEN = 1u << 0,
    PROBE_CAP_STATE      = 1u << 1,
    PROBE_CAP_KEY_BYTES  = 1u << 2,
    PROBE_CAP_GET_PORT   = 1u << 3,
    PROBE_CAP_LOOP_TEST  = 1u << 4,
    PROBE_CAP_PROG_V     = 1u << 5,
    PROBE_CAP_RAW        = 1u << 6,
    PROBE_CAP_SET_PORT   = 1u << 7,
    PROBE_CAP_SI_RELAIS  = 1u << 8,
    PROBE_CAP_RESET      = 1u << 9,
    PROBE_CAP_ALL        = 0x3FFu
};

typedef struct {
    int                  async;         /* 1: suspend instead of calling `transport` */
    uint32_t             caps;          /* async only: PROBE_CAP_* the interface offers */
    edxn_transport_t    *transport;     /* sync only */
    /* Loaders: sync mode needs them; async mode uses a supplied one as is, else PROBE_WAIT_FILE. */
    edxn_sgbd_loader_fn  sgbd_loader;   void *sgbd_loader_ctx;
    edxn_table_loader_fn table_loader;  void *table_loader_ctx;
    /* BEST/2 fopen data files. Sync default: stdio. Async default: PROBE_WAIT_FILE with PROBE_FILE_DATA.
       Built with PROBE_NO_FILE_OPS, fopen always fails. */
    edxn_file_loader_fn  file_loader;   void *file_loader_ctx;
} probe_ediabas_host_t;

uint32_t         probe_abi_version(void);

probe_ediabas_t *probe_ediabas_new(const probe_ediabas_host_t *host); /* NULL on OOM */
void             probe_ediabas_free(probe_ediabas_t *);

/* Loads `name` through the host's sgbd_loader. */
probe_status_t   probe_ediabas_load_sgbd(probe_ediabas_t *, const char *name);
probe_status_t   probe_ediabas_exec(probe_ediabas_t *, const char *job, const char *args,
                                    const uint8_t *bin, size_t bin_len);
/* Continue after a reply to a PROBE_WAIT_* status. Today nothing waits: returns the last status. */
probe_status_t   probe_ediabas_resume(probe_ediabas_t *);

/* Async mode: interface facts the VM reads without a round trip. */
void probe_ediabas_set_iface(probe_ediabas_t *, const char *type, uint32_t version);
void probe_ediabas_set_key_bytes(probe_ediabas_t *, const uint8_t *k, size_t n);
void probe_ediabas_set_state(probe_ediabas_t *, const uint8_t *s, size_t n);

/* The parked request (valid while the last status was PROBE_WAIT_EXCHANGE). */
probe_wire_op_t probe_ediabas_req_op(const probe_ediabas_t *);
uint32_t        probe_ediabas_req_arg0(const probe_ediabas_t *);
uint32_t        probe_ediabas_req_arg1(const probe_ediabas_t *);
const uint8_t  *probe_ediabas_req_bytes(const probe_ediabas_t *, size_t *len);
size_t          probe_ediabas_req_resp_cap(const probe_ediabas_t *);
/* PROBE_WAIT_TIME: sleep this long (arg0), then probe_ediabas_reply(p, 0, 0, NULL, 0).
   PROBE_WAIT_FILE: req_bytes() is the NUL-terminated file name; answer with probe_ediabas_reply_file
   (the bytes are copied; an empty or failed read is err != 0). */
uint32_t          probe_ediabas_req_ms(const probe_ediabas_t *);
probe_file_kind_t probe_ediabas_req_file_kind(const probe_ediabas_t *);
void              probe_ediabas_reply_file(probe_ediabas_t *, int err, const uint8_t *data, size_t len);

/* Answer it: err 0 = ok, anything else = interface failure. `value` for GET_PORT / IGNITION_MV / ...;
   `resp`/`len` for SEND / RAW / RECV_FREQ. Then call probe_ediabas_resume(). */
void probe_ediabas_reply(probe_ediabas_t *, int err, uint32_t value, const uint8_t *resp, size_t len);

/* The last job's result sets as a blob (probe/results.h). Returns the size it needs; nothing is
   written (or only part, never beyond `cap`) when that exceeds `cap`. */
size_t probe_ediabas_export_results(const probe_ediabas_t *, uint8_t *buf, size_t cap);

edxn_error_t     probe_ediabas_last_error(const probe_ediabas_t *);
/* The underlying VM, for result getters (edxn_ediabas_get_sets / find_result). */
const edxn_ediabas_t *probe_ediabas_vm(const probe_ediabas_t *);

#endif
