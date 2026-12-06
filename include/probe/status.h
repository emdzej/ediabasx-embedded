#ifndef PROBE_STATUS_H
#define PROBE_STATUS_H

/*
 * PROBE suspension protocol, shared by the BEST/2 VM (ediabas) and the IPO VM (inpa).
 * See docs/native-abi.md section 3. Header-only, C99, no dependencies.
 *
 * A VM that needs the outside world returns a PROBE_WAIT_* status and parks;
 * the host answers with exactly one reply and resumes. Blocking targets
 * (POSIX, ESP32, OS-9) service each wait synchronously in a loop.
 */

#define PROBE_ABI_MAJOR 0
#define PROBE_ABI_MINOR 1
#define PROBE_ABI_VERSION ((PROBE_ABI_MAJOR << 16) | PROBE_ABI_MINOR)

typedef enum {
    PROBE_DONE = 0,       /* finished; read the result */
    PROBE_ERROR,          /* failed; see the VM's last-error getter */
    PROBE_WAIT_EXCHANGE,  /* send request, collect response (wire) */
    PROBE_WAIT_FILE,      /* need the bytes of a named file */
    PROBE_WAIT_TIME,      /* sleep / wake-me-at */
    PROBE_WAIT_UI,        /* IPO only: a dialog needs the user's answer */
    PROBE_WAIT_JOB        /* IPO only: an EDIABAS job the host must run */
} probe_status_t;

/* What a PROBE_WAIT_EXCHANGE asks the host to do on the wire / interface. */
typedef enum {
    PROBE_OP_NONE = 0,
    PROBE_OP_CONNECT,
    PROBE_OP_DISCONNECT,
    PROBE_OP_SET_PARAM,     /* arg0 = index, arg1 = value */
    PROBE_OP_SET_ANSWER_LEN,/* req = uint16 LE lengths */
    PROBE_OP_SEND,          /* req -> resp */
    PROBE_OP_SEND_FREQ,     /* req */
    PROBE_OP_RECV_FREQ,     /* -> resp */
    PROBE_OP_STOP_FREQ,
    PROBE_OP_BOOT,
    PROBE_OP_RESET,
    PROBE_OP_GET_PORT,      /* arg0 = port -> value */
    PROBE_OP_GET_PARAM,     /* arg0 = index -> value */
    PROBE_OP_IGNITION_MV,   /* -> value */
    PROBE_OP_BATTERY_MV,    /* -> value */
    PROBE_OP_LOOP_TEST,     /* -> value */
    PROBE_OP_SET_PROG_V,    /* arg0 = mV */
    PROBE_OP_RAW,           /* req -> resp, bypass framing */
    PROBE_OP_SET_PORT,      /* arg0 = port, arg1 = value */
    PROBE_OP_SI_RELAIS,     /* arg0 = ms */
    PROBE_OP_WAIT_MS,       /* arg0 = ms: the host sleeps (PROBE_WAIT_TIME) */
    PROBE_OP_LOAD_FILE      /* arg0 = probe_file_kind_t, req = NUL-terminated name (PROBE_WAIT_FILE) */
} probe_wire_op_t;

typedef enum {
    PROBE_FILE_SGBD = 0,
    PROBE_FILE_TABLE,
    PROBE_FILE_INI,
    PROBE_FILE_IPO,
    PROBE_FILE_DATA
} probe_file_kind_t;

#endif
