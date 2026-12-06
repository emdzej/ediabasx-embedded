#include <stdlib.h>
#include <string.h>
#include "probe/ediabas.h"
#include "probe/results.h"
#include "ediabasx/prg.h"

struct probe_ediabas {
    edxn_ediabas_t eb;
    edxn_error_t   last;
    probe_ediabas_host_t host;

    /* async mode */
    edxn_io_t        io;
    edxn_transport_t px;
    uint8_t          connected;
    char             iface_type[16];
    uint32_t         iface_version;
    uint8_t          key[16];  size_t key_len;
    uint8_t          state[32]; size_t state_len;
    uint8_t         *file; size_t file_len;   /* host-supplied file awaiting the loader's replay */
    const char      *load_name;               /* load_sgbd in progress (async) */
    uint8_t          loading;
};

uint32_t probe_abi_version(void) { return PROBE_ABI_VERSION; }

/* ── async proxy transport ──────────────────────────────────────────────────
 * Every blocking transport call goes through io_call(): the first time an opcode makes a
 * call it parks the VM (returns EDXN_WAIT); after the host's reply the opcode is re-executed
 * and io_call() replays the answers already received, so only the first unanswered call
 * parks. See edxn_io_t. The vtable below is initialised data (no function addresses taken
 * in code), instances are copies of it. */

static int io_call(probe_ediabas_t *p, uint8_t op, uint32_t a0, uint32_t a1,
                   const uint8_t *req, size_t rlen, size_t resp_cap,
                   edxn_error_t *err, uint32_t *val) {
    return edxn_io_call(&p->io, op, a0, a1, req, rlen, resp_cap, err, val);
}

#define PX(t) ((probe_ediabas_t *)(t)->ctx)
#define HAS(t, c) ((PX(t)->host.caps & (c)) != 0)

static edxn_error_t simple(edxn_transport_t *t, uint8_t op, uint32_t a0, uint32_t a1) {
    edxn_error_t e; uint32_t v;
    io_call(PX(t), op, a0, a1, NULL, 0, 0, &e, &v);
    return e;
}
static edxn_error_t exchange(edxn_transport_t *t, uint8_t op, const uint8_t *req, size_t rlen,
                             uint8_t *resp, size_t *resp_len, size_t cap) {
    edxn_error_t e; uint32_t v;
    if (!io_call(PX(t), op, 0, 0, req, rlen, cap, &e, &v)) return e;
    if (e == EDXN_OK && resp) {
        size_t n = PX(t)->io.resp_len;
        if (n > cap) n = cap;
        if (n) memcpy(resp, PX(t)->io.resp, n);
        if (resp_len) *resp_len = n;
    }
    return e;
}
static uint32_t value_op(edxn_transport_t *t, uint8_t op, uint32_t a0, edxn_error_t *err) {
    edxn_error_t e; uint32_t v;
    io_call(PX(t), op, a0, 0, NULL, 0, 0, &e, &v);
    if (err) *err = e;
    return e == EDXN_OK ? v : 0;
}

