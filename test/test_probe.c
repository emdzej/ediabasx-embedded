/* Sync host adapter: the probe_* handle API drives the unchanged core to PROBE_DONE/ERROR. */
#include <stdio.h>
#include <stdlib.h>
#undef NDEBUG
#include <assert.h>
#include "probe/ediabas.h"
#include "ediabasx/prg.h"
#include <string.h>
#include "ediabasx/registers.h"

static edxn_error_t loader(void *ctx, const char *name, edxn_prg_t **out_prg, uint8_t **out_bytes) {
    (void)ctx; (void)name;
    uint8_t *buf = (uint8_t *)calloc(1, 64);
    buf[0] = 'P'; buf[1] = 'R'; buf[2] = 'G';
    buf[4] = 1; buf[8] = 32; buf[16] = 32; buf[24] = 32;
    edxn_prg_t *prg = (edxn_prg_t *)calloc(1, sizeof(*prg));
    if (edxn_prg_parse(prg, buf, 64) != EDXN_OK) { free(prg); free(buf); return EDXN_ERR_INVALID_PRG; }
    *out_prg = prg; *out_bytes = buf;
    return EDXN_OK;
}

/* A synthetic SGBD with two jobs, hand-assembled:
     WIRE: xsend S0,"\x01\x02" ; xsend S1,"\x03" ; eoj
     IGN : xignit B0 ; eoj            (am: reg S=1 / imm str=8 -> 0x18; reg AB=2 -> 0x20) */
static const uint8_t WIRE_CODE[] = {
    0x2A, 0x18, 0x1C, 0x02, 0x00, 0x01, 0x02,
    0x2A, 0x18, 0x1D, 0x01, 0x00, 0x03,
    0x1D, 0x00,
    0x72, 0x20, 0x00,
    0x1D, 0x00,
    0x28, 0x80, 0x06, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00,   /* xsetpar: 3 params */
    0x1D, 0x00,
    0x6B, 0x50, 0x02,                                             /* wait 2 (s) */
    0x1D, 0x00
};
static edxn_error_t wire_loader(void *ctx, const char *name, edxn_prg_t **out_prg, uint8_t **out_bytes) {
    (void)ctx; (void)name;
    uint8_t *code = (uint8_t *)malloc(sizeof(WIRE_CODE));
    memcpy(code, WIRE_CODE, sizeof(WIRE_CODE));
    edxn_prg_t *prg = (edxn_prg_t *)calloc(1, sizeof(*prg));
    prg->header.version = 1;
    prg->code = code;
    prg->code_len = sizeof(WIRE_CODE);
    prg->job_count = 4;
    prg->jobs = (edxn_prg_job_t *)calloc(4, sizeof(edxn_prg_job_t));
    strcpy(prg->jobs[0].name, "WIRE"); prg->jobs[0].code_offset = 0;
    strcpy(prg->jobs[1].name, "IGN");  prg->jobs[1].code_offset = 15;
    strcpy(prg->jobs[2].name, "SETP"); prg->jobs[2].code_offset = 20;
    strcpy(prg->jobs[3].name, "SLP"); prg->jobs[3].code_offset = 32;
    *out_prg = prg; *out_bytes = code;
    return EDXN_OK;
}

static void expect_s(const probe_ediabas_t *p, int reg, const uint8_t *want, size_t n) {
    size_t len;
    const uint8_t *got = edxn_reg_get_s(&probe_ediabas_vm(p)->vm.regs, reg, &len);
    assert(len == n && memcmp(got, want, n) == 0);
}

