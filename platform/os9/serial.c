/* OS-9 K-line transport: placeholder until the /t1 (or /dc) backend is
   written. Creating one fails, so jobs run offline only. */
#include "ediabasx/serial.h"
#include <stdio.h>

edxn_serial_t *edxn_serial_create(const char *port) {
    fprintf(stderr, "K-line on %s: not in this build yet\n", port);
    return NULL;
}
void edxn_serial_destroy(edxn_serial_t *s) { (void)s; }
edxn_transport_t *edxn_serial_transport(edxn_serial_t *s) { (void)s; return NULL; }