static edxn_error_t px_connect(edxn_transport_t *t) { return simple(t, PROBE_OP_CONNECT, 0, 0); }
static void px_disconnect(edxn_transport_t *t) { (void)simple(t, PROBE_OP_DISCONNECT, 0, 0); }
static edxn_error_t px_send(edxn_transport_t *t, const uint8_t *req, size_t rl,
                            uint8_t *resp, size_t *resp_len, size_t cap) {
    return exchange(t, PROBE_OP_SEND, req, rl, resp, resp_len, cap);
}
static edxn_error_t px_tx_freq(edxn_transport_t *t, const uint8_t *d, size_t n) {
    return exchange(t, PROBE_OP_SEND_FREQ, d, n, NULL, NULL, 0);
}
static edxn_error_t px_rx_freq(edxn_transport_t *t, uint8_t *d, size_t *n, size_t cap) {
    return exchange(t, PROBE_OP_RECV_FREQ, NULL, 0, d, n, cap);
}
static edxn_error_t px_stop_freq(edxn_transport_t *t) { return simple(t, PROBE_OP_STOP_FREQ, 0, 0); }
static bool px_is_connected(edxn_transport_t *t) { return PX(t)->connected != 0; }
static edxn_error_t px_set_param(edxn_transport_t *t, uint16_t i, uint32_t v) {
    return simple(t, PROBE_OP_SET_PARAM, i, v);
}
static edxn_error_t px_get_param(edxn_transport_t *t, uint16_t i, uint32_t *v) {
    edxn_error_t e; *v = value_op(t, PROBE_OP_GET_PARAM, i, &e); return e;
}
static edxn_error_t px_reset(edxn_transport_t *t) {
    if (HAS(t, PROBE_CAP_RESET)) return simple(t, PROBE_OP_RESET, 0, 0);
    edxn_error_t e = simple(t, PROBE_OP_DISCONNECT, 0, 0);   /* same as the sync fallback */
    if (e != EDXN_OK) return e;
    return simple(t, PROBE_OP_CONNECT, 0, 0);
}
static edxn_error_t px_boot(edxn_transport_t *t) { return simple(t, PROBE_OP_BOOT, 0, 0); }
static const uint8_t *px_key_bytes(edxn_transport_t *t, size_t *n) {
    if (!HAS(t, PROBE_CAP_KEY_BYTES)) { *n = 0; return NULL; }
    *n = PX(t)->key_len; return PX(t)->key;
}
static uint32_t px_ignition(edxn_transport_t *t) { return value_op(t, PROBE_OP_IGNITION_MV, 0, NULL); }
static uint32_t px_battery(edxn_transport_t *t) { return value_op(t, PROBE_OP_BATTERY_MV, 0, NULL); }
static const char *px_iface_type(edxn_transport_t *t) { return PX(t)->iface_type; }
static uint32_t px_iface_version(edxn_transport_t *t) { return PX(t)->iface_version; }
static edxn_error_t px_set_answer_lengths(edxn_transport_t *t, const uint16_t *l, size_t n) {
    uint8_t b[128];
    size_t i;
    if (!HAS(t, PROBE_CAP_ANSWER_LEN)) return EDXN_OK;
    if (n > 64) n = 64;
    for (i = 0; i < n; i++) { b[2 * i] = (uint8_t)l[i]; b[2 * i + 1] = (uint8_t)(l[i] >> 8); }
    return exchange(t, PROBE_OP_SET_ANSWER_LEN, b, n * 2, NULL, NULL, 0);
}
static const uint8_t *px_state(edxn_transport_t *t, size_t *n) {
    if (!HAS(t, PROBE_CAP_STATE)) { *n = 0; return NULL; }
    *n = PX(t)->state_len; return PX(t)->state;
}
static edxn_error_t px_get_port(edxn_transport_t *t, uint8_t port, uint32_t *v) {
    edxn_error_t e;
    *v = value_op(t, HAS(t, PROBE_CAP_GET_PORT) ? PROBE_OP_GET_PORT : PROBE_OP_GET_PARAM, port, &e);
    return e;
}
static edxn_error_t px_loop_test(edxn_transport_t *t, uint32_t *v) {
    edxn_error_t e;
    if (!HAS(t, PROBE_CAP_LOOP_TEST)) { *v = 0; return EDXN_OK; }
    *v = value_op(t, PROBE_OP_LOOP_TEST, 0, &e);
    return e;
}
static edxn_error_t px_prog_v(edxn_transport_t *t, uint32_t mv) {
    if (!HAS(t, PROBE_CAP_PROG_V)) return EDXN_OK;
    return simple(t, PROBE_OP_SET_PROG_V, mv, 0);
}
static edxn_error_t px_raw(edxn_transport_t *t, const uint8_t *req, size_t rl,
                           uint8_t *resp, size_t *resp_len, size_t cap) {
    return exchange(t, HAS(t, PROBE_CAP_RAW) ? PROBE_OP_RAW : PROBE_OP_SEND,
                    req, rl, resp, resp_len, cap);
}
static edxn_error_t px_set_port(edxn_transport_t *t, uint8_t port, uint32_t v) {
    if (!HAS(t, PROBE_CAP_SET_PORT)) return EDXN_OK;
    return simple(t, PROBE_OP_SET_PORT, port, v);
}
static edxn_error_t px_si_relais(edxn_transport_t *t, uint32_t ms) {
    if (!HAS(t, PROBE_CAP_SI_RELAIS)) return EDXN_OK;
    return simple(t, PROBE_OP_SI_RELAIS, ms, 0);
}

/* File loads: the host fetches the bytes (PROBE_WAIT_FILE), the replayed loader call parses them
   and hands ownership to the VM exactly like a synchronous loader would. */