/* The scripted async host: answers each parked request, counts them. */
static void test_async_exchange(void) {
    probe_ediabas_host_t host = {0};
    host.async = 1;
    host.caps = PROBE_CAP_ALL;
    host.sgbd_loader = wire_loader;
    probe_ediabas_t *p = probe_ediabas_new(&host);
    assert(probe_ediabas_load_sgbd(p, "WIRE") == PROBE_DONE);

    size_t n;
    assert(probe_ediabas_exec(p, "WIRE", "", NULL, 0) == PROBE_WAIT_EXCHANGE);
    assert(probe_ediabas_req_op(p) == PROBE_OP_SEND);
    const uint8_t *rq = probe_ediabas_req_bytes(p, &n);
    assert(n == 2 && rq[0] == 1 && rq[1] == 2);
    assert(probe_ediabas_req_resp_cap(p) == 256);

    /* resume before the host answers must not advance or re-send */
    assert(probe_ediabas_resume(p) == PROBE_WAIT_EXCHANGE);
    assert(probe_ediabas_req_op(p) == PROBE_OP_SEND);

    const uint8_t r0[] = {0xAA, 0xBB};
    probe_ediabas_reply(p, 0, 0, r0, sizeof(r0));
    assert(probe_ediabas_resume(p) == PROBE_WAIT_EXCHANGE);
    rq = probe_ediabas_req_bytes(p, &n);
    assert(n == 1 && rq[0] == 3);            /* the second xsend, not a repeat of the first */

    const uint8_t r1[] = {0xCC};
    probe_ediabas_reply(p, 0, 0, r1, sizeof(r1));
    assert(probe_ediabas_resume(p) == PROBE_DONE);
    expect_s(p, 0, r0, sizeof(r0));
    expect_s(p, 1, r1, sizeof(r1));

    /* value-returning op */
    assert(probe_ediabas_exec(p, "IGN", "", NULL, 0) == PROBE_WAIT_EXCHANGE);
    assert(probe_ediabas_req_op(p) == PROBE_OP_IGNITION_MV);
    probe_ediabas_reply(p, 0, 150, NULL, 0);
    assert(probe_ediabas_resume(p) == PROBE_DONE);
    assert(edxn_reg_get_b(&probe_ediabas_vm(p)->vm.regs, 0) == 150);

    /* one opcode, three calls: each answered once, in order, none repeated */
    assert(probe_ediabas_exec(p, "SETP", "", NULL, 0) == PROBE_WAIT_EXCHANGE);
    for (uint32_t i = 0; i < 3; i++) {
        assert(probe_ediabas_req_op(p) == PROBE_OP_SET_PARAM);
        assert(probe_ediabas_req_arg0(p) == i && probe_ediabas_req_arg1(p) == i + 1);
        probe_ediabas_reply(p, 0, 0, NULL, 0);
        assert(probe_ediabas_resume(p) == (i < 2 ? PROBE_WAIT_EXCHANGE : PROBE_DONE));
    }

    /* delay: the host sleeps, the VM does not */
    assert(probe_ediabas_exec(p, "SLP", "", NULL, 0) == PROBE_WAIT_TIME);
    assert(probe_ediabas_req_ms(p) == 2000);
    probe_ediabas_reply(p, 0, 0, NULL, 0);
    assert(probe_ediabas_resume(p) == PROBE_DONE);

    /* interface failure aborts the job (no error trap set by the SGBD) */
    assert(probe_ediabas_exec(p, "WIRE", "", NULL, 0) == PROBE_WAIT_EXCHANGE);
    probe_ediabas_reply(p, 1, 0, NULL, 0);
    assert(probe_ediabas_resume(p) == PROBE_ERROR);
    assert(probe_ediabas_last_error(p) == EDXN_ERR_TRANSPORT);

    /* and the handle is reusable afterwards */
    assert(probe_ediabas_exec(p, "WIRE", "", NULL, 0) == PROBE_WAIT_EXCHANGE);
    probe_ediabas_free(p);
    printf("  PASS: test_async_exchange\n");
}

/* A .grp: INITIALISIERUNG (nothing) + IDENTIFIKATION (one xsend, then VARIANTE = "WIRE").
   Its sgbd_loader serves "WIRE" through the suspension protocol, as the real proxy does. */
