/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Exact opcode-profile regression: cataloging an OTP form is not admission.
 */
#include "process_internal.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "CHECK %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        abort(); \
    } \
} while (0)

int main(void)
{
    CHECK(beam_instruction_supported(op_set_tuple_element_sSP));
    CHECK(beam_instruction_supported(op_i_bs_match_string_xfWW));
    CHECK(beam_instruction_supported(op_i_bxor_jssd));
    CHECK(beam_instruction_supported(op_i_int_bnot_jSd));
    CHECK(beam_instruction_supported(op_i_m_div_jssd));
    CHECK(beam_instruction_supported(op_call_error_handler));
    CHECK(beam_instruction_supported(op_call_light_bif_be));
    CHECK(beam_instruction_supported(op_call_light_bif_only_be));
    CHECK(beam_instruction_supported(op_i_bs_get_binary_all2_xfttd));
    CHECK(beam_instruction_supported(op_i_bs_get_binary_all2_yfttd));
    CHECK(beam_instruction_supported(op_i_bs_get_binary_imm2_xftWd));
    CHECK(beam_instruction_supported(op_i_bs_get_binary_imm2_yftWd));
    CHECK(beam_instruction_supported(op_i_disabled_line_breakpoint_t));
    CHECK(beam_instruction_supported(op_i_enabled_line_breakpoint_t));
    CHECK(beam_instruction_supported(op_i_is_native_record_fxaa));
    CHECK(beam_instruction_supported(op_i_is_native_record_fyaa));
    CHECK(beam_instruction_supported(op_i_is_record_accessible_fx));
    CHECK(beam_instruction_supported(op_i_is_record_accessible_fy));
    CHECK(beam_instruction_supported(op_i_is_wildcard_record_accessible_fxa));
    CHECK(beam_instruction_supported(op_i_is_wildcard_record_accessible_fya));
    CHECK(beam_instruction_supported(op_i_get_record_elements_jxI));
    CHECK(beam_instruction_supported(op_i_get_record_elements_jyI));
    CHECK(beam_instruction_supported(op_i_get_local_record_field_jxaad));
    CHECK(beam_instruction_supported(op_i_get_local_record_field_jyaad));
    CHECK(beam_instruction_supported(op_i_get_record_field_jxcad));
    CHECK(beam_instruction_supported(op_i_get_record_field_jycad));
    CHECK(beam_instruction_supported(op_padding));
    CHECK(beam_instruction_supported(op_system_limit_body));
    CHECK(beam_instruction_supported(op_trace_jump_W));
    CHECK(beam_instruction_supported(op_i_return_to_trace));
    CHECK(beam_instruction_supported(op_return_trace));
    CHECK(beam_instruction_supported(op_i_call_trace_return));
    CHECK(beam_instruction_supported(op_i_line_breakpoint_cleanup));
    CHECK(beam_instruction_supported(op_i_debug_breakpoint));
    CHECK(beam_instruction_supported(op_i_generic_breakpoint));
    CHECK(beam_instruction_supported(op_i_bs_get_integer_small_imm_xWftx));
    CHECK(beam_instruction_supported(op_i_bs_get_integer_small_imm_yWftx));
    CHECK(beam_instruction_supported(op_i_bs_get_integer_imm_xWtftx));
    CHECK(beam_instruction_supported(op_i_bs_get_integer_imm_yWtftx));
    puts("OPCODE_PROFILE_OK set_tuple_element=supported match_string=supported");
    return 0;
}