static edxn_error_t px_load(probe_ediabas_t *p, uint8_t kind, const char *name,
                            edxn_prg_t **out_prg, uint8_t **out_bytes) {
    edxn_error_t e; uint32_t v;
    if (!io_call(p, PROBE_OP_LOAD_FILE, kind, 0, (const uint8_t *)name, strlen(name) + 1, 0, &e, &v))
        return e;
    if (e != EDXN_OK) return e;
    if (!p->file) return EDXN_ERR_FILE_IO;
    edxn_prg_t *prg = (edxn_prg_t *)calloc(1, sizeof(*prg));
    if (!prg) return EDXN_ERR_NOMEM;
    e = edxn_prg_parse(prg, p->file, p->file_len);
    if (e != EDXN_OK) { free(prg); free(p->file); p->file = NULL; p->file_len = 0; return e; }
    *out_prg = prg; *out_bytes = p->file;
    p->file = NULL; p->file_len = 0;
    return EDXN_OK;
}
static edxn_error_t px_sgbd_loader(void *ctx, const char *name, edxn_prg_t **o, uint8_t **b) {
    return px_load((probe_ediabas_t *)ctx, PROBE_FILE_SGBD, name, o, b);
}
static edxn_error_t px_table_loader(void *ctx, const char *name, edxn_prg_t **o, uint8_t **b) {
    return px_load((probe_ediabas_t *)ctx, PROBE_FILE_TABLE, name, o, b);
}
/* fopen data files: same WAIT_FILE round trip, the raw bytes go to the VM's file handle. */
static edxn_error_t px_file_loader(void *ctx, const char *name, uint8_t **out, size_t *out_len) {
    probe_ediabas_t *p = (probe_ediabas_t *)ctx;
    edxn_error_t e; uint32_t v;
    if (!io_call(p, PROBE_OP_LOAD_FILE, PROBE_FILE_DATA, 0, (const uint8_t *)name, strlen(name) + 1, 0, &e, &v))
        return e;
    if (e != EDXN_OK) return e;
    if (!p->file) {   /* an empty file arrives as no buffer */
        *out = (uint8_t *)malloc(1);
        if (!*out) return EDXN_ERR_NOMEM;
        *out_len = 0;
        return EDXN_OK;
    }
    *out = p->file; *out_len = p->file_len;
    p->file = NULL; p->file_len = 0;
    return EDXN_OK;
}
/* Function pointers live in initialised data (OS-9 forbids taking addresses in code). */
static const struct {
    edxn_sgbd_loader_fn sgbd; edxn_table_loader_fn table; edxn_file_loader_fn file;
} px_loaders = { px_sgbd_loader, px_table_loader, px_file_loader };

static const edxn_transport_t px_template = {
    .connect = px_connect, .disconnect = px_disconnect, .send = px_send,
    .transmit_frequent = px_tx_freq, .receive_frequent = px_rx_freq, .stop_frequent = px_stop_freq,
    .is_connected = px_is_connected, .set_parameter = px_set_param, .get_parameter = px_get_param,
    .reset = px_reset, .boot = px_boot, .key_bytes = px_key_bytes,
    .ignition_mv = px_ignition, .battery_mv = px_battery,
    .interface_type = px_iface_type, .interface_version = px_iface_version,
    .set_answer_lengths = px_set_answer_lengths, .state = px_state, .get_port = px_get_port,
    .loop_test = px_loop_test, .set_program_voltage = px_prog_v, .raw_data = px_raw,
    .set_port = px_set_port, .switch_si_relais = px_si_relais
};

/* ── handle ──────────────────────────────────────────────────────────────── */

probe_ediabas_t *probe_ediabas_new(const probe_ediabas_host_t *host) {
    probe_ediabas_t *p = (probe_ediabas_t *)calloc(1, sizeof(*p));
    if (!p) return NULL;
    if (edxn_ediabas_init(&p->eb) != EDXN_OK) { free(p); return NULL; }
    if (host) {
        p->host = *host;
        if (host->sgbd_loader)
            edxn_ediabas_set_sgbd_loader(&p->eb, host->sgbd_loader, host->sgbd_loader_ctx);
        if (host->table_loader)
            edxn_ediabas_set_table_loader(&p->eb, host->table_loader, host->table_loader_ctx);
        if (host->file_loader)
            edxn_ediabas_set_file_loader(&p->eb, host->file_loader, host->file_loader_ctx);
        if (host->async) {
            /* A loader the host supplies is used as is; otherwise files are fetched via PROBE_WAIT_FILE. */
            if (!host->sgbd_loader) edxn_ediabas_set_sgbd_loader(&p->eb, px_loaders.sgbd, p);
            if (!host->table_loader) edxn_ediabas_set_table_loader(&p->eb, px_loaders.table, p);
            if (!host->file_loader) edxn_ediabas_set_file_loader(&p->eb, px_loaders.file, p);
            p->px = px_template;
            p->px.ctx = p;
            edxn_ediabas_set_transport(&p->eb, &p->px);
            p->eb.vm.io = &p->io;
        } else if (host->transport) {
            edxn_ediabas_set_transport(&p->eb, host->transport);
        }
    }
    return p;
}