static edxn_io_t *g_io;
static edxn_error_t grp_loader(void *ctx, const char *name, edxn_prg_t **out_prg, uint8_t **out_bytes) {
    (void)ctx;
    if (strcmp(name, "WIRE") == 0) {
        edxn_error_t e; uint32_t v;
        if (!edxn_io_call(g_io, PROBE_OP_LOAD_FILE, PROBE_FILE_SGBD, 0, (const uint8_t *)name,
                          strlen(name) + 1, 0, &e, &v))
            return e;
        if (e != EDXN_OK) return e;
        return wire_loader(NULL, name, out_prg, out_bytes);
    }
    static const uint8_t code[] = {
        0x1D, 0x00,
        0x2A, 0x18, 0x1C, 0x01, 0x00, 0x09,
        0x39, 0x88, 0x08, 0x00, 'V','A','R','I','A','N','T','E', 0x04, 0x00, 'W','I','R','E',
        0x1D, 0x00
    };
    uint8_t *c = (uint8_t *)malloc(sizeof(code));
    memcpy(c, code, sizeof(code));
    edxn_prg_t *prg = (edxn_prg_t *)calloc(1, sizeof(*prg));
    prg->header.version = 0;
    prg->code = c; prg->code_len = sizeof(code);
    prg->job_count = 2;
    prg->jobs = (edxn_prg_job_t *)calloc(2, sizeof(edxn_prg_job_t));
    strcpy(prg->jobs[0].name, "INITIALISIERUNG"); prg->jobs[0].code_offset = 0;
    strcpy(prg->jobs[1].name, "IDENTIFIKATION");  prg->jobs[1].code_offset = 2;
    *out_prg = prg; *out_bytes = c;
    return EDXN_OK;
}

/* exec on a .grp: INIT, IDENT (wire), variant fetch (file), then the user's job (wire) -
   four parks across three different stages of the exec state machine. */
static void test_async_grp_swap(void) {
    probe_ediabas_host_t host = {0};
    host.async = 1;
    host.sgbd_loader = grp_loader;
    probe_ediabas_t *p = probe_ediabas_new(&host);
    g_io = probe_ediabas_vm(p)->vm.io;
    assert(probe_ediabas_load_sgbd(p, "grp") == PROBE_DONE);

    assert(probe_ediabas_exec(p, "WIRE", "", NULL, 0) == PROBE_WAIT_EXCHANGE);   /* IDENT's xsend */
    size_t n;
    const uint8_t *rq = probe_ediabas_req_bytes(p, &n);
    assert(n == 1 && rq[0] == 9);
    probe_ediabas_reply(p, 0, 0, (const uint8_t *)"\x55", 1);

    assert(probe_ediabas_resume(p) == PROBE_WAIT_FILE);                          /* swap to variant */
    assert(strcmp((const char *)probe_ediabas_req_bytes(p, &n), "WIRE") == 0);
    probe_ediabas_reply_file(p, 0, (const uint8_t *)"x", 1);

    assert(probe_ediabas_resume(p) == PROBE_WAIT_EXCHANGE);                      /* user job on the variant */
    rq = probe_ediabas_req_bytes(p, &n);
    assert(n == 2 && rq[0] == 1 && rq[1] == 2);
    probe_ediabas_reply(p, 0, 0, (const uint8_t *)"\xAA", 1);
    assert(probe_ediabas_resume(p) == PROBE_WAIT_EXCHANGE);
    probe_ediabas_reply(p, 0, 0, (const uint8_t *)"\xBB", 1);
    assert(probe_ediabas_resume(p) == PROBE_DONE);
    const edxn_result_entry_t *v = edxn_ediabas_find_result(probe_ediabas_vm(p), "VARIANTE", 0);
    assert(v && v->value.bin.len == 4 && memcmp(v->value.bin.data, "WIRE", 4) == 0);   /* swapped */
    probe_ediabas_free(p);
    printf("  PASS: test_async_grp_swap\n");
}

