/* OS-9 K-line transport: DS2 over a raw K-line (a pass-through cable such
   as NavX's Link Lite: every byte sent comes back as an echo).

   On the unit the port is "/t1": it's taken from navxd with its line claim
   (navx-firmware navxd/line.h) and given back on disconnect; while edx has
   it, navxd's link is deaf. Any other name ("/kline" on the NavX emulator)
   is opened as it is.

   Timing is in the kernel's 10 ms ticks. DS2 at 9600 8E1 works through
   the driver; there's no baud code for KWP's 10400. */

#include <navx/os9.h> /* first: it defines NULL before stddef.h does */
#include "ediabasx/serial.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "line.h"

#define FRAME_MAX 1024
#define ADD_REC_TIMEOUT 20
#define ECHO_TIMEOUT 250
#define CLAIM_TICKS 100 /* navxd hands t1 over within a 100 ms round */

struct edxn_serial {
    edxn_transport_t base;
    int path;
    bool connected;
    bool claimed; /* t1 from navxd: give it back */
    char port[64];

    uint16_t concept;
    uint32_t baud_rate;
    uint32_t timeout_std;
    uint32_t regen_time;
    uint32_t timeout_tel_end;
    uint32_t interbyte_time;
    bool checksum_by_user;
    bool checksum_no_check;
    bool has_echo;
    uint8_t comm_repeats;

    uint32_t last_activity;
};

/* The frames on stderr: build with -DEDXN_TRACE (OS-9 has no environment for EDXN_TRACE). */
static bool tracing(void) {
#ifdef EDXN_TRACE
    return true;
#else
    return false;
#endif
}

static uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)ts.tv_sec * 1000u + (uint32_t)(ts.tv_nsec / 1000000);
}

static void sleep_ms(uint32_t ms) {
    if (ms) os9_sleep((ms + 9) / 10);
}

static uint8_t xor_checksum(const uint8_t *data, size_t len) {
    uint8_t cs = 0;
    for (size_t i = 0; i < len; i++) cs ^= data[i];
    return cs;
}

static void ds2_trace(const char *tag, const uint8_t *data, size_t len) {
    if (!tracing()) return;
    fprintf(stderr, "[ds2] %s (%u):", tag, (unsigned)len);
    for (size_t i = 0; i < len && i < 64; i++) fprintf(stderr, " %02X", data[i]);
    fprintf(stderr, "\n");
}

/* Read up to `count` bytes within `timeout_ms`; the number read. */
static size_t timed_read(int path, uint8_t *buf, size_t count, uint32_t timeout_ms) {
    size_t got = 0;
    uint32_t start = now_ms();
    while (got < count) {
        int n = os9_ready(path);
        if (n > 0) {
            size_t want = count - got;
            if ((size_t)n < want) want = (size_t)n;
            int r = os9_read(path, buf + got, want);
            if (r <= 0) break;
            got += (size_t)r;
            continue;
        }
        if (now_ms() - start >= timeout_ms) break;
        os9_sleep(2); /* to the next tick: sleep(1) only yields on the real kernel, a spin */
    }
    return got;
}

static void flush_input(int path) {
    uint8_t junk[64];
    int n;
    while ((n = os9_ready(path)) > 0) {
        if (os9_read(path, junk, (size_t)n < sizeof junk ? (size_t)n : sizeof junk) <= 0) break;
    }
}

static struct line_mode line_mode_for(uint32_t baud) {
    struct line_mode m = { LINE_9600, LINE_EVEN, 0, 8 };
    if (baud == 19200) m.baud = LINE_19200;
    else if (baud == 38400) m.baud = LINE_38400;
    else if (baud == 57600) m.baud = LINE_57600;
    else if (baud == 115200) m.baud = LINE_115200;
    return m;
}

