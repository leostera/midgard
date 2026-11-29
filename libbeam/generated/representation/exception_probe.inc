/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Exact declarations selected from pinned OTP for flat-64 reference probes.
 * See source manifests under libbeam/core/otp/. Not a capability grant.
 */
#include <stdio.h>
#include <inttypes.h>
#ifdef BEAM_REFERENCE
#define VALUE(name) name
#else
#define VALUE(name) BEAM_##name
#endif
int main(void) {
printf("EXC_BADARG=%" PRIuPTR "\n", (Uint)VALUE(EXC_BADARG));
printf("EXC_BADARITH=%" PRIuPTR "\n", (Uint)VALUE(EXC_BADARITH));
printf("EXC_BADARITY=%" PRIuPTR "\n", (Uint)VALUE(EXC_BADARITY));
printf("EXC_BADFIELD=%" PRIuPTR "\n", (Uint)VALUE(EXC_BADFIELD));
printf("EXC_BADFUN=%" PRIuPTR "\n", (Uint)VALUE(EXC_BADFUN));
printf("EXC_BADKEY=%" PRIuPTR "\n", (Uint)VALUE(EXC_BADKEY));
printf("EXC_BADMAP=%" PRIuPTR "\n", (Uint)VALUE(EXC_BADMAP));
printf("EXC_BADMATCH=%" PRIuPTR "\n", (Uint)VALUE(EXC_BADMATCH));
printf("EXC_BADRECORD=%" PRIuPTR "\n", (Uint)VALUE(EXC_BADRECORD));
printf("EXC_BITS=%" PRIuPTR "\n", (Uint)VALUE(EXC_BITS));
printf("EXC_CASE_CLAUSE=%" PRIuPTR "\n", (Uint)VALUE(EXC_CASE_CLAUSE));
printf("EXC_CLASSBITS=%" PRIuPTR "\n", (Uint)VALUE(EXC_CLASSBITS));
printf("EXC_ERROR=%" PRIuPTR "\n", (Uint)VALUE(EXC_ERROR));
printf("EXC_ERROR_2=%" PRIuPTR "\n", (Uint)VALUE(EXC_ERROR_2));
printf("EXC_ERROR_3=%" PRIuPTR "\n", (Uint)VALUE(EXC_ERROR_3));
printf("EXC_EXIT=%" PRIuPTR "\n", (Uint)VALUE(EXC_EXIT));
printf("EXC_FLAGBITS=%" PRIuPTR "\n", (Uint)VALUE(EXC_FLAGBITS));
printf("EXC_FUNCTION_CLAUSE=%" PRIuPTR "\n", (Uint)VALUE(EXC_FUNCTION_CLAUSE));
printf("EXC_IF_CLAUSE=%" PRIuPTR "\n", (Uint)VALUE(EXC_IF_CLAUSE));
printf("EXC_INDEXBITS=%" PRIuPTR "\n", (Uint)VALUE(EXC_INDEXBITS));
printf("EXC_INTERNAL_ERROR=%" PRIuPTR "\n", (Uint)VALUE(EXC_INTERNAL_ERROR));
printf("EXC_NOPROC=%" PRIuPTR "\n", (Uint)VALUE(EXC_NOPROC));
printf("EXC_NORMAL=%" PRIuPTR "\n", (Uint)VALUE(EXC_NORMAL));
printf("EXC_NOTALIVE=%" PRIuPTR "\n", (Uint)VALUE(EXC_NOTALIVE));
printf("EXC_NOTSUP=%" PRIuPTR "\n", (Uint)VALUE(EXC_NOTSUP));
printf("EXC_NOVALUE=%" PRIuPTR "\n", (Uint)VALUE(EXC_NOVALUE));
printf("EXC_NULL=%" PRIuPTR "\n", (Uint)VALUE(EXC_NULL));
printf("EXC_OFFSET=%" PRIuPTR "\n", (Uint)VALUE(EXC_OFFSET));
printf("EXC_PRIMARY=%" PRIuPTR "\n", (Uint)VALUE(EXC_PRIMARY));
printf("EXC_SYSTEM_LIMIT=%" PRIuPTR "\n", (Uint)VALUE(EXC_SYSTEM_LIMIT));
printf("EXC_THROWN=%" PRIuPTR "\n", (Uint)VALUE(EXC_THROWN));
printf("EXC_TIMEOUT_VALUE=%" PRIuPTR "\n", (Uint)VALUE(EXC_TIMEOUT_VALUE));
printf("EXC_TRY_CLAUSE=%" PRIuPTR "\n", (Uint)VALUE(EXC_TRY_CLAUSE));
printf("EXC_UNDEF=%" PRIuPTR "\n", (Uint)VALUE(EXC_UNDEF));
printf("EXF_ARGLIST=%" PRIuPTR "\n", (Uint)VALUE(EXF_ARGLIST));
printf("EXF_BITS=%" PRIuPTR "\n", (Uint)VALUE(EXF_BITS));
printf("EXF_HAS_EXT_INFO=%" PRIuPTR "\n", (Uint)VALUE(EXF_HAS_EXT_INFO));
printf("EXF_LOG=%" PRIuPTR "\n", (Uint)VALUE(EXF_LOG));
printf("EXF_NATIVE=%" PRIuPTR "\n", (Uint)VALUE(EXF_NATIVE));
printf("EXF_OFFSET=%" PRIuPTR "\n", (Uint)VALUE(EXF_OFFSET));
printf("EXF_PANIC=%" PRIuPTR "\n", (Uint)VALUE(EXF_PANIC));
printf("EXF_PRIMARY=%" PRIuPTR "\n", (Uint)VALUE(EXF_PRIMARY));
printf("EXF_RESTORE_NFUNC=%" PRIuPTR "\n", (Uint)VALUE(EXF_RESTORE_NFUNC));
printf("EXF_SAVETRACE=%" PRIuPTR "\n", (Uint)VALUE(EXF_SAVETRACE));
printf("EXF_THROWN=%" PRIuPTR "\n", (Uint)VALUE(EXF_THROWN));
printf("EXTAG_BITS=%" PRIuPTR "\n", (Uint)VALUE(EXTAG_BITS));
printf("EXTAG_ERROR=%" PRIuPTR "\n", (Uint)VALUE(EXTAG_ERROR));
printf("EXTAG_EXIT=%" PRIuPTR "\n", (Uint)VALUE(EXTAG_EXIT));
printf("EXTAG_OFFSET=%" PRIuPTR "\n", (Uint)VALUE(EXTAG_OFFSET));
printf("EXTAG_THROWN=%" PRIuPTR "\n", (Uint)VALUE(EXTAG_THROWN));
printf("NUMBER_EXC_TAGS=%" PRIuPTR "\n", (Uint)VALUE(NUMBER_EXC_TAGS));
printf("NUMBER_EXIT_CODES=%" PRIuPTR "\n", (Uint)VALUE(NUMBER_EXIT_CODES));
printf("TRAP=%" PRIuPTR "\n", (Uint)VALUE(TRAP));
Uint hash=0; for(Uint code=0;code<32768;++code) {
hash=hash*UINT64_C(1099511628211)+VALUE(GET_EXC_CLASS)(code);
hash=hash*UINT64_C(1099511628211)+VALUE(GET_EXC_INDEX)(code);
hash=hash*UINT64_C(1099511628211)+VALUE(PRIMARY_EXCEPTION)(code);
hash=hash*UINT64_C(1099511628211)+VALUE(NATIVE_EXCEPTION)(code);
} printf("fields=%" PRIuPTR "\n",hash); return 0; }
