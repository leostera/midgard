/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Native erl_message.h message-reference/heap-fragment representations.
 */
#ifndef LIBBEAM_CORE_MESSAGE_H
#define LIBBEAM_CORE_MESSAGE_H
#include "fun.h"
#include "beam_process.h"
#include "work_budget.h"
struct BeamAlias;
typedef struct BeamHeapFragment {
    struct BeamHeapFragment *next;
    BeamOffHeap off_heap;
    Uint alloc_size,used_size;
    Eterm mem[];
} BeamHeapFragment;
typedef struct BeamMessage {
    struct BeamMessage *next;
    union { BeamHeapFragment *heap_frag; void *attached; } data;
    Eterm m[3]; /* message, sequence-trace token, sender */
    /* Owned sidecar after the native ErtsMessageRef prefix. */
    BeamCodeSpace *space;
    BeamWorkBudget *budget; /* owned sender-causal lease, independent of moving terms */
    BeamFunLease *leases;
    struct BeamAlias *reply_alias; /* reply alias deactivated when this message is consumed */
    struct BeamMessageQueue *queue; /* exclusive published ownership, NULL while prepared */
} BeamMessage;
_Static_assert(offsetof(BeamMessage,space)==5*sizeof(Eterm),"native message reference prefix");
/* Serialized namespace operation on a valid owned term. Nothing is enqueued
 * until storage, offheap references and every embedded fun module are owned.
 * The immutable fragment outlives source GC/process destruction. */
BeamProcessStatus beam_message_create(BeamCodeSpace *,Eterm,BeamMessage **,Uint *cost);
void beam_message_destroy(BeamMessage *);
Eterm beam_erl_send(BeamProcess *,Eterm destination,Eterm message);
/* Cross-world transfer. Encoding owns ETF bytes in the sender's domain;
 * EXCEPTION means the term holds something with no meaning in another world
 * (PID, reference, fun, port, or a map too large for the data profile).
 * Creation decodes those bytes into a message of `space`, interning atoms
 * there and charging the domain's borrowed budget, which the message retains. */
BeamProcessStatus beam_etf_encode_owned(BeamProcess *,Eterm,unsigned char **bytes,size_t *size);
/* The same for an argument list [A1, ..., An], for native functions. */
BeamProcessStatus beam_etf_encode_list(BeamProcess *,const Eterm *,unsigned count,unsigned char **bytes,size_t *size);
/* ETF bytes decoded onto the process heap, or THE_NON_VALUE with its status
 * or freason set. Atoms intern into its namespace. */
Eterm beam_etf_decode_onto_heap(BeamProcess *,const unsigned char *bytes,size_t size);
typedef struct BeamWorld BeamWorld;
/* Decodes bytes sent to an exposed name into whoever is registered under it. */
void beam_message_deliver_bound(BeamWorld *,Eterm exposed,const unsigned char *,size_t);
BeamProcessStatus beam_message_create_external(BeamCodeSpace *,const unsigned char *,size_t,
                                           struct BeamWorkBudget *,BeamMessage **);
/* Engine-serialized publication after delivery work is charged. Ownership
 * transfers only on success; this never interprets guest code. */
BeamProcessStatus beam_message_deliver(BeamProcess *,BeamMessage *);
/* Prepare an actor-heap message view without freeing its immutable source.
 * live is the proven X-root span at the receiving instruction. No destination
 * or offheap chain is published until copying and code retention complete. */
BeamProcessStatus beam_message_import(BeamProcess *,const BeamMessage *,size_t live,Eterm *out);
/* Selective-receive cursors, serialized by the owning Engine. An empty peek
 * returns READY/THE_NON_VALUE; infrastructure failure never means no message. */
BeamProcessStatus beam_message_peek_owned(BeamProcess *,Eterm *out);
void beam_message_skip_owned(BeamProcess *);
void beam_message_consume_owned(BeamProcess *);
/* Native inner-queue pointer-to-pointer cursor: unmatched messages stay in
 * arrival order; removal fixes the tail before freeing the selected node. */
typedef struct BeamRecvMarkerBlock BeamRecvMarkerBlock;
typedef struct BeamMessageQueue {
    BeamMessage *first;
    BeamMessage **last,**save;
    Sint mq_len;
    BeamRecvMarkerBlock *markers; /* actor-owned block; borrowed tail anchors */
} BeamMessageQueue;
void beam_message_queue_init(BeamMessageQueue *);
BeamProcessStatus beam_message_queue_append(BeamMessageQueue *,BeamMessage *);
BeamMessage *beam_message_queue_take(BeamMessageQueue *);
void beam_message_queue_clear(BeamMessageQueue *);
#endif
