/*
 * notes.h -- what the values of the eBPF variants are not (D45).
 *
 * A value can be right and still not be what its column seems to say: a share
 * of a guess, or of a part of the work only. The profiler says so once, at the
 * start, on stderr, as v2.1 does.
 */

#ifndef INTP_NOTES_H
#define INTP_NOTES_H

#include <stdbool.h>

#include "detect.h"
#include "hardware.h"

/* What v3, v3.2 and v3.3 have in common. caps: with the limits that the user
 * gave in the place of those that were found; mem_bw_given: whether that of the
 * memory is one. */
void print_notes(const system_capabilities_t *caps, const struct hw *hw,
                 bool mem_bw_given);

#endif /* INTP_NOTES_H */