/* WAIT_FILE: no loader supplied, so the SGBD bytes come from the host. */
static void test_async_file(void) {
    probe_ediabas_host_t host = {0};
    host.async = 1;
    probe_ediabas_t *p = probe_ediabas_new(&host);
    assert(probe_ediabas_load_sgbd(p, "ecu/Ms430Ds0.prg") == PROBE_WAIT_FILE);
    assert(probe_ediabas_req_op(p) == PROBE_OP_LOAD_FILE);
    assert(probe_ediabas_req_file_kind(p) == PROBE_FILE_SGBD);
    size_t n;
    const uint8_t *nm = probe_ediabas_req_bytes(p, &n);
    assert(strcmp((const char *)nm, "ecu/Ms430Ds0.prg") == 0 && n == strlen("ecu/Ms430Ds0.prg") + 1);

    uint8_t prg[64] = {'P', 'R', 'G', 0, 1, 0, 0, 0, 32, 0, 0, 0, 0, 0, 0, 0, 32, 0, 0, 0, 0, 0, 0, 0, 32};
    probe_ediabas_reply_file(p, 0, prg, sizeof(prg));
    assert(probe_ediabas_resume(p) == PROBE_DONE);
    const edxn_result_entry_t *v = edxn_result_find(edxn_ediabas_get_system_results(probe_ediabas_vm(p)), "VARIANTE");
    assert(v && v->value.bin.len == 8 && memcmp(v->value.bin.data, "MS430DS0", 8) == 0);
    assert(probe_ediabas_exec(p, "NOPE", "", NULL, 0) == PROBE_ERROR);   /* usable afterwards */

    /* a failed fetch is an error, not a hang */
    probe_ediabas_free(p);
    p = probe_ediabas_new(&host);
    assert(probe_ediabas_load_sgbd(p, "x") == PROBE_WAIT_FILE);
    probe_ediabas_reply_file(p, 1, NULL, 0);
    assert(probe_ediabas_resume(p) == PROBE_ERROR);
    assert(probe_ediabas_last_error(p) == EDXN_ERR_FILE_IO);
    probe_ediabas_free(p);
    printf("  PASS: test_async_file\n");
}

/* FILE: fopen L0,"f.txt" ; freadln S0,L0 ; fread L1,L0 ; ftellln L2,L0 ; ftell L3,L0 ;
         fseekln L0,#1 ; freadln S1,L0 ; fclose L0 ; eoj */
static const uint8_t FILE_CODE[] = {
    0x60, 0x48, 0x18, 0x05, 0x00, 'f', '.', 't', 'x', 't',
    0x62, 0x14, 0x1C, 0x18,
    0x61, 0x44, 0x19, 0x18,
    0x66, 0x44, 0x1A, 0x18,
    0x65, 0x44, 0x1B, 0x18,
    0x64, 0x45, 0x18, 0x01,
    0x62, 0x14, 0x1D, 0x18,
    0x59, 0x40, 0x18,
    0x1D, 0x00
};
static const char FILE_TEXT[] = "AB\r\nCD\n";
static edxn_error_t file_job_loader(void *ctx, const char *name, edxn_prg_t **out_prg, uint8_t **out_bytes) {
    (void)ctx; (void)name;
    uint8_t *code = (uint8_t *)malloc(sizeof(FILE_CODE));
    memcpy(code, FILE_CODE, sizeof(FILE_CODE));
    edxn_prg_t *prg = (edxn_prg_t *)calloc(1, sizeof(*prg));
    prg->header.version = 1;
    prg->code = code;
    prg->code_len = sizeof(FILE_CODE);
    prg->job_count = 1;
    prg->jobs = (edxn_prg_job_t *)calloc(1, sizeof(edxn_prg_job_t));
    strcpy(prg->jobs[0].name, "FILE");
    *out_prg = prg; *out_bytes = code;
    return EDXN_OK;
}
static int file_loads;
static edxn_error_t data_loader(void *ctx, const char *path, uint8_t **out, size_t *len) {
    (void)ctx;
    file_loads++;
    if (strcmp(path, "f.txt") != 0) return EDXN_ERR_FILE_IO;
    *out = (uint8_t *)malloc(sizeof(FILE_TEXT) - 1);
    memcpy(*out, FILE_TEXT, sizeof(FILE_TEXT) - 1);
    *len = sizeof(FILE_TEXT) - 1;
    return EDXN_OK;
}
static void expect_file_regs(const probe_ediabas_t *p) {
    const edxn_registers_t *r = &probe_ediabas_vm(p)->vm.regs;
    expect_s(p, 0, (const uint8_t *)"AB", 2);
    assert(edxn_reg_get_l(r, 1) == 'C');
    assert(edxn_reg_get_l(r, 2) == 1);       /* one newline before pos 5 */
    assert(edxn_reg_get_l(r, 3) == 5);
    expect_s(p, 1, (const uint8_t *)"CD", 2);
}

