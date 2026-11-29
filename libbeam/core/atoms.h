/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_ATOMS_H
#define LIBBEAM_CORE_ATOMS_H
#include "term.h"
#include "beam_image.h"
typedef struct BeamAtomTable BeamAtomTable;
typedef struct BeamAtomBinding BeamAtomBinding;
typedef struct BeamAtomTransaction BeamAtomTransaction;
typedef enum {
    BEAM_ATOM_OK, BEAM_ATOM_INVALID, BEAM_ATOM_BAD_UTF8, BEAM_ATOM_LIMIT,
    BEAM_ATOM_NO_MEMORY, BEAM_ATOM_BUSY, BEAM_ATOM_NOT_FOUND
} BeamAtomStatus;
typedef int (*BeamAtomNameReader)(void *,size_t,BeamBeamBytes *,Eterm **);
/* Serialized internal C interface. Tables own their strings and stable indices;
 * bare Eterms carry no owner bits. Never interpret a foreign term in this table.
 * Domain and caller-supplied allocation callbacks outlive the table/bindings.
 */
size_t beam_atoms_predefined_count(void);
BeamAtomStatus beam_atoms_create(BeamAllocDomain *, size_t limit, BeamAtomTable **);
BeamAtomStatus beam_atoms_destroy(BeamAtomTable *); /* refuses live leases/bindings */
size_t beam_atoms_count(const BeamAtomTable *);
BeamAtomStatus beam_atoms_intern(BeamAtomTable *, const void *, size_t, Eterm *);
/* Atomic namespace admission for prepared-module names (file + ETF atoms).
 * Caller provides disposable output storage; its contents on failure are not
 * published terms. Namespace contents/backing are unchanged on failure. */
BeamAtomStatus beam_atoms_intern_names(BeamAtomTable *, const BeamBeamBytes *, size_t, Eterm *);
/* Code loading needs provisional identities through transformation/linking.
 * One serialized writer transaction may be open. Reads see committed names;
 * other writes and destruction refuse busy. Commit is allocation-free. */
BeamAtomStatus beam_atoms_prepare_names(BeamAtomTable *, const BeamBeamBytes *, size_t, Eterm *, BeamAtomTransaction **);
BeamAtomStatus beam_atoms_prepare_names_stream(BeamAtomTable *,size_t,BeamAtomNameReader,void *,BeamAtomTransaction **);
BeamAtomStatus beam_atoms_transaction_name(const BeamAtomTransaction *, Eterm, BeamBeamBytes *);
BeamAtomStatus beam_atoms_transaction_find(const BeamAtomTransaction *,const void *,size_t,Eterm *);
void beam_atoms_commit(BeamAtomTransaction *);
void beam_atoms_abort(BeamAtomTransaction *);
BeamAtomStatus beam_atoms_find(const BeamAtomTable *, const void *, size_t, Eterm *);
BeamAtomStatus beam_atoms_name(const BeamAtomTable *, Eterm, BeamBeamBytes *);
/* Pinned hashpjw value, independent of namespace insertion order. */
BeamAtomStatus beam_atoms_hash(const BeamAtomTable *, Eterm, uint32_t *);
/* Leases require an already-valid table. Release never automatically destroys.
 * Raw borrowed names/terms require the caller to retain their owner. */
BeamAtomStatus beam_atoms_retain(BeamAtomTable *);
BeamAtomStatus beam_atoms_release(BeamAtomTable *);
/* Transactionally map file atoms to actual namespace atom terms. Failure leaves
 * namespace contents AND backing unchanged; out is NULL. Mapping owns a lease,
 * not the image. File slot zero maps to NIL, not runtime atom zero (false).
 */
BeamAtomStatus beam_atom_binding_create(BeamAtomTable *, const BeamBeamImage *, BeamAtomBinding **);
BeamAtomStatus beam_atom_binding_get(const BeamAtomBinding *, const BeamAtomTable *expected_owner,
                                 size_t file_index, Eterm *);
void beam_atom_binding_destroy(BeamAtomBinding *);
#endif
