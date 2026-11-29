#ifndef EDXN_SERIAL_H
#define EDXN_SERIAL_H

#include "transport.h"

typedef struct edxn_serial edxn_serial_t;

edxn_serial_t    *edxn_serial_create(const char *port);
void              edxn_serial_destroy(edxn_serial_t *s);
edxn_transport_t *edxn_serial_transport(edxn_serial_t *s);

/* OS-9, the unit's t1 (taken from navxd on the first frame, not on connect):
 * ms since the last frame while the line is held (0 when it isn't), and
 * giving it back to navxd while staying connected (the next frame takes it
 * again). */
uint32_t          edxn_serial_quiet_ms(edxn_serial_t *s);
void              edxn_serial_release(edxn_serial_t *s);

#endif