void probe_ediabas_free(probe_ediabas_t *p) {
    if (!p) return;
    free(p->file);
    edxn_ediabas_free(&p->eb);
    free(p);
}

static probe_status_t finish(probe_ediabas_t *p, edxn_error_t e) {
    p->last = e;
    if (e == EDXN_WAIT) {
        if (p->io.op == PROBE_OP_WAIT_MS) return PROBE_WAIT_TIME;
        if (p->io.op == PROBE_OP_LOAD_FILE) return PROBE_WAIT_FILE;
        return PROBE_WAIT_EXCHANGE;
    }
    return e == EDXN_OK ? PROBE_DONE : PROBE_ERROR;
}

static probe_status_t load_async(probe_ediabas_t *p) {
    edxn_prg_t *prg = NULL;
    uint8_t *bytes = NULL;
    p->io.seq = 0;                       /* top-level call: the replay log restarts here */
    edxn_error_t e = px_load(p, PROBE_FILE_SGBD, p->load_name, &prg, &bytes);
    if (e == EDXN_WAIT) { p->loading = 1; return finish(p, e); }
    p->loading = 0;
    p->io.n_done = 0;
    if (e != EDXN_OK) return finish(p, e);
    return finish(p, edxn_ediabas_load_sgbd(&p->eb, prg, bytes, p->load_name));
}

probe_status_t probe_ediabas_load_sgbd(probe_ediabas_t *p, const char *name) {
    edxn_prg_t *prg = NULL;
    uint8_t *bytes = NULL;
    if (p->host.async && !p->host.sgbd_loader) {
        p->load_name = name;             /* must stay valid until the load finishes */
        p->io.n_done = 0; p->io.pending = 0;
        return load_async(p);
    }
    if (!p->host.sgbd_loader) return finish(p, EDXN_ERR_FILE_IO);
    edxn_error_t e = p->host.sgbd_loader(p->host.sgbd_loader_ctx, name, &prg, &bytes);
    if (e != EDXN_OK) return finish(p, e);
    return finish(p, edxn_ediabas_load_sgbd(&p->eb, prg, bytes, name));
}

probe_status_t probe_ediabas_exec(probe_ediabas_t *p, const char *job, const char *args,
                                  const uint8_t *bin, size_t bin_len) {
    return finish(p, edxn_ediabas_exec_data(&p->eb, job, args ? args : "", bin, bin_len));
}

probe_status_t probe_ediabas_resume(probe_ediabas_t *p) {
    if (p->io.pending) return finish(p, EDXN_WAIT);  /* host has not answered yet */
    if (p->loading) return load_async(p);
    if (!p->eb.exec_active) return finish(p, p->last == EDXN_WAIT ? EDXN_OK : p->last);
    return finish(p, edxn_ediabas_resume(&p->eb));
}

void probe_ediabas_set_iface(probe_ediabas_t *p, const char *type, uint32_t version) {
    size_t n = type ? strlen(type) : 0;
    if (n >= sizeof(p->iface_type)) n = sizeof(p->iface_type) - 1;
    if (n) memcpy(p->iface_type, type, n);
    p->iface_type[n] = '\0';
    p->iface_version = version;
}
void probe_ediabas_set_key_bytes(probe_ediabas_t *p, const uint8_t *k, size_t n) {
    if (n > sizeof(p->key)) n = sizeof(p->key);
    if (n) memcpy(p->key, k, n);
    p->key_len = n;
}
void probe_ediabas_set_state(probe_ediabas_t *p, const uint8_t *s, size_t n) {
    if (n > sizeof(p->state)) n = sizeof(p->state);
    if (n) memcpy(p->state, s, n);
    p->state_len = n;
}

probe_wire_op_t probe_ediabas_req_op(const probe_ediabas_t *p) { return (probe_wire_op_t)p->io.op; }
uint32_t probe_ediabas_req_arg0(const probe_ediabas_t *p) { return p->io.arg0; }
uint32_t probe_ediabas_req_arg1(const probe_ediabas_t *p) { return p->io.arg1; }
const uint8_t *probe_ediabas_req_bytes(const probe_ediabas_t *p, size_t *len) {
    if (len) *len = p->io.req_len;
    return p->io.req;
}
size_t probe_ediabas_req_resp_cap(const probe_ediabas_t *p) { return p->io.resp_cap; }