/* 2c: fopen data files come from the host — a sync file_loader, or PROBE_WAIT_FILE in async mode. */
static void test_file_ops(void) {
    probe_ediabas_host_t host = {0};
    host.sgbd_loader = file_job_loader;
    host.file_loader = data_loader;
    probe_ediabas_t *p = probe_ediabas_new(&host);
    assert(probe_ediabas_load_sgbd(p, "f") == PROBE_DONE);
    assert(probe_ediabas_exec(p, "FILE", "", NULL, 0) == PROBE_DONE);
    expect_file_regs(p);
    assert(file_loads == 1);
    assert(!probe_ediabas_vm(p)->vm.files[0].used);   /* fclose released it */
    probe_ediabas_free(p);

    host.async = 1;
    host.file_loader = NULL;
    p = probe_ediabas_new(&host);
    assert(probe_ediabas_load_sgbd(p, "f") == PROBE_DONE);
    assert(probe_ediabas_exec(p, "FILE", "", NULL, 0) == PROBE_WAIT_FILE);
    assert(probe_ediabas_req_op(p) == PROBE_OP_LOAD_FILE);
    assert(probe_ediabas_req_file_kind(p) == PROBE_FILE_DATA);
    size_t n;
    assert(strcmp((const char *)probe_ediabas_req_bytes(p, &n), "f.txt") == 0);
    probe_ediabas_reply_file(p, 0, (const uint8_t *)FILE_TEXT, sizeof(FILE_TEXT) - 1);
    assert(probe_ediabas_resume(p) == PROBE_DONE);
    expect_file_regs(p);

    /* a refused file is handle -1, the job still finishes */
    assert(probe_ediabas_exec(p, "FILE", "", NULL, 0) == PROBE_WAIT_FILE);
    probe_ediabas_reply_file(p, 1, NULL, 0);
    assert(probe_ediabas_resume(p) == PROBE_DONE);
    assert((int32_t)edxn_reg_get_l(&probe_ediabas_vm(p)->vm.regs, 0) == -1);

    /* an empty file is a file (handle 0, reads hit EOF), same as the stdio loader */
    assert(probe_ediabas_exec(p, "FILE", "", NULL, 0) == PROBE_WAIT_FILE);
    probe_ediabas_reply_file(p, 0, NULL, 0);
    assert(probe_ediabas_resume(p) == PROBE_DONE);
    assert(edxn_reg_get_l(&probe_ediabas_vm(p)->vm.regs, 0) == 0);
    assert(edxn_reg_get_l(&probe_ediabas_vm(p)->vm.regs, 3) == 0);   /* ftell */
    probe_ediabas_free(p);

    /* sync stdio default: an empty file opens; a missing one is -1 */
    FILE *fp = fopen("f.txt", "wb"); assert(fp); fclose(fp);
    host.async = 0;
    host.file_loader = NULL;
    p = probe_ediabas_new(&host);
    assert(probe_ediabas_load_sgbd(p, "f") == PROBE_DONE);
    assert(probe_ediabas_exec(p, "FILE", "", NULL, 0) == PROBE_DONE);
    assert(edxn_reg_get_l(&probe_ediabas_vm(p)->vm.regs, 0) == 0);
    remove("f.txt");
    assert(probe_ediabas_exec(p, "FILE", "", NULL, 0) == PROBE_DONE);
    assert((int32_t)edxn_reg_get_l(&probe_ediabas_vm(p)->vm.regs, 0) == -1);
    probe_ediabas_free(p);
    printf("  PASS: test_file_ops\n");
}

/* TABX: tabsetex "T","ext.prg" twice ; eoj. The external table file comes over PROBE_WAIT_FILE (PROBE_FILE_TABLE)
   and is cached by name, so the second tabsetex does not fetch again. */
