/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 *
 * The committed atom and BIF tables (libbeam/generated/atoms) compile, keep
 * OTP's predefined atoms, and append libbeam's own atoms after them.
 */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define make_atom(index) ((size_t)(index))
#include "beam_atoms_generated.h"
#include "beam_atoms_generated.inc"
#include "beam_bif_ids_generated.h"

static int failures = 0;
#define CHECK(condition) \
    do { if (!(condition)) { fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); ++failures; } } while (0)

int main(void) {
    const size_t count = sizeof(beam_predefined_names) / sizeof(beam_predefined_names[0]);
    CHECK(count > 3);
    CHECK(beam_predefined_names[count - 1] == NULL);
    CHECK(am_set_cookie == count - 4);
    CHECK(am_load_module == count - 3);
    CHECK(am_spawn_monitor == count - 2);
    CHECK(strcmp(beam_predefined_names[am_spawn_monitor], "spawn_monitor") == 0);
    CHECK(strcmp(beam_predefined_names[am_set_cookie], "set_cookie") == 0);
    CHECK(strcmp(beam_predefined_names[am_load_module], "load_module") == 0);
    CHECK(strcmp(beam_predefined_names[am_true], "true") == 0);
    CHECK(strcmp(beam_predefined_names[am_false], "false") == 0);
    CHECK(BIF_self_0 < BIF_SIZE);
    return failures ? 1 : 0;
}