static edxn_error_t ds2_exchange(edxn_serial_t *s,
                                  const uint8_t *req, size_t req_len,
                                  uint8_t *resp, size_t *resp_len, size_t resp_cap) {
    static uint8_t frame[FRAME_MAX + 1], echo[FRAME_MAX + 1];
    if (req_len > FRAME_MAX) return EDXN_ERR_TRANSPORT;
    memcpy(frame, req, req_len);
    size_t frame_len = req_len;
    if (!s->checksum_by_user) frame[frame_len++] = xor_checksum(frame, req_len);

    if (s->regen_time > 0 && s->last_activity > 0) {
        uint32_t elapsed = now_ms() - s->last_activity;
        if (elapsed < s->regen_time) sleep_ms(s->regen_time - elapsed);
    }

    flush_input(s->path);
    ds2_trace("tx", frame, frame_len);

    if (s->interbyte_time > 0) {
        for (size_t i = 0; i < frame_len; i++) {
            if (os9_write(s->path, &frame[i], 1) != 1) return EDXN_ERR_TRANSPORT;
            if (i < frame_len - 1) sleep_ms(s->interbyte_time);
        }
    } else if (os9_write(s->path, frame, frame_len) != (int)frame_len) {
        return EDXN_ERR_TRANSPORT;
    }

    if (s->has_echo) {
        size_t n = timed_read(s->path, echo, frame_len, ECHO_TIMEOUT + ADD_REC_TIMEOUT);
        ds2_trace("echo", echo, n);
        if (n != frame_len || memcmp(echo, frame, frame_len) != 0) {
            if (tracing()) fprintf(stderr, "[ds2] echo: got %u of %u\n", (unsigned)n, (unsigned)frame_len);
            return EDXN_ERR_TRANSPORT;
        }
    }

    /* Concept 1, DS1 and DS2 are all DS2-framed: the length second (ediabasx's SerialInterface) */
    int hdr_len = 2;
    uint8_t hdr[3] = {0};
    size_t n = timed_read(s->path, hdr, (size_t)hdr_len, s->timeout_std + ADD_REC_TIMEOUT);
    if (n != (size_t)hdr_len) {
        if (tracing()) fprintf(stderr, "[ds2] hdr short: got %u, want %d\n", (unsigned)n, hdr_len);
        return EDXN_ERR_TRANSPORT;
    }
    ds2_trace("hdr", hdr, (size_t)hdr_len);

    int total = (int)hdr[1];
    if (total < hdr_len || (size_t)total > resp_cap) return EDXN_ERR_TRANSPORT;
    memcpy(resp, hdr, (size_t)hdr_len);

    int tail = total - hdr_len;
    if (tail > 0) {
        uint32_t t = (uint32_t)tail * 11u * 1000u / (s->baud_rate ? s->baud_rate : 9600) + s->timeout_tel_end + ADD_REC_TIMEOUT;
        if (t < s->timeout_std) t = s->timeout_std;
        if (timed_read(s->path, resp + hdr_len, (size_t)tail, t) != (size_t)tail) return EDXN_ERR_TRANSPORT;
    }
    ds2_trace("rx", resp, (size_t)total);

    if (!s->checksum_no_check && total >= 2 && resp[total - 1] != xor_checksum(resp, (size_t)(total - 1))) {
        if (tracing()) fprintf(stderr, "[ds2] checksum mismatch\n");
        return EDXN_ERR_TRANSPORT;
    }
    *resp_len = (size_t)total;
    s->last_activity = now_ms();
    return EDXN_OK;
}

/* t1 from navxd, on the first frame: a job that only asks the interface
 * (xbatt, xignit) never takes the line from navxd. */
static edxn_error_t claim_line(edxn_serial_t *s) {
    if (s->path >= 0) return EDXN_OK;
    struct line_mode m = line_mode_for(s->baud_rate);
    int p = line_claim(&m, CLAIM_TICKS);
    if (p < 0) {
        fprintf(stderr, "K-line: navxd didn't hand t1 over (%d)\n", p);
        return EDXN_ERR_TRANSPORT;
    }
    s->path = p;
    s->claimed = true;
    flush_input(p);
    s->last_activity = 0;
    return EDXN_OK;
}

static edxn_error_t serial_connect(edxn_transport_t *t) {
    edxn_serial_t *s = (edxn_serial_t *)t;
    if (s->connected) return EDXN_OK;
    if (strcmp(s->port, "/t1") != 0) {
        struct line_mode m = line_mode_for(s->baud_rate);
        int p = os9_open(s->port, FAM_UPDATE);
        if (p < 0) return EDXN_ERR_TRANSPORT;
        s->path = p;
        line_set(p, &m); /* a device without scspiluart's options keeps its own */
        flush_input(s->path);
    }
    s->connected = true;
    s->last_activity = 0;
    return EDXN_OK;
}

static void serial_disconnect(edxn_transport_t *t) {
    edxn_serial_t *s = (edxn_serial_t *)t;
    if (s->path >= 0) {
        if (s->claimed) line_release(s->path);
        else os9_close(s->path);
    }
    s->path = -1;
    s->claimed = false;
    s->connected = false;
}

static edxn_error_t serial_send(edxn_transport_t *t,
                                 const uint8_t *req, size_t req_len,
                                 uint8_t *resp, size_t *resp_len, size_t resp_cap) {
    edxn_serial_t *s = (edxn_serial_t *)t;
    if (!s->connected) return EDXN_ERR_TRANSPORT;
    if (claim_line(s) != EDXN_OK) return EDXN_ERR_TRANSPORT;
    edxn_error_t err = EDXN_ERR_TRANSPORT;
    for (int i = 0; i <= s->comm_repeats; i++) {
        err = ds2_exchange(s, req, req_len, resp, resp_len, resp_cap);
        if (err == EDXN_OK) return EDXN_OK;
        if (i < s->comm_repeats) {
            sleep_ms(100); /* a late echo or reply still on its way would pass for the next answer */
            flush_input(s->path);
        }
    }
    return err;
}

