#ifndef PROBE_RESULTS_H
#define PROBE_RESULTS_H

/*
 * Result-set blob: how the results of an EDIABAS job travel from the BEST/2 VM to the IPO VM
 * when they are separate modules (WASM) or the host sits between them.
 *
 *   u16 set_count            (set 0 = the system set, then the data sets) — all little-endian
 *   per set:  u16 entry_count
 *   per entry: u8 kind (1 INT, 2 REAL, 3 TEXT, 4 BINARY — the IPX_R_* values of inpax/inpa.h)
 *              u8 name_len, name bytes (upper case, no NUL)
 *              INT/REAL: 8 bytes, IEEE-754 double, little-endian
 *              TEXT/BINARY: u32 length, bytes
 *
 * probe_ediabas_export_results() writes it, probe_inpa_reply_job() consumes it.
 */
#define PROBE_RESULT_INT    1
#define PROBE_RESULT_REAL   2
#define PROBE_RESULT_TEXT   3
#define PROBE_RESULT_BINARY 4

#endif