void probe_ediabas_reply(probe_ediabas_t *p, int err, uint32_t value, const uint8_t *resp, size_t len) {
    edxn_io_t *io = &p->io;
    if (!io->pending) return;
    if (len > EDXN_IO_RESP_MAX) len = EDXN_IO_RESP_MAX;
    if (len) memcpy(io->resp, resp, len);
    io->resp_len = (uint16_t)len;
    io->log[io->n_done].err = err ? EDXN_ERR_TRANSPORT : EDXN_OK;
    io->log[io->n_done].val = value;
    io->n_done++;
    if (!err) {
        if (io->op == PROBE_OP_CONNECT) p->connected = 1;
        else if (io->op == PROBE_OP_DISCONNECT) p->connected = 0;
    }
    io->pending = 0;
}

uint32_t probe_ediabas_req_ms(const probe_ediabas_t *p) { return p->io.arg0; }
probe_file_kind_t probe_ediabas_req_file_kind(const probe_ediabas_t *p) { return (probe_file_kind_t)p->io.arg0; }

void probe_ediabas_reply_file(probe_ediabas_t *p, int err, const uint8_t *data, size_t len) {
    edxn_io_t *io = &p->io;
    if (!io->pending) return;
    free(p->file); p->file = NULL; p->file_len = 0;
    if (!err && len) {
        p->file = (uint8_t *)malloc(len);
        if (p->file) { memcpy(p->file, data, len); p->file_len = len; }
        else err = 1;
    }                                    /* !err && !len: a valid empty file (p->file stays NULL) */
    io->log[io->n_done].err = err ? EDXN_ERR_FILE_IO : EDXN_OK;
    io->log[io->n_done].val = 0;
    io->n_done++;
    io->pending = 0;
}

static size_t put(uint8_t *buf, size_t cap, size_t at, const void *src, size_t n) {
    if (buf && at + n <= cap) memcpy(buf + at, src, n);
    return at + n;
}
static size_t put_u16(uint8_t *b, size_t c, size_t at, uint16_t v) {
    uint8_t t[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    return put(b, c, at, t, 2);
}
static size_t put_u32(uint8_t *b, size_t c, size_t at, uint32_t v) {
    uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    return put(b, c, at, t, 4);
}
static size_t put_f64(uint8_t *b, size_t c, size_t at, double d) {
    uint64_t u; uint8_t t[8]; int i;
    memcpy(&u, &d, 8);
    for (i = 0; i < 8; i++) t[i] = (uint8_t)(u >> (8 * i));
    return put(b, c, at, t, 8);
}

size_t probe_ediabas_export_results(const probe_ediabas_t *p, uint8_t *buf, size_t cap) {
    size_t nsets = 0, at = 0, s, i;
    const edxn_result_set_t *sets = edxn_ediabas_get_sets(&p->eb, &nsets);
    at = put_u16(buf, cap, at, (uint16_t)nsets);
    for (s = 0; s < nsets; s++) {
        at = put_u16(buf, cap, at, (uint16_t)sets[s].count);
        for (i = 0; i < sets[s].count; i++) {
            const edxn_result_entry_t *e = &sets[s].entries[i];
            uint8_t kind, nl = (uint8_t)strlen(e->name);
            switch (e->type) {
            case EDXN_TYPE_FLOAT:  kind = PROBE_RESULT_REAL; break;
            case EDXN_TYPE_STRING: kind = PROBE_RESULT_TEXT; break;
            case EDXN_TYPE_BINARY: kind = PROBE_RESULT_BINARY; break;
            default:               kind = PROBE_RESULT_INT; break;
            }
            at = put(buf, cap, at, &kind, 1);
            at = put(buf, cap, at, &nl, 1);
            at = put(buf, cap, at, e->name, nl);
            if (kind == PROBE_RESULT_INT) at = put_f64(buf, cap, at, (double)e->value.i);
            else if (kind == PROBE_RESULT_REAL) at = put_f64(buf, cap, at, e->value.f);
            else {
                at = put_u32(buf, cap, at, (uint32_t)e->value.bin.len);
                at = put(buf, cap, at, e->value.bin.data, e->value.bin.len);
            }
        }
    }
    return at;
}

edxn_error_t probe_ediabas_last_error(const probe_ediabas_t *p) { return p->last; }
const edxn_ediabas_t *probe_ediabas_vm(const probe_ediabas_t *p) { return &p->eb; }