static edxn_error_t serial_set_parameter(edxn_transport_t *t, uint16_t param, uint32_t value) {
    edxn_serial_t *s = (edxn_serial_t *)t;
    if (tracing()) fprintf(stderr, "[ds2] set_parameter(%u, %u)\n", (unsigned)param, (unsigned)value);
    switch (param) {
    case 0: s->concept = (uint16_t)value; break;
    case 1:
        s->baud_rate = value;
        if (s->path >= 0) {
            struct line_mode m = line_mode_for(value);
            line_set(s->path, &m);
        }
        break;
    case 5: s->timeout_std = value; break;
    case 6: s->regen_time = value; break;
    case 7: s->timeout_tel_end = value; break;
    case 8: s->interbyte_time = value; break;
    case 9: s->checksum_by_user = value != 0; break;
    case 0x8042: s->comm_repeats = (uint8_t)(value & 0xff); break;
    default: break;
    }
    return EDXN_OK;
}

/* xraw: commands to the interface itself (ADS / EDIC: FA …, as UTILITY's
 * STATUS_ZUENDUNG sends). A plain K-line cable has none, and they mustn't
 * go out on the K-line or take t1 from navxd: refused, as a cable without
 * them answers. */
static edxn_error_t serial_raw_data(edxn_transport_t *t, const uint8_t *req, size_t req_len, uint8_t *resp, size_t *resp_len, size_t resp_cap) {
    (void)t, (void)req, (void)req_len, (void)resp, (void)resp_cap;
    *resp_len = 0;
    return EDXN_ERR_TRANSPORT;
}

static bool serial_is_connected(edxn_transport_t *t) { return ((edxn_serial_t *)t)->connected; }

static edxn_error_t serial_reset(edxn_transport_t *t) {
    serial_disconnect(t);
    return serial_connect(t);
}

static const char *serial_interface_type(edxn_transport_t *t) {
    (void)t;
    return "OBD";
}

static uint32_t serial_interface_version(edxn_transport_t *t) {
    (void)t;
    return 1;
}

static edxn_error_t serial_transmit_frequent(edxn_transport_t *t, const uint8_t *data, size_t len) {
    (void)t, (void)data, (void)len;
    return EDXN_OK;
}

static edxn_error_t serial_receive_frequent(edxn_transport_t *t, uint8_t *data, size_t *len, size_t cap) {
    (void)t, (void)data, (void)cap;
    *len = 0;
    return EDXN_OK;
}

static edxn_error_t serial_stop_frequent(edxn_transport_t *t) {
    (void)t;
    return EDXN_OK;
}

/* The vtable as initialised data: OS-9 code can't take a function's address itself. */
static const edxn_transport_t vtable = {
    .connect = serial_connect,
    .disconnect = serial_disconnect,
    .send = serial_send,
    .raw_data = serial_raw_data,
    .transmit_frequent = serial_transmit_frequent,
    .receive_frequent = serial_receive_frequent,
    .stop_frequent = serial_stop_frequent,
    .is_connected = serial_is_connected,
    .set_parameter = serial_set_parameter,
    .reset = serial_reset,
    .interface_type = serial_interface_type,
    .interface_version = serial_interface_version,
};

edxn_serial_t *edxn_serial_create(const char *port) {
    edxn_serial_t *s = (edxn_serial_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    strncpy(s->port, port, sizeof(s->port) - 1);
    s->path = -1;
    s->concept = 0x0001;
    s->baud_rate = 9600;
    s->timeout_std = 500;
    s->timeout_tel_end = 20;
    s->has_echo = true;
    s->base = vtable;
    s->base.ctx = s;
    return s;
}

void edxn_serial_destroy(edxn_serial_t *s) {
    if (!s) return;
    if (s->connected) serial_disconnect(&s->base);
    free(s);
}

edxn_transport_t *edxn_serial_transport(edxn_serial_t *s) { return &s->base; }

uint32_t edxn_serial_quiet_ms(edxn_serial_t *s) {
    if (!s || !s->claimed) return 0;
    return s->last_activity ? now_ms() - s->last_activity : 0xffffffffu;
}

void edxn_serial_release(edxn_serial_t *s) {
    if (!s || !s->claimed) return;
    line_release(s->path);
    s->path = -1;
    s->claimed = false;
}