static const uint8_t TABX_CODE[] = {
    0xAA, 0x88, 0x02, 0x00, 'T', 0x00, 0x08, 0x00, 'e', 'x', 't', '.', 'p', 'r', 'g', 0x00,
    0xAA, 0x88, 0x02, 0x00, 'T', 0x00, 0x08, 0x00, 'e', 'x', 't', '.', 'p', 'r', 'g', 0x00,
    0x1D, 0x00
};
static edxn_error_t tabx_loader(void *ctx, const char *name, edxn_prg_t **out_prg, uint8_t **out_bytes) {
    (void)ctx; (void)name;
    uint8_t *code = (uint8_t *)malloc(sizeof(TABX_CODE));
    memcpy(code, TABX_CODE, sizeof(TABX_CODE));
    edxn_prg_t *prg = (edxn_prg_t *)calloc(1, sizeof(*prg));
    prg->header.version = 1;
    prg->code = code;
    prg->code_len = sizeof(TABX_CODE);
    prg->job_count = 1;
    prg->jobs = (edxn_prg_job_t *)calloc(1, sizeof(edxn_prg_job_t));
    strcpy(prg->jobs[0].name, "TABX");
    *out_prg = prg; *out_bytes = code;
    return EDXN_OK;
}

static void test_async_tabsetex(void) {
    probe_ediabas_host_t host = {0};
    host.async = 1;
    host.sgbd_loader = tabx_loader;           /* SGBD sync, table file async */
    probe_ediabas_t *p = probe_ediabas_new(&host);
    assert(probe_ediabas_load_sgbd(p, "t") == PROBE_DONE);
    assert(probe_ediabas_exec(p, "TABX", "", NULL, 0) == PROBE_WAIT_FILE);
    assert(probe_ediabas_req_file_kind(p) == PROBE_FILE_TABLE);
    size_t n;
    assert(strcmp((const char *)probe_ediabas_req_bytes(p, &n), "ext.prg") == 0);
    uint8_t ext[64] = {'P', 'R', 'G', 0, 1, 0, 0, 0, 32, 0, 0, 0, 0, 0, 0, 0, 32, 0, 0, 0, 0, 0, 0, 0, 32};
    probe_ediabas_reply_file(p, 0, ext, sizeof(ext));
    assert(probe_ediabas_resume(p) == PROBE_DONE);   /* second tabsetex hit the cache: no second WAIT_FILE */
    const edxn_vm_t *vm = &probe_ediabas_vm(p)->vm;
    assert(vm->external_tables_prg && strcmp(vm->external_tables_name, "ext.prg") == 0);
    assert(vm->table_state.source_prg == vm->external_tables_prg);
    assert(vm->table_state.table_idx == -1 && vm->flags.z);   /* "T" is not in the (empty) external file */
    probe_ediabas_free(p);
    printf("  PASS: test_async_tabsetex\n");
}

int main(void) {
    assert(probe_abi_version() == PROBE_ABI_VERSION);

    probe_ediabas_t *p = probe_ediabas_new(NULL);
    assert(p);
    assert(probe_ediabas_load_sgbd(p, "X") == PROBE_ERROR);   /* no loader */
    assert(probe_ediabas_last_error(p) == EDXN_ERR_FILE_IO);
    probe_ediabas_free(p);

    probe_ediabas_host_t host = {0};
    host.sgbd_loader = loader;
    p = probe_ediabas_new(&host);
    assert(probe_ediabas_load_sgbd(p, "ecu/Ms430Ds0.prg") == PROBE_DONE);
    assert(probe_ediabas_exec(p, "NO_SUCH_JOB", "", NULL, 0) == PROBE_ERROR);
    assert(probe_ediabas_last_error(p) == EDXN_ERR_JOB_NOT_FOUND);
    assert(probe_ediabas_resume(p) == PROBE_ERROR);
    probe_ediabas_free(p);
    printf("  PASS: test_probe\n");
    test_async_exchange();
    test_async_file();
    test_async_grp_swap();
    test_file_ops();
    test_async_tabsetex();
    return 0;
}
