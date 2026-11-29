/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Native projection of complete reviewed beam_makeops cases. */
static int distinct(LoaderState* S, BeamOpArg Val1, BeamOpArg Val2) {
  if (Val1.type != Val2.type) {
    return 1;
  } else if (Val1.type == TAG_x || Val1.type == TAG_y) {
    /* We must not compare the type indices (if any). */
    return (Val1.val & REG_MASK) != (Val2.val & REG_MASK);
  } else if (Val1.type == TAG_n) {
    /* NIL has no associated value. */
    return 0;
  } else {
    return Val1.val != Val2.val;
  };
}
static int equal(LoaderState* S, BeamOpArg Val1, BeamOpArg Val2) {
  if (Val1.type != Val2.type) {
    return 0;
  } else if (Val1.type == TAG_x || Val1.type == TAG_y) {
    /* We must not compare the type indices (if any). */
    return (Val1.val & REG_MASK) == (Val2.val & REG_MASK);
  } else if (Val1.type == TAG_n) {
    /* NIL has no associated value. */
    return 1;
  } else {
    return Val1.val == Val2.val;
  };
}
static int fixed_size_values(LoaderState* S, BeamOpArg Size, BeamOpArg* Rest) {
  int i;

  if (Size.val < 2 || Size.val % 2 != 0) {
    return 0;
  }

  for (i = 0; i < Size.val; i += 2) {
    if (Rest[i+1].type != TAG_f) {
      return 0;
    }
    switch (Rest[i].type) {
      case TAG_a:
      case TAG_i:
      case TAG_v:
      break;
      case TAG_q:
      return beam_transform_is_float(load_literal(S, Rest[i].val));
      default:
      return 0;
    }
  }

  return 1;;
}
static int floats_or_bignums(LoaderState* S, BeamOpArg Size, BeamOpArg* Rest) {
  int i;

  if (Size.val < 2 || Size.val % 2 != 0) {
    return 0;
  }

  for (i = 0; i < Size.val; i += 2) {
    if (Rest[i].type != TAG_q) {
      return 0;
    }
    if (Rest[i+1].type != TAG_f) {
      return 0;
    }
  }

  return 1;;
}
static int independent_moves(LoaderState* S, BeamOpArg Src1, BeamOpArg Dst1, BeamOpArg Src2, BeamOpArg Dst2) {
  return (Src1.type != Dst2.type || Src1.val != Dst2.val) &&
  (Src2.type != Dst1.type || Src2.val != Dst1.val) &&
  (Dst1.type != Dst2.type ||Dst1.val != Dst2.val);;
}
static int is_empty_map(LoaderState* S, BeamOpArg Lit) {
  Eterm term;

  if (Lit.type != TAG_q) {
    return 0;
  }

  term = load_literal(S, Lit.val);
  return beam_is_flatmap(term) && ((BeamFlatMap *)boxed_val(term))->size == 0;;
}
static int is_offset(LoaderState* S, BeamOpArg X, BeamOpArg Y, Uint Offset) {
  return X.type == Y.type && X.val + Offset == Y.val;;
}
static int literal_is_map(LoaderState* S, BeamOpArg Lit) {
  Eterm term;

  ASSERT(Lit.type == TAG_q);
  term = load_literal(S, Lit.val);
  return beam_is_flatmap(term);;
}
static int map_key_sort(LoaderState* S, BeamOpArg Size, BeamOpArg* Rest) {
  return beam_transform_map_key_sort(S, Size, Rest);;
}
static int mixed_types(LoaderState* S, BeamOpArg Size, BeamOpArg* Rest) {
  int i;
  Uint type;

  if (Size.val < 2 || Size.val % 2 != 0) {
    return 0;
  }

  type = Rest[0].type;
  for (i = 0; i < Size.val; i += 2) {
    if (Rest[i].type != type) {
      return 1;
    }
  }

  return 0;;
}
static int negation_is_small(LoaderState* S, BeamOpArg Int) {
  /*
  * Check for the rare case of overflow in BeamInstr (UWord) -> Sint.
  * Cast to the correct type before using IS_SSMALL (Sint).
  */
  return Int.type == TAG_i &&
  !(Int.val & ~((((BeamInstr)1) << ((sizeof(Sint)*8)-1))-1)) &&
  IS_SSMALL(-((Sint)Int.val));;
}
static int never(LoaderState* S) {
  return 0;;
}
static int succ(LoaderState* S, BeamOpArg X, BeamOpArg Y) {
  return X.type == Y.type && X.val + 1 == Y.val;;
}
static int succ3(LoaderState* S, BeamOpArg X, BeamOpArg Y) {
  return X.type == Y.type && X.val + 3 == Y.val;;
}
static int succ4(LoaderState* S, BeamOpArg X, BeamOpArg Y) {
  return X.type == Y.type && X.val + 4 == Y.val;;
}
static int use_jump_tab(LoaderState* S, BeamOpArg Size, BeamOpArg* Rest, Uint MinSize) {
  Sint min, max;
  Sint i;

  if (Size.val < 2 * MinSize || Size.val % 2 != 0) {
    return 0;
  }

  if (Rest[0].type != TAG_i || Rest[1].type != TAG_f) {
    /* Atoms. Can't use a jump table. */
    return 0;
  }

  min = max = Rest[0].val;
  for (i = 2; i < Size.val; i += 2) {
    if (Rest[i].type != TAG_i || Rest[i+1].type != TAG_f) {
      return 0;
    }
    if (Rest[i].val < min) {
      min = Rest[i].val;
    } else if (max < Rest[i].val) {
      max = Rest[i].val;
    }
  }

  return (Uint)max - (Uint)min <= (Uint)Size.val;;
}
static BeamOp* allocate(LoaderState* S, BeamOpArg Ns, BeamOpArg Live, BeamOpArg N, BeamOpArg* Yregs) {
  BeamOp* alloc;
  BeamOp** p;

  alloc = beam_load_new_op(S);
  if (!alloc) return NULL;
  alloc->next = NULL;;
  alloc->a[0] = Ns;
  alloc->a[1] = Live;

  if (Ns.val <= 2 * N.val) {
    /*
    * At least half of the Y registers need explicit
    * initialization. It will be cheaper to zero all Y registers.
    */
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      alloc->op = __make_opname__(i_allocate_zero, 2);
      alloc->arity = 2;
#undef __make_opname__
    } while (0);
  } else {
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      alloc->op = __make_opname__(allocate, 2);
      alloc->arity = 2;
#undef __make_opname__
    } while (0);
    p = &alloc->next;
    do {
      int i;
      for (i = 0; i < N.val; i++) {
        BeamOp* init;

        init = beam_load_new_op(S);
  if (!init) return NULL;
        init->next = NULL;;
        do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
          init->op = __make_opname__(i_init, 1);
          init->arity = 1;
#undef __make_opname__
        } while (0);
        init->a[0] = Yregs[i];
        *p = init;
        p = &init->next;
      }
    } while (0);
  }
  return alloc;;
}
static BeamOp* allocate_heap(LoaderState* S, BeamOpArg Ns, BeamOpArg Nh, BeamOpArg Live, BeamOpArg N, BeamOpArg* Yregs) {
  BeamOp* alloc;
  BeamOp** p;

  alloc = beam_load_new_op(S);
  if (!alloc) return NULL;
  alloc->next = NULL;;
  alloc->a[0] = Ns;
  alloc->a[1] = Nh;
  alloc->a[2] = Live;

  if (Ns.val <= 2 * N.val) {
    /*
    * At least half of the Y registers need explicit
    * initialization. It will be cheaper to zero all Y registers.
    */
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      alloc->op = __make_opname__(i_allocate_heap_zero, 3);
      alloc->arity = 3;
#undef __make_opname__
    } while (0);
  } else {
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      alloc->op = __make_opname__(allocate_heap, 3);
      alloc->arity = 3;
#undef __make_opname__
    } while (0);
    p = &alloc->next;
    do {
      int i;
      for (i = 0; i < N.val; i++) {
        BeamOp* init;

        init = beam_load_new_op(S);
  if (!init) return NULL;
        init->next = NULL;;
        do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
          init->op = __make_opname__(i_init, 1);
          init->arity = 1;
#undef __make_opname__
        } while (0);
        init->a[0] = Yregs[i];
        *p = init;
        p = &init->next;
      }
    } while (0);
  }
  return alloc;;
}
static BeamOp* bs_match(LoaderState* S, BeamOpArg Fail, BeamOpArg Ctx, BeamOpArg N, BeamOpArg* List) {
  BeamOp* first_op = 0;
  BeamOp** next_ptr = &first_op;
  BeamOp* test_heap_op = 0;
  BeamOp* read_op = 0;
#ifdef ARCH_64
  BeamOp* eq_op = 0;
#endif
  int src;

  src = 0;
  while (src < N.val) {
    Uint unit;
    Uint size;
    Uint words_needed;
    BeamOp* op;

    /* Calculate the number of heap words needed for this
    * instruction. */
    words_needed = 0;
    switch (List[src].val) {
      case am_binary:
      ASSERT(List[src+3].type == TAG_u);
      ASSERT(List[src+4].type == TAG_u);
      size = List[src+3].val * List[src+4].val;
      words_needed = beam_match_extracted_words(size);
      break;
      case am_integer:
      ASSERT(List[src+3].type == TAG_u);
      ASSERT(List[src+4].type == TAG_u);
      size = List[src+3].val * List[src+4].val;
      if (size >= SMALL_BITS) {
        words_needed = BIG_NEED_FOR_BITS(size);
      }
      break;
      case am_get_tail:
      words_needed = BUILD_SUB_BITSTRING_HEAP_NEED;
      break;
    }

    /* Emit a test_heap instrution if needed and there is
    * no previous one. */
    if ((List[src].val == am_Eq || words_needed) && test_heap_op == 0 &&
    List[src+1].type == TAG_u) {
      test_heap_op = beam_load_new_op(S);
  if (!test_heap_op) return NULL;
      test_heap_op->next = NULL;;
      do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
        test_heap_op->op = __make_opname__(test_heap, 2);
        test_heap_op->arity = 2;
#undef __make_opname__
      } while (0);

      test_heap_op->a[0].type = TAG_u;
      test_heap_op->a[0].val = 0; /* Number of heap words */
      test_heap_op->a[1] = List[src+1]; /* Live */

      *next_ptr = test_heap_op;
      next_ptr = &test_heap_op->next;
    }

    if (words_needed) {
      test_heap_op->a[0].val += words_needed;
    }

    /* Translate this sub-instruction to a BEAM instruction. */
    op = 0;
    switch (List[src].val) {
      case am_ensure_at_least: {
        Uint size = List[src+1].val;
        unit = List[src+2].val;
        if (size != 0 && unit == 1) {
          op = beam_load_new_op(S);
  if (!op) return NULL;
          op->next = NULL;;
          do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
            op->op = __make_opname__(i_bs_ensure_bits, 3);
            op->arity = 3;
#undef __make_opname__
          } while (0);
          op->a[0] = Ctx;
          op->a[1].type = TAG_u;
          op->a[1].val = size;
          op->a[2] = Fail;
        } else if (size != 0 && unit != 1) {
          op = beam_load_new_op(S);
  if (!op) return NULL;
          op->next = NULL;;
          do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
            op->op = __make_opname__(i_bs_ensure_bits_unit, 4);
            op->arity = 4;
#undef __make_opname__
          } while (0);

          op->a[0] = Ctx;
          op->a[1].type = TAG_u;
          op->a[1].val = size; /* Size */
          op->a[2].type = TAG_u;
          op->a[2].val = unit; /* Unit */
          op->a[3] = Fail;
        } else if (size == 0 && unit == 8) {
          op = beam_load_new_op(S);
  if (!op) return NULL;
          op->next = NULL;;
          do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
            op->op = __make_opname__(i_bs_test_unit8, 2);
            op->arity = 2;
#undef __make_opname__
          } while (0);

          op->a[0] = Fail;
          op->a[1] = Ctx;
        } else if (size == 0 && unit != 1) {
          op = beam_load_new_op(S);
  if (!op) return NULL;
          op->next = NULL;;
          do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
            op->op = __make_opname__(i_bs_test_unit, 3);
            op->arity = 3;
#undef __make_opname__
          } while (0);

          op->a[0] = Fail;
          op->a[1] = Ctx;
          op->a[2].type = TAG_u;
          op->a[2].val = unit;
        } else if (size == 0 && unit == 1) {
          /* This test is redundant because it always
          * succeeds. This should only happen for unoptimized
          * code. Generate a dummy instruction to ensure that
          * we don't trigger the sanity check at the end of
          * this generator. */
          op = beam_load_new_op(S);
  if (!op) return NULL;
          op->next = NULL;;
          do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
            op->op = __make_opname__(delete_me, 0);
            op->arity = 0;
#undef __make_opname__
          } while (0);
        }
        src += 3;
        break;
      }
      case am_ensure_exactly: {
        op = beam_load_new_op(S);
  if (!op) return NULL;
        op->next = NULL;;
        do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
          op->op = __make_opname__(bs_test_tail2, 3);
          op->arity = 3;
#undef __make_opname__
        } while (0);

        op->a[0] = Fail;
        op->a[1] = Ctx;
        op->a[2]= List[src+1]; /* Size */

        src += 2;
        break;
      }
      case am_binary: {
        ASSERT(List[src+3].type == TAG_u);
        ASSERT(List[src+4].type == TAG_u);
        size = List[src+3].val;
        unit = List[src+4].val;

        op = beam_load_new_op(S);
  if (!op) return NULL;
        op->next = NULL;;
        do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
          op->op = __make_opname__(i_bs_get_binary_imm2, 5);
          op->arity = 5;
#undef __make_opname__
        } while (0);

        op->a[0] = Ctx;
        op->a[1] = Fail;
        op->a[2] = List[src+1]; /* Live */
        op->a[3].type = TAG_u;
        op->a[3].val = size * unit; /* Size in bits */
        op->a[4] = List[src+5]; /* Dst */

        read_op = 0;
        src += 6;
        break;
      }
      case am_integer: {
        Uint flags = 0;
        BeamOpArg Flags;

        /* Translate flags. */
        Flags = List[src+2];
        if (Flags.type == TAG_n) {
          Flags.type = TAG_u;
          Flags.val = 0;
        } else if (Flags.type == TAG_q) {
          Eterm term = load_literal(S, Flags.val);
          while (is_list(term)) {
            Eterm* consp = list_val(term);
            Eterm elem = CAR(consp);
            switch (elem) {
              case am_little:
              flags |= BSF_LITTLE;
              break;
              case am_native:
              flags |= BSF_NATIVE;
              break;
              case am_signed:
              flags |= BSF_SIGNED;
              break;
            }
            term = CDR(consp);
          }
          ASSERT(is_nil(term));
          Flags.type = TAG_u;
          Flags.val = flags;
          do {
#if defined(WORDS_BIGENDIAN)
            if ((Flags).val & BSF_NATIVE) {
              (Flags).val &= ~(BSF_LITTLE|BSF_NATIVE);
            }
#else
            if ((Flags).val & BSF_NATIVE) {
              (Flags).val &= ~BSF_NATIVE;
              (Flags).val |= BSF_LITTLE;
            }
#endif
          } while (0);
        }

        ASSERT(List[src+3].type == TAG_u);
        ASSERT(List[src+4].type == TAG_u);
        size = List[src+3].val * List[src+4].val;

#define READ_OP_SIZE 1
        if (size < SMALL_BITS && flags == 0) {
          /* This is a suitable segment -- an unsigned big
          * endian integer that fits in a small. */
          if (read_op == 0 || read_op->a[READ_OP_SIZE].val + size > 8*sizeof(Uint)) {
            /* There is either no previous i_bs_read_bits instruction or
            * the size of this segment don't fit into it. */
            read_op = beam_load_new_op(S);
  if (!read_op) return NULL;
            read_op->next = NULL;;
            do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
              read_op->op = __make_opname__(i_bs_read_bits, 2);
              read_op->arity = 2;
#undef __make_opname__
            } while (0);

            read_op->a[0] = Ctx;
            read_op->a[1].type = TAG_u;
            read_op->a[1].val = 0;

            *next_ptr = read_op;
            next_ptr = &read_op->next;
          }

          read_op->a[READ_OP_SIZE].val += size;

          op = beam_load_new_op(S);
  if (!op) return NULL;
          op->next = NULL;;
          do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
            op->op = __make_opname__(i_bs_extract_integer, 2);
            op->arity = 2;
#undef __make_opname__
          } while (0);
          op->a[0].type = TAG_u;
          op->a[0].val = size;
          op->a[1] = List[src+5]; /* Dst */
        } else if (size < SMALL_BITS) {
          /* Small signed or little-endian fields can be read directly
          * from the match context without a packed read accumulator. */
          op = beam_load_new_op(S);
  if (!op) return NULL;
          op->next = NULL;;
          do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
            op->op = __make_opname__(i_bs_get_integer_small_imm, 5);
            op->arity = 5;
#undef __make_opname__
          } while (0);

          op->a[0] = Ctx;
          op->a[1].type = TAG_u;
          op->a[1].val = size;
          op->a[2] = Fail;
          op->a[3] = Flags;
          op->a[4] = List[src+5]; /* Dst */

          read_op = 0;
        } else {
          /* Larger fields use the fail-capable immediate extractor,
          * with Live available for its big-integer heap reservation. */
          op = beam_load_new_op(S);
  if (!op) return NULL;
          op->next = NULL;;
          do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
            op->op = __make_opname__(i_bs_get_integer_imm, 6);
            op->arity = 6;
#undef __make_opname__
          } while (0);

          op->a[0] = Ctx;
          op->a[1].type = TAG_u;
          op->a[1].val = size;
          op->a[2] = List[src+1]; /* Live */
          op->a[3] = Fail;
          op->a[4] = Flags;
          op->a[5] = List[src+5]; /* Dst */

          read_op = 0;
        }

        src += 6;
        break;
      }
      case am_Eq: {
        ASSERT(List[src+2].type == TAG_u);
        ASSERT(List[src+3].type == TAG_u);
        size = List[src+2].val;

        if (read_op == 0 || read_op->a[READ_OP_SIZE].val + size > 8*sizeof(Uint)) {
          /* There is either no previous i_bs_read_bits instruction or
          * the size of this segment don't fit into it. */
          read_op = beam_load_new_op(S);
  if (!read_op) return NULL;
          read_op->next = NULL;;
          do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
            read_op->op = __make_opname__(i_bs_read_bits, 2);
            read_op->arity = 2;
#undef __make_opname__
          } while (0);

          read_op->a[0] = Ctx;
          read_op->a[1].type = TAG_u;
          read_op->a[1].val = 0;

          *next_ptr = read_op;
          next_ptr = &read_op->next;
        }

        read_op->a[READ_OP_SIZE].val += size;

#ifdef ARCH_64
        if (eq_op &&
        eq_op->next == 0 && /* Previous instruction? */
        eq_op->a[1].val + size <= 8*sizeof(Uint)) {
          /* Coalesce with the previous `=:=` instruction. */
          eq_op->a[1].val += size;
          eq_op->a[2].val = eq_op->a[2].val << size | List[src+3].val;
        }
#else
        if (0) {
          ;
        }
#endif
        else {
          op = beam_load_new_op(S);
  if (!op) return NULL;
          op->next = NULL;;
          do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
            op->op = __make_opname__(i_bs_eq, 3);
            op->arity = 3;
#undef __make_opname__
          } while (0);

#ifdef ARCH_64
          eq_op = op;
#endif

          op->a[0] = Fail;
          op->a[1] = List[src+2]; /* Size */
          op->a[2] = List[src+3]; /* Value */
        }

        src += 4;
        break;
      }
      case am_get_tail:
      op = beam_load_new_op(S);
  if (!op) return NULL;
      op->next = NULL;;
      do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
        op->op = __make_opname__(i_bs_get_binary_all2, 5);
        op->arity = 5;
#undef __make_opname__
      } while (0);

      op->a[0] = Ctx;
      op->a[1] = Fail;
      op->a[2] = List[src+1]; /* Live */
      op->a[3] = List[src+2]; /* Unit */
      op->a[4] = List[src+3]; /* Dst */

      read_op = 0;
      src += 4;
      break;
      case am_skip:
      ASSERT(List[src+1].type == TAG_u);
      size = List[src+1].val;

      op = beam_load_new_op(S);
  if (!op) return NULL;
      op->next = NULL;;

      if (read_op && read_op->a[READ_OP_SIZE].val + size <= 8*sizeof(Uint)) {
        read_op->a[READ_OP_SIZE].val += size;
        do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
          op->op = __make_opname__(i_bs_drop, 1);
          op->arity = 1;
#undef __make_opname__
        } while (0);
        op->a[0] = List[src+1]; /* Size */
      } else {
        do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
          op->op = __make_opname__(i_bs_skip, 2);
          op->arity = 2;
#undef __make_opname__
        } while (0);
        op->a[0] = Ctx;
        op->a[1] = List[src+1]; /* Size */
        read_op = 0;
      }

      src += 2;
      break;
      default:
      /*
      * This is an unknown sub command. It was probably produced by a later
      * release of Erlang/OTP than the current one. Fail loading.
      */

      op = beam_load_new_op(S);
  if (!op) return NULL;
      op->next = NULL;;
      do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
        op->op = __make_opname__(bad_bs_match, 1);
        op->arity = 1;
#undef __make_opname__
      } while (0);
      op->a[0] = List[src];
      *next_ptr = op;
      return first_op;
    }

    if (op) {
      *next_ptr = op;
      next_ptr = &op->next;
    }
  }

  if (test_heap_op && test_heap_op->a[0].val == 0) {
    /* This test_heap instruction was forced by the `=:=` sub
    * instruction, but it turned out that no test_heap instruction was
    * needed. */
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      test_heap_op->op = __make_opname__(delete_me, 0);
      test_heap_op->arity = 0;
#undef __make_opname__
    } while (0);
  }

  if (first_op == 0) {
    S->program->error.status=BEAM_BEAM_BAD_FORMAT; return NULL;
  }

  ASSERT(first_op);
  return first_op;;
}
static BeamOp* call_fun2(LoaderState* S, BeamOpArg Tag, BeamOpArg Arity, BeamOpArg Func) {
  BeamOp *call;

  (void)Tag;

  call = beam_load_new_op(S);
  if (!call) return NULL;
  call->next = NULL;;
  do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
    call->op = __make_opname__(call_fun, 1);
    call->arity = 1;
#undef __make_opname__
  } while (0);
  call->a[0] = Arity;
  call->next = NULL;

  /* Move the fun in place when needed. We don't generate this at the moment,
  * but a future version of the compiler might keep Func in a Y register. */
  if (Func.type != TAG_x || Arity.val != (Func.val & REG_MASK)) {
    BeamOp *move;

    move = beam_load_new_op(S);
  if (!move) return NULL;
    move->next = NULL;;
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      move->op = __make_opname__(move, 2);
      move->arity = 2;
#undef __make_opname__
    } while (0);
    move->a[0] = Func;
    move->a[1].type = TAG_x;
    move->a[1].val = Arity.val;
    move->next = call;

    return move;
  }

  return call;;
}
static BeamOp* const_select_val(LoaderState* S, BeamOpArg Src, BeamOpArg Fail, BeamOpArg Size, BeamOpArg* Rest) {
  BeamOp* op;
  int i;

  ASSERT(Size.type == TAG_u);

  op = beam_load_new_op(S);
  if (!op) return NULL;
  op->next = NULL;;
  do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
    op->op = __make_opname__(jump, 1);
    op->arity = 1;
#undef __make_opname__
  } while (0);
  op->next = NULL;

  /* Search for a literal matching the controlling expression. */
  switch (Src.type) {
    case TAG_q:
    {
      Eterm expr = load_literal(S, Src.val);
      for (i = 0; i < Size.val; i += 2) {
        if (Rest[i].type == TAG_q) {
          Eterm term = load_literal(S, Rest[i].val);
          if (beam_load_literal_equal(S,term,expr)) {
            ASSERT(Rest[i+1].type == TAG_f);
            op->a[0] = Rest[i+1];
            return op;
          }
        }
      }
    }
    break;
    case TAG_i:
    case TAG_a:
    for (i = 0; i < Size.val; i += 2) {
      if (Rest[i].val == Src.val && Rest[i].type == Src.type) {
        ASSERT(Rest[i+1].type == TAG_f);
        op->a[0] = Rest[i+1];
        return op;
      }
    }
    break;
  }

  /*
  * No match.  Use the failure label.
  */

  op->a[0] = Fail;
  return op;;
}
static BeamOp* create_bin(LoaderState* S, BeamOpArg Fail, BeamOpArg Alloc, BeamOpArg Live, BeamOpArg Unit, BeamOpArg Dst, BeamOpArg N, BeamOpArg* Segments) {
  BeamOp* op;
  int fixed_args;
  BeamOpArg* src;
  BeamOpArg* dst;
  BeamOpArg* endp;

  endp = Segments + N.val;
  N.val = 5*N.val/6;

  op = beam_load_new_op(S);
  if (!op) return NULL;
  op->next = NULL;;
  do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
    op->op = __make_opname__(i_bs_create_bin, 5);
    op->arity = 5;
#undef __make_opname__
  } while (0);
  fixed_args = op->arity;
  ASSERT(op->a == op->def_args);

  op->arity = (N.val + fixed_args);
  op->a = beam_palloc(S->program, op->arity, sizeof(BeamOpArg));
  if (!op->a) return NULL;;

  op->a[0] = Fail;
  op->a[1] = Alloc;
  op->a[2] = Live;
  op->a[3] = Dst;
  op->a[4] = N;

  for (src = Segments, dst = op->a+fixed_args; src < endp; src += 6, dst += 5) {
    UWord unit;
    BeamOpArg Flags;
    Uint flags = 0;
    BeamOpArg Size;
    Uint type;
    Uint segment;

    ASSERT(src[0].type == TAG_a);
    ASSERT(src[1].type == TAG_u);
    ASSERT(src[2].type == TAG_u);
    segment = src[1].val;

    /* Get unit. */
    dst[1] = src[2];
    unit = dst[1].val;

    /* Translate flags. */
    Flags = src[3];              /* Flags */
    if (Flags.type != TAG_n) {
      if (Flags.type == TAG_q) {
        Eterm term = load_literal(S, Flags.val);
        while (is_list(term)) {
          Eterm* consp = list_val(term);
          Eterm elem = CAR(consp);
          switch (elem) {
            case am_little:
            flags |= BSF_LITTLE;
            break;
            case am_native:
            flags |= BSF_NATIVE;
            break;
          }
          term = CDR(consp);
        }
        ASSERT(is_nil(term));
      }
    }
    Flags.type = TAG_u;
    Flags.val = flags;
    do {
#if defined(WORDS_BIGENDIAN)
      if ((Flags).val & BSF_NATIVE) {
        (Flags).val &= ~(BSF_LITTLE|BSF_NATIVE);
      }
#else
      if ((Flags).val & BSF_NATIVE) {
        (Flags).val &= ~BSF_NATIVE;
        (Flags).val |= BSF_LITTLE;
      }
#endif
    } while (0);
    Flags.val = (segment << 3) | Flags.val;
    dst[2] = Flags;

    /* Store source. */
    dst[3] = src[4];        /* Src */

    /* Get size */
    Size = src[5];          /* Size */

    /* Translate type. */
    switch (src[0].val) {
      case am_append:
      type = BEAM_BSC_APPEND;
      break;
      case am_private_append:
      type = BEAM_BSC_PRIVATE_APPEND;
      break;
      case am_binary:
      {
        UWord bits;
        type = BEAM_BSC_BINARY;
        if (Size.type == TAG_a && Size.val == am_all) {
          type = BEAM_BSC_BINARY_ALL;
        } else if (Size.type == TAG_i &&
        (Sint) Size.val >= 0 &&
        beam_load_safe_mul(Size.val, unit, &bits) &&
        (bits >> (sizeof(Uint)-1)*8) == 0) {
          type = BEAM_BSC_BINARY_FIXED_SIZE;
          Size.type = TAG_u;
          Size.val = bits;
          unit = 0;
        }
      }
      break;
      case am_float:
      {
        UWord bits;
        type = BEAM_BSC_FLOAT;
        if (Size.type == TAG_i &&
        (Sint) Size.val >= 0 &&
        beam_load_safe_mul(Size.val, unit, &bits) &&
        (bits >> (sizeof(Uint)-1)*8) == 0) {
          type = BEAM_BSC_FLOAT_FIXED_SIZE;
          Size.type = TAG_u;
          Size.val = bits;
          unit = 0;
        }
      }
      break;
      case am_integer:
      {
        UWord bits;
        type = BEAM_BSC_INTEGER;
        if (Size.type == TAG_i &&
        (Sint) Size.val >= 0 &&
        beam_load_safe_mul(Size.val, unit, &bits) &&
        (bits >> (sizeof(Uint)-1)*8) == 0) {
          type = BEAM_BSC_INTEGER_FIXED_SIZE;
          Size.type = TAG_u;
          Size.val = bits;
          unit = 0;
        }
      }
      break;
      case am_string:
      type = BEAM_BSC_STRING;
      ASSERT(Size.type == TAG_i);
      ASSERT(unit == 8);
      Size.type = TAG_u;
      Size.val = Size.val; /* Size of string in bytes. */
      unit = 0;
      break;
      case am_utf8:
      type = BEAM_BSC_UTF8;
      break;
      case am_utf16:
      type = BEAM_BSC_UTF16;
      break;
      case am_utf32:
      type = BEAM_BSC_UTF32;
      Size.type = TAG_u;
      Size.val = 32;
      break;
      default:
      abort();
    }
    dst[0].type = TAG_u;
    dst[0].val = type;

    /* Store value of unit. */
    dst[1].val = unit;

    /* Store size. */
    dst[4] = Size;
  }
  return op;;
}
static BeamOp* element(LoaderState* S, BeamOpArg Fail, BeamOpArg Index, BeamOpArg Tuple, BeamOpArg Dst) {
  BeamOp* op;

  op = beam_load_new_op(S);
  if (!op) return NULL;
  op->next = NULL;;
  op->next = NULL;

  if (Index.type == TAG_i && Index.val > 0 &&
  Index.val <= ERTS_MAX_TUPLE_SIZE &&
  (Tuple.type == TAG_x || Tuple.type == TAG_y)) {
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(i_fast_element, 4);
      op->arity = 4;
#undef __make_opname__
    } while (0);
    op->a[0] = Tuple;
    op->a[1] = Fail;
    op->a[2].type = TAG_u;
    op->a[2].val = Index.val;
    op->a[3] = Dst;
  } else {
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(i_element, 4);
      op->arity = 4;
#undef __make_opname__
    } while (0);
    op->a[0] = Tuple;
    op->a[1] = Fail;
    op->a[2] = Index;
    op->a[3] = Dst;
  }

  return op;;
}
static BeamOp* get(LoaderState* S, BeamOpArg Src, BeamOpArg Dst) {
  BeamOp* op;
  Eterm key_term;

  op = beam_load_new_op(S);
  if (!op) return NULL;
  op->next = NULL;;
  key_term = beam_load_get_term(S, Src);
  if (is_value(key_term)) {
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(i_get_hash, 3);
      op->arity = 3;
#undef __make_opname__
    } while (0);
    op->a[0] = Src;
    op->a[1].type = TAG_u;
    if (!dictionary_hash(S,key_term,&op->a[1].val)) return NULL;
    op->a[2] = Dst;
  } else {
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(i_get, 2);
      op->arity = 2;
#undef __make_opname__
    } while (0);
    op->a[0] = Src;
    op->a[1] = Dst;
  }
  return op;;
}
static BeamOp* increment(LoaderState* S, BeamOpArg Reg, BeamOpArg Integer, BeamOpArg Dst) {
  do {
    BeamOp* op;
    op = beam_load_new_op(S);
  if (!op) return NULL;
    op->next = NULL;;
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(i_increment, 3);
      op->arity = 3;
#undef __make_opname__
    } while (0);
    op->a[0] = Reg;
    op->a[1].type = TAG_u;
    op->a[1].val = Integer.val;
    op->a[2] = Dst;
    return op;
  } while (0);;
}
static BeamOp* increment_from_minus(LoaderState* S, BeamOpArg Reg, BeamOpArg Integer, BeamOpArg Dst) {
  do {
    BeamOp* op;
    op = beam_load_new_op(S);
  if (!op) return NULL;
    op->next = NULL;;
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(i_increment, 3);
      op->arity = 3;
#undef __make_opname__
    } while (0);
    op->a[0] = Reg;
    op->a[1].type = TAG_u;
    op->a[1].val = -Integer.val;
    op->a[2] = Dst;
    return op;
  } while (0);;
}
static BeamOp* init_yregs(LoaderState* S, BeamOpArg N, BeamOpArg* Yregs) {
  BeamOp* first = NULL;
  BeamOp** p;

  p = &first;
  do {
    int i;
    for (i = 0; i < N.val; i++) {
      BeamOp* init;

      init = beam_load_new_op(S);
  if (!init) return NULL;
      init->next = NULL;;
      do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
        init->op = __make_opname__(i_init, 1);
        init->arity = 1;
#undef __make_opname__
      } while (0);
      init->a[0] = Yregs[i];
      *p = init;
      p = &init->next;
    }
  } while (0);
  return first;;
}
static BeamOp* is_function2(LoaderState* S, BeamOpArg Fail, BeamOpArg Fun, BeamOpArg Arity) {
  BeamOp* op;
  int literal_arity = Arity.type == TAG_i;
  int fun_is_reg = Fun.type == TAG_x || Fun.type == TAG_y;

  op = beam_load_new_op(S);
  if (!op) return NULL;
  op->next = NULL;;

  if (fun_is_reg && literal_arity) {
    /*
    * Most common case. Fun in a register and arity
    * is an integer literal.
    */
    if ((Uint)Arity.val > MAX_ARG) {
      /* Arity is negative or too big. */
      do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
        op->op = __make_opname__(jump, 1);
        op->arity = 1;
#undef __make_opname__
      } while (0);
      op->a[0] = Fail;
      return op;
    } else {
      do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
        op->op = __make_opname__(hot_is_function2, 3);
        op->arity = 3;
#undef __make_opname__
      } while (0);
      op->a[0] = Fail;
      op->a[1] = Fun;
      op->a[2].type = TAG_u;
      op->a[2].val = Arity.val;
      return op;
    }
  } else {
    /*
    * Handle extremely uncommon cases by a slower sequence.
    */
    BeamOp* move_fun;
    BeamOp* move_arity;

    move_fun = beam_load_new_op(S);
  if (!move_fun) return NULL;
    move_fun->next = NULL;;
    move_arity = beam_load_new_op(S);
  if (!move_arity) return NULL;
    move_arity->next = NULL;;

    move_fun->next = move_arity;
    move_arity->next = op;

    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      move_fun->op = __make_opname__(move, 2);
      move_fun->arity = 2;
#undef __make_opname__
    } while (0);
    move_fun->a[0] = Fun;
    move_fun->a[1].type = TAG_x;
    move_fun->a[1].val = 1022;

    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      move_arity->op = __make_opname__(move, 2);
      move_arity->arity = 2;
#undef __make_opname__
    } while (0);
    move_arity->a[0] = Arity;
    move_arity->a[1].type = TAG_x;
    move_arity->a[1].val = MAX_REG-1;

    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(cold_is_function2, 3);
      op->arity = 3;
#undef __make_opname__
    } while (0);
    op->a[0] = Fail;
    op->a[1].type = TAG_x;
    op->a[1].val = 1022;
    op->a[2].type = TAG_x;
    op->a[2].val = MAX_REG-1;
    return move_fun;
  };
}
static BeamOp* jump_tab(LoaderState* S, BeamOpArg Src, BeamOpArg Fail, BeamOpArg Size, BeamOpArg* Rest) {
  Sint min, max;
  Sint i;
  Sint size;
  Sint arity;
  int fixed_args;
  BeamOp* op;

  ASSERT(Size.val >= 2 && Size.val % 2 == 0);

  /* Don't generate a jump table if there's only one choice */
  if (Size.val == 2) {
    BeamOp* jump;

    op = beam_load_new_op(S);
  if (!op) return NULL;
    op->next = NULL;;
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(is_ne_exact, 3);
      op->arity = 3;
#undef __make_opname__
    } while (0);
    op->a[0] = Rest[1];
    op->a[1] = Src;
    op->a[2] = Rest[0];

    jump = beam_load_new_op(S);
  if (!jump) return NULL;
    jump->next = NULL;;
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      jump->op = __make_opname__(jump, 1);
      jump->arity = 1;
#undef __make_opname__
    } while (0);
    jump->a[0] = Fail;

    op->next = jump;
    jump->next = NULL;
    return op;
  }

  /* Calculate the minimum and maximum values and size of jump table. */
  ASSERT(Rest[0].type == TAG_i);
  min = max = Rest[0].val;
  for (i = 2; i < Size.val; i += 2) {
    ASSERT(Rest[i].type == TAG_i && Rest[i+1].type == TAG_f);
    if (Rest[i].val < min) {
      min = Rest[i].val;
    } else if (max < Rest[i].val) {
      max = Rest[i].val;
    }
  }
  size = max - min + 1;

  /* Allocate structure and fill in the fixed fields. */
  op = beam_load_new_op(S);
  if (!op) return NULL;
  op->next = NULL;;
  op->next = NULL;
  if (min == 0) {
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(i_jump_on_val_zero, 3);
      op->arity = 3;
#undef __make_opname__
    } while (0);
  } else {
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(i_jump_on_val, 4);
      op->arity = 4;
#undef __make_opname__
    } while (0);
  }
  fixed_args = op->arity;
  arity = fixed_args + size;
  ASSERT(op->a == op->def_args);

  op->arity = arity;
  op->a = beam_palloc(S->program, 1, op->arity * sizeof(BeamOpArg));
  if (!op->a) return NULL;;
  op->a[0] = Src;
  op->a[1] = Fail;
  op->a[2].type = TAG_u;
  op->a[2].val = size;
  op->a[3].type = TAG_u;
  op->a[3].val = min;

  /* Fill in the jump table. */
  for (i = fixed_args; i < arity; i++) {
    op->a[i] = Fail;
  }

  for (i = 0; i < Size.val; i += 2) {
    Sint index = fixed_args + Rest[i].val - min;
    ASSERT(fixed_args <= index && index < arity);
    op->a[index] = Rest[i+1];
  }

  return op;;
}
static BeamOp* literal_timeout(LoaderState* S, BeamOpArg Fail, BeamOpArg Time) {
  do {
    BeamOp* op;
    Sint timeout;

    op = beam_load_new_op(S);
  if (!op) return NULL;
    op->next = NULL;;
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(wait_timeout_unlocked_int, 2);
      op->arity = 2;
#undef __make_opname__
    } while (0);
    op->a[0].type = TAG_u;
    op->a[1] = Fail;

    if (Time.type == TAG_i && (timeout = Time.val) >= 0 &&
#if defined(ARCH_64)
    (timeout >> 32) == 0
#else
    1
#endif
    ) {
      op->a[0].val = timeout;
#if !defined(ARCH_64)
    } else if (Time.type == TAG_q) {
      Eterm big = beamfile_get_literal(&S->beam, Time.val);

      if (is_not_big(big)) {
        goto error;
      }

      if (big_arity(big) > 1 || big_sign(big)) {
        goto error;
      } else {
        Uint u;
        (void) term_to_Uint(big, &u);
        op->a[0].val = (BeamInstr) u;
      }
#endif
    } else {
#if !defined(ARCH_64)
      error:
#endif
      do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
        op->op = __make_opname__(i_wait_error, 0);
        op->arity = 0;
#undef __make_opname__
      } while (0);
    }
    return op;
  } while (0);;
}
static BeamOp* literal_timeout_locked(LoaderState* S, BeamOpArg Fail, BeamOpArg Time) {
  do {
    BeamOp* op;
    Sint timeout;

    op = beam_load_new_op(S);
  if (!op) return NULL;
    op->next = NULL;;
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(wait_timeout_locked_int, 2);
      op->arity = 2;
#undef __make_opname__
    } while (0);
    op->a[0].type = TAG_u;
    op->a[1] = Fail;

    if (Time.type == TAG_i && (timeout = Time.val) >= 0 &&
#if defined(ARCH_64)
    (timeout >> 32) == 0
#else
    1
#endif
    ) {
      op->a[0].val = timeout;
#if !defined(ARCH_64)
    } else if (Time.type == TAG_q) {
      Eterm big = beamfile_get_literal(&S->beam, Time.val);

      if (is_not_big(big)) {
        goto error;
      }

      if (big_arity(big) > 1 || big_sign(big)) {
        goto error;
      } else {
        Uint u;
        (void) term_to_Uint(big, &u);
        op->a[0].val = (BeamInstr) u;
      }
#endif
    } else {
#if !defined(ARCH_64)
      error:
#endif
      do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
        op->op = __make_opname__(i_wait_error_locked, 0);
        op->arity = 0;
#undef __make_opname__
      } while (0);
    }
    return op;
  } while (0);;
}
static BeamOp* make_fun3(LoaderState* S, BeamOpArg Idx, BeamOpArg Dst, BeamOpArg NumFree, BeamOpArg* Env) {
  BeamOp* op;

  op = beam_load_new_op(S);
  if (!op) return NULL;
  op->next = NULL;;

  if (Idx.val < S->program->lambda_count) {
    BeamFile_LambdaEntry *entry = &S->program->lambdas[Idx.val];

    if (NumFree.val == entry->num_free) {
      if (entry->num_free == 0) {
        do {
          SWord literal;

          /* If we haven't already done so, we need to create a placeholder for the
          * lambda. */
          literal = S->lambda_literals[Idx.val];
          if (literal == ERTS_SWORD_MAX) {
            Eterm tmp_hp[ERL_FUN_SIZE];
            ErlFunThing *funp;

            funp = (ErlFunThing*)tmp_hp;
            funp->thing_word = MAKE_FUN_HEADER(entry->arity, 0, 0);
            funp->entry.exp = NULL;

            literal = load_fun_literal(S, (size_t)Idx.val, make_fun((Eterm*)funp));
            S->lambda_literals[Idx.val] = literal;
          }

          do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
            op->op = __make_opname__(move, 2);
            op->arity = 2;
#undef __make_opname__
          } while (0);
          (op)->a[0].type = TAG_q;
          (op)->a[0].val = literal;
          (op)->a[1] = Dst;
        } while (0);
      } else {
        do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
          op->op = __make_opname__(i_make_fun3, 4);
          op->arity = 4;
#undef __make_opname__
        } while (0);
        ASSERT(op->a == op->def_args);

        op->arity = 4 + entry->num_free;
        op->a = beam_palloc(S->program, op->arity, sizeof(BeamOpArg));
  if (!op->a) return NULL;;

        (op)->a[0].type = TAG_u;
        (op)->a[0].val = Idx.val;
        (op)->a[1] = Dst;
        (op)->a[2].type = TAG_u;
        (op)->a[2].val = entry->arity - entry->num_free;
        (op)->a[3].type = TAG_u;
        (op)->a[3].val = entry->num_free;

        for (int i = 0; i < entry->num_free; i++) {
          (op)->a[4 + i] = Env[i];
        };
      }

      return op;
    }
  }

  do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
    op->op = __make_opname__(i_lambda_error, 1);
    op->arity = 1;
#undef __make_opname__
  } while (0);
  op->a[0].type = TAG_o;
  op->a[0].val = 0;
  return op;;
}
static BeamOp* plus_from_minus(LoaderState* S, BeamOpArg Fail, BeamOpArg Live, BeamOpArg Src, BeamOpArg Integer, BeamOpArg Dst) {
  BeamOp* op;

  ASSERT(Integer.type == TAG_i && IS_SSMALL(-(Sint)Integer.val));

  op = beam_load_new_op(S);
  if (!op) return NULL;
  op->next = NULL;;
  do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
    op->op = __make_opname__(gen_plus, 5);
    op->arity = 5;
#undef __make_opname__
  } while (0);
  op->a[0] = Fail;
  op->a[1] = Live;
  op->a[2] = Src;
  op->a[3].type = TAG_i;
  op->a[3].val = -(Sint)Integer.val;
  op->a[4] = Dst;

  return op;;
}
static BeamOp* select_literals(LoaderState* S, BeamOpArg Src, BeamOpArg Fail, BeamOpArg Size, BeamOpArg* Rest) {
  BeamOp* op;
  BeamOp* jump;
  BeamOp** prev_next = &op;

  int i;

  for (i = 0; i < Size.val; i += 2) {
    BeamOp* op;
    ASSERT(Rest[i].type == TAG_q);

    op = beam_load_new_op(S);
  if (!op) return NULL;
    op->next = NULL;;
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(is_ne_exact, 3);
      op->arity = 3;
#undef __make_opname__
    } while (0);
    op->a[0] = Rest[i+1];
    op->a[1] = Src;
    op->a[2] = Rest[i];
    *prev_next = op;
    prev_next = &op->next;
  }

  jump = beam_load_new_op(S);
  if (!jump) return NULL;
  jump->next = NULL;;
  do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
    jump->op = __make_opname__(jump, 1);
    jump->arity = 1;
#undef __make_opname__
  } while (0);
  jump->next = NULL;
  jump->a[0] = Fail;
  *prev_next = jump;
  return op;;
}
static BeamOp* select_tuple_arity(LoaderState* S, BeamOpArg Src, BeamOpArg Fail, BeamOpArg Size, BeamOpArg* Rest) {
  BeamOp* op;
  BeamOpArg *tmp;
  int arity = Size.val + 3;
  int size = Size.val / 2;
  int i, j, align = 0;

  /* Verify the validity of the list. */

  if (Size.val % 2 != 0) {
    return NULL;
  }

  for (i = 0; i < Size.val; i += 2) {
    if (Rest[i].type != TAG_u || Rest[i+1].type != TAG_f) {
      return NULL;
    }
  }

  /*
  * Use a special-cased instruction if there are only two values.
  */
  if (size == 2) {
    op = beam_load_new_op(S);
  if (!op) return NULL;
    op->next = NULL;;
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(i_select_tuple_arity2, 4);
      op->arity = 4;
#undef __make_opname__
    } while (0);
    ASSERT(op->a == op->def_args);

    op->arity = arity - 1;
    op->a = beam_palloc(S->program, op->arity, sizeof(BeamOpArg));;
    if (!op->a) return NULL;
    op->next = NULL;
    op->a[0] = Src;
    op->a[1] = Fail;
    op->a[2].type = TAG_u;
    op->a[2].val  = Rest[0].val;
    op->a[3].type = TAG_u;
    op->a[3].val  = Rest[2].val;
    op->a[4] = Rest[1];
    op->a[5] = Rest[3];

    return op;
  }

  /*
  * Generate the generic instruction.
  * Assumption:
  *   Few different tuple arities to select on (fewer than 20).
  *   Use linear scan approach.
  */

  align = 1;

  arity += 2*align;
  size  += align;

  op = beam_load_new_op(S);
  if (!op) return NULL;
  op->next = NULL;;
  do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
    op->op = __make_opname__(i_select_tuple_arity, 3);
    op->arity = 3;
#undef __make_opname__
  } while (0);
  ASSERT(op->a == op->def_args);

  op->arity = arity;
  op->a = beam_palloc(S->program, op->arity, sizeof(BeamOpArg));;
  if (!op->a) return NULL;
  op->next = NULL;
  op->a[0] = Src;
  op->a[1] = Fail;
  op->a[2].type = TAG_u;
  op->a[2].val = size;

  tmp = (BeamOpArg *) beam_palloc(S->program, arity-2*align, sizeof(BeamOpArg));

  if (!tmp) return NULL;
  for (i = 3; i < arity - 2*align; i+=2) {
    tmp[i-3].type = TAG_v;
    tmp[i-3].val  = make_arityval_unchecked(Rest[i-3].val);
    tmp[i-2]      = Rest[i-2];
  }

  /* Sort the values to make them useful for a binary or sentinel search. */
  beam_load_sort_select_vals(tmp, size - align);

  j = 3;
  for (i = 3; i < arity - 2*align; i += 2) {
    op->a[j]        = tmp[i-3];
    op->a[j + size] = tmp[i-2];
    j++;
  }

  /* Temporary argument arrays belong to the preparation arena. */

  op->a[j].type = TAG_u;
  op->a[j].val  = ~((BeamInstr)0);
  op->a[j+size] = Fail;

  return op;;
}
static BeamOp* select_val(LoaderState* S, BeamOpArg Src, BeamOpArg Fail, BeamOpArg Size, BeamOpArg* Rest) {
  BeamOp* op;
  BeamOpArg *tmp;
  int arity;
  /* Unicode-security tables are larger than the X-register file. */
  if (Size.type!=TAG_u || Size.val<2 || Size.val%2 || Size.val>65536) { S->program->error.status=BEAM_BEAM_LIMIT; return NULL; }
  arity = Size.val + 3;
  int size = Size.val / 2;
  int i, j, align = 0;

  if (size == 2) {
    /*
    * Use a special-cased instruction if there are only two values.
    */

    op = beam_load_new_op(S);
  if (!op) return NULL;
    op->next = NULL;;
    op->next = NULL;
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(i_select_val2, 4);
      op->arity = 4;
#undef __make_opname__
    } while (0);
    ASSERT(op->a == op->def_args);

    op->arity = arity - 1;
    op->a = beam_palloc(S->program, op->arity, sizeof(BeamOpArg));;
    if (!op->a) return NULL;
    op->a[0] = Src;
    op->a[1] = Fail;
    op->a[2] = Rest[0];
    op->a[3] = Rest[2];
    op->a[4] = Rest[1];
    op->a[5] = Rest[3];

    return op;
  }

  if (size <= 10) {
    /* Use linear search. Reserve place for a sentinel. */
    align = 1;
  }

  arity += 2*align;
  size  += align;

  op = beam_load_new_op(S);
  if (!op) return NULL;
  op->next = NULL;;
  op->next = NULL;
  if (align == 0) {
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(i_select_val_bins, 3);
      op->arity = 3;
#undef __make_opname__
    } while (0);
  } else {
    do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
      op->op = __make_opname__(i_select_val_lins, 3);
      op->arity = 3;
#undef __make_opname__
    } while (0);
  }
  ASSERT(op->a == op->def_args);

  op->arity = arity;
  op->a = beam_palloc(S->program, op->arity, sizeof(BeamOpArg));;
  if (!op->a) return NULL;
    op->a[0] = Src;
  op->a[1] = Fail;
  op->a[2].type = TAG_u;
  op->a[2].val = size;

  tmp = beam_palloc(S->program, arity-2*align, sizeof(BeamOpArg));

  if (!tmp) return NULL;
  for (i = 3; i < arity - 2*align; i++) {
    tmp[i-3] = Rest[i-3];
  }

  /* Sort the values to make them useful for a binary or sentinel search. */
  beam_load_sort_select_vals(tmp, size - align);

  j = 3;
  for (i = 3; i < arity - 2*align; i += 2) {
    op->a[j]      = tmp[i-3];
    op->a[j+size] = tmp[i-2];
    j++;
  }

  /* Owned temporary preparation arena. */

  if (align) {
    /* Add sentinel for linear search. */
    op->a[j].type = TAG_u;
    op->a[j].val  = ~((BeamInstr)0);
    op->a[j+size] = Fail;
  }

#ifdef DEBUG
  for (i = 0; i < size - 1; i++) {
    ASSERT(op->a[i+3].val <= op->a[i+4].val);
  }
#endif

  return op;;
}
static BeamOp* split_values(LoaderState* S, BeamOpArg Src, BeamOpArg TypeFail, BeamOpArg Fail, BeamOpArg Size, BeamOpArg* Rest) {
  BeamOp* op1;
  BeamOp* op2;
  BeamOp* label;
  BeamOp* is_integer;
  int i;

  ASSERT(Size.val >= 2 && Size.val % 2 == 0);

  is_integer = beam_load_new_op(S);
  if (!is_integer) return NULL;
  is_integer->next = NULL;;
  do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
    is_integer->op = __make_opname__(is_integer, 2);
    is_integer->arity = 2;
#undef __make_opname__
  } while (0);
  is_integer->a[0] = TypeFail;
  is_integer->a[1] = Src;

  label = beam_load_new_op(S);
  if (!label) return NULL;
  label->next = NULL;;
  do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
    label->op = __make_opname__(label, 1);
    label->arity = 1;
#undef __make_opname__
  } while (0);
  label->a[0].type = TAG_u;
  label->a[0].val = beam_transform_new_label(S);

  do {
    op1 = beam_load_new_op(S);
  if (!op1) return NULL;
    op1->next = NULL;
  } while (0);
  do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
    op1->op = __make_opname__(select_val, 3);
    op1->arity = 3;
#undef __make_opname__
  } while (0);
  ASSERT(op1->a == op1->def_args);

  op1->arity = 3 + Size.val;
  op1->a = beam_palloc(S->program, 1, op1->arity * sizeof(BeamOpArg));
  if (!op1->a) return NULL;;
  op1->a[0] = Src;
  op1->a[1].type = TAG_f;
  op1->a[1].val = label->a[0].val;
  op1->a[2].type = TAG_u;
  op1->a[2].val = 0;

  do {
    op2 = beam_load_new_op(S);
  if (!op2) return NULL;
    op2->next = NULL;
  } while (0);
  do {
#define __make_opname__(NAME, ARITY) genop_##NAME##_##ARITY
    op2->op = __make_opname__(select_val, 3);
    op2->arity = 3;
#undef __make_opname__
  } while (0);
  ASSERT(op2->a == op2->def_args);

  op2->arity = 3 + Size.val;
  op2->a = beam_palloc(S->program, 1, op2->arity * sizeof(BeamOpArg));
  if (!op2->a) return NULL;;
  op2->a[0] = Src;
  op2->a[1] = Fail;
  op2->a[2].type = TAG_u;
  op2->a[2].val = 0;

  /* Split the list. */
  ASSERT(Size.type == TAG_u);
  for (i = 0; i < Size.val; i += 2) {
    BeamOp* op = (Rest[i].type == TAG_q) ? op2 : op1;
    int dst = 3 + op->a[2].val;

    ASSERT(Rest[i+1].type == TAG_f);
    op->a[dst] = Rest[i];
    op->a[dst+1] = Rest[i+1];
    op->arity += 2;
    op->a[2].val += 2;
  }
  ASSERT(op1->a[2].val > 0);
  ASSERT(op2->a[2].val > 0);

  /* Order the instruction sequence appropriately. */
  if (TypeFail.val == Fail.val) {
    /*
    * select_val L1 S ... (small numbers)
    * label L1
    * is_integer Fail S
    * select_val Fail S ... (bignums)
    */
    op1->next = label;
    label->next = is_integer;
    is_integer->next = op2;
  } else {
    /*
    * is_integer TypeFail S
    * select_val L1 S ... (small numbers)
    * label L1
    * select_val Fail S ... (bignums)
    */
    is_integer->next = op1;
    op1->next = label;
    label->next = op2;
    op1 = is_integer;
  }
  op2->next = NULL;

  return op1;;
}
static int beam_transform_engine(LoaderState* st) {
  BeamOpArg v0, v1, v2, v3, v4, v5, v6, v7, v8;
  BeamOp* first = st->genop;
  BeamOp* instr = first;
  BeamOp* keep;
  BeamOpArg* rest_args;
  int num_rest_args;
  switch (first->op) {
    case 12: /* allocate/2 */

    /*
     * Line emu/ops.tab(116):
     *   allocate Ns Live | init_yregs N Yregs=* => allocate(Ns, Live, N, Yregs)
     */

    v0 = instr->a[0]; /* Ns */
    v1 = instr->a[1]; /* Live */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 172) { /* init_yregs/1 */
      goto fail1;
    }
    v2 = instr->a[0]; /* N */
    /* Store dynamic arguments (Yregs) */
    num_rest_args = instr->arity - 1;
    rest_args = &instr->a[1];
    /* Call generator allocate() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = allocate(st, v0, v1, v2, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail1;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(838):
     *   allocate Need Regs | i_init Y => allocate_init Need Regs Y
     */

  fail1:
    instr = first;
    v0 = instr->a[0]; /* Need */
    v1 = instr->a[1]; /* Regs */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 211) { /* i_init/1 */
      return TE_FAIL;
    }
    v2 = instr->a[0]; /* Y */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 293;
    instr->arity = 3;
    instr->a[0] = v0; /* Need */
    instr->a[1] = v1; /* Regs */
    instr->a[2] = v2; /* Y */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 13: /* allocate_heap/3 */

    /*
     * Line emu/ops.tab(118):
     *   allocate_heap Ns Nh Live | init_yregs N Yregs=* => allocate_heap(Ns, Nh, Live, N, Yregs)
     */

    v0 = instr->a[0]; /* Ns */
    v1 = instr->a[1]; /* Nh */
    v2 = instr->a[2]; /* Live */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 172) { /* init_yregs/1 */
      goto fail3;
    }
    v3 = instr->a[0]; /* N */
    /* Store dynamic arguments (Yregs) */
    num_rest_args = instr->arity - 1;
    rest_args = &instr->a[1];
    /* Call generator allocate_heap() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = allocate_heap(st, v0, v1, v2, v3, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail3;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(141):
     *   allocate_heap S u==0 R => allocate S R
     */

  fail3:
    instr = first;
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      return TE_FAIL;
    }
    v1 = instr->a[2]; /* R */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 12;
    instr->arity = 2;
    instr->a[0] = v0; /* S */
    instr->a[1] = v1; /* R */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 348: /* bad_bs_match/1 */

    /*
     * Line emu/ops.tab(1158):
     *   bad_bs_match _A | never() => _
     */

    /* Call predicate never() */
    if (!never(st)) {
      return TE_FAIL;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 72: /* badmatch/1 */

    /*
     * Line emu/ops.tab(273):
     *   badmatch NotInX=cy => move NotInX x | badmatch x
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8470) == 0) { /* c y  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* NotInX */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 72;
    instr->arity = 1;
    /* Store value x=1023 */
    instr->a[0].type = TAG_x;
    instr->a[0].val = 1023;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* NotInX */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 9: /* bif0/2 */

    /*
     * Line emu/ops.tab(983):
     *   bif0 u$bif:erlang:self/0 Dst=d => self Dst
     */

    /* Is argument 1 BIF_self_0? */
    TR_REQUIRE(instr->a[0].type == TAG_u);
    if (instr->a[0].type != TAG_u) {
      goto fail7;
    } else {
      Uint i; TR_REQUIRE(instr->a[0].type == TAG_u && instr->a[0].val >= 0); i = (Uint)instr->a[0].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail7;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail7; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_self_0]) {
          goto fail7; /* Not BIF_self_0 */
        }

      }
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* d  */
      goto fail7;
    }
    v0 = instr->a[1]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 310;
    instr->arity = 1;
    instr->a[0] = v0; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(984):
     *   bif0 u$bif:erlang:node/0 Dst=d => node Dst
     */

  fail7:
    instr = first;
    /* Is argument 1 BIF_node_0? */
    TR_REQUIRE(instr->a[0].type == TAG_u);
    if (instr->a[0].type != TAG_u) {
      return TE_FAIL;
    } else {
      Uint i; TR_REQUIRE(instr->a[0].type == TAG_u && instr->a[0].val >= 0); i = (Uint)instr->a[0].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        return TE_FAIL;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          return TE_FAIL; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_node_0]) {
          return TE_FAIL; /* Not BIF_node_0 */
        }

      }
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* d  */
      return TE_FAIL;
    }
    v0 = instr->a[1]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 311;
    instr->arity = 1;
    instr->a[0] = v0; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 10: /* bif1/4 */

    /*
     * Line emu/ops.tab(987):
     *   bif1 Fail=f _Bif=u$bif:erlang:hd/1 Src=x Dst=x => is_nonempty_list_get_hd Fail Src Dst
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail9;
    }
    v0 = instr->a[0]; /* Fail */
    /* Is variable _Bif BIF_hd_1? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail9;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail9;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail9; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_hd_1]) {
          goto fail9; /* Not BIF_hd_1 */
        }

      }
    }
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      goto fail9;
    }
    v2 = instr->a[2]; /* Src */
    /* Test type */
    if (((1 << instr->a[3].type) & 8) == 0) { /* x  */
      goto fail9;
    }
    v3 = instr->a[3]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 288;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v2; /* Src */
    instr->a[2] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(989):
     *   bif1 Fail=f _Bif=u$bif:erlang:tl/1 Src=x Dst=x => is_nonempty_list_get_tl Fail Src Dst
     */

  fail9:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail10;
    }
    v0 = instr->a[0]; /* Fail */
    /* Is variable _Bif BIF_tl_1? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail10;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail10;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail10; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_tl_1]) {
          goto fail10; /* Not BIF_tl_1 */
        }

      }
    }
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      goto fail10;
    }
    v2 = instr->a[2]; /* Src */
    /* Test type */
    if (((1 << instr->a[3].type) & 8) == 0) { /* x  */
      goto fail10;
    }
    v3 = instr->a[3]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 289;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v2; /* Src */
    instr->a[2] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(992):
     *   bif1 _Fail _Bif=u$bif:erlang:get/1 Src=s Dst=d => get(Src, Dst)
     */

  fail10:
    instr = first;
    /* Is variable _Bif BIF_get_1? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail11;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail11;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail11; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_get_1]) {
          goto fail11; /* Not BIF_get_1 */
        }

      }
    }
    /* Test type */
    if (((1 << instr->a[2].type) & 8478) == 0) { /* s  */
      goto fail11;
    }
    v2 = instr->a[2]; /* Src */
    /* Test type */
    if (((1 << instr->a[3].type) & 24) == 0) { /* d  */
      goto fail11;
    }
    v3 = instr->a[3]; /* Dst */
    /* Call generator get() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = get(st, v2, v3);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail11;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(997):
     *   bif1 p Bif S1 Dst => i_bif1_body S1 Bif Dst
     */

  fail11:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      goto fail12;
    }
    v0 = instr->a[1]; /* Bif */
    v1 = instr->a[2]; /* S1 */
    v2 = instr->a[3]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 315;
    instr->arity = 3;
    instr->a[0] = v1; /* S1 */
    instr->a[1] = v0; /* Bif */
    instr->a[2] = v2; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(998):
     *   bif1 Fail=f Bif S1 Dst => i_bif1 S1 Fail Bif Dst
     */

  fail12:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Bif */
    v2 = instr->a[2]; /* S1 */
    v3 = instr->a[3]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 314;
    instr->arity = 4;
    instr->a[0] = v2; /* S1 */
    instr->a[1] = v0; /* Fail */
    instr->a[2] = v1; /* Bif */
    instr->a[3] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 11: /* bif2/5 */

    /*
     * Line emu/ops.tab(995):
     *   bif2 Jump=j u$bif:erlang:element/2 S1=s S2=xy Dst=d => element(Jump, S1, S2, Dst)
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 544) == 0) { /* j  */
      goto fail14;
    }
    v0 = instr->a[0]; /* Jump */
    /* Is argument 2 BIF_element_2? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail14;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail14;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail14; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_element_2]) {
          goto fail14; /* Not BIF_element_2 */
        }

      }
    }
    /* Test type */
    if (((1 << instr->a[2].type) & 8478) == 0) { /* s  */
      goto fail14;
    }
    v1 = instr->a[2]; /* S1 */
    /* Test type */
    if (((1 << instr->a[3].type) & 24) == 0) { /* x y  */
      goto fail14;
    }
    v2 = instr->a[3]; /* S2 */
    /* Test type */
    if (((1 << instr->a[4].type) & 24) == 0) { /* d  */
      goto fail14;
    }
    v3 = instr->a[4]; /* Dst */
    /* Call generator element() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = element(st, v0, v1, v2, v3);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail14;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1000):
     *   bif2 p Bif S1 S2 Dst => i_bif2_body S2 S1 Bif Dst
     */

  fail14:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      goto fail15;
    }
    v0 = instr->a[1]; /* Bif */
    v1 = instr->a[2]; /* S1 */
    v2 = instr->a[3]; /* S2 */
    v3 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 317;
    instr->arity = 4;
    instr->a[0] = v2; /* S2 */
    instr->a[1] = v1; /* S1 */
    instr->a[2] = v0; /* Bif */
    instr->a[3] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1001):
     *   bif2 Fail=f Bif S1 S2 Dst => i_bif2 S2 S1 Fail Bif Dst
     */

  fail15:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Bif */
    v2 = instr->a[2]; /* S1 */
    v3 = instr->a[3]; /* S2 */
    v4 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 316;
    instr->arity = 5;
    instr->a[0] = v3; /* S2 */
    instr->a[1] = v2; /* S1 */
    instr->a[2] = v0; /* Fail */
    instr->a[3] = v1; /* Bif */
    instr->a[4] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 185: /* bif3/6 */

    /*
     * Line emu/ops.tab(1003):
     *   bif3 p Bif S1 S2 S3 Dst => i_bif3_body S3 S2 S1 Bif Dst
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      goto fail17;
    }
    v0 = instr->a[1]; /* Bif */
    v1 = instr->a[2]; /* S1 */
    v2 = instr->a[3]; /* S2 */
    v3 = instr->a[4]; /* S3 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 319;
    instr->arity = 5;
    instr->a[0] = v3; /* S3 */
    instr->a[1] = v2; /* S2 */
    instr->a[2] = v1; /* S1 */
    instr->a[3] = v0; /* Bif */
    instr->a[4] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1004):
     *   bif3 Fail=f Bif S1 S2 S3 Dst => i_bif3 S3 S2 S1 Fail Bif Dst
     */

  fail17:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Bif */
    v2 = instr->a[2]; /* S1 */
    v3 = instr->a[3]; /* S2 */
    v4 = instr->a[4]; /* S3 */
    v5 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 318;
    instr->arity = 6;
    instr->a[0] = v4; /* S3 */
    instr->a[1] = v3; /* S2 */
    instr->a[2] = v2; /* S1 */
    instr->a[3] = v0; /* Fail */
    instr->a[4] = v1; /* Bif */
    instr->a[5] = v5; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 177: /* bs_create_bin/6 */

    /*
     * Line emu/ops.tab(1316):
     *   bs_create_bin Fail Alloc=u Live=u Unit=u Dst=xy N=u Segments=* => create_bin(Fail, Alloc, Live, Unit, Dst, N, Segments)
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Alloc */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* Live */
    /* Test type */
    if (((1 << instr->a[3].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v3 = instr->a[3]; /* Unit */
    /* Test type */
    if (((1 << instr->a[4].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v4 = instr->a[4]; /* Dst */
    /* Test type */
    if (((1 << instr->a[5].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v5 = instr->a[5]; /* N */
    /* Store dynamic arguments (Segments) */
    num_rest_args = instr->arity - 6;
    rest_args = &instr->a[6];
    /* Call generator create_bin() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = create_bin(st, v0, v1, v2, v3, v4, v5, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        return TE_FAIL;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 119: /* bs_get_binary2/7 */
      return TE_UNSUPPORTED;

    case 118: /* bs_get_float2/7 */
      return TE_UNSUPPORTED;

    case 117: /* bs_get_integer2/7 */
      return TE_UNSUPPORTED;

    case 167: /* bs_get_position/3 */

    /*
     * Line emu/ops.tab(1274):
     *    bs_get_position Src Dst _Live => i_bs_get_position Src Dst
     */

    v0 = instr->a[0]; /* Src */
    v1 = instr->a[1]; /* Dst */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 367;
    instr->arity = 2;
    instr->a[0] = v0; /* Src */
    instr->a[1] = v1; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 140: /* bs_get_utf16/5 */
      return TE_UNSUPPORTED;

    case 142: /* bs_get_utf32/5 */

    /*
     * Line emu/ops.tab(1298):
     *   bs_get_utf32 Fail=f Ms=xy Live=u Flags=u Dst | equal(Ms, Dst) => bs_get_integer2 Fail Ms Live i=32 u=1 Flags x | i_bs_validate_unicode_retract Fail x Ms | move x Dst
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail26;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail26;
    }
    v1 = instr->a[1]; /* Ms */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail26;
    }
    v2 = instr->a[2]; /* Live */
    /* Test type */
    if (((1 << instr->a[3].type) & 1) == 0) { /* u  */
      goto fail26;
    }
    v3 = instr->a[3]; /* Flags */
    v4 = instr->a[4]; /* Dst */
    /* Call predicate equal() */
    if (!equal(st, v1, v4)) {
      goto fail26;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 64;
    instr->arity = 2;
    /* Store value x=1023 */
    instr->a[0].type = TAG_x;
    instr->a[0].val = 1023;
    instr->a[1] = v4; /* Dst */
    /* Create instruction: i_bs_validate_unicode_retract/3 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 370;
      instr->arity = 3;
    }
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v1; /* Ms */
    /* Create instruction: bs_get_integer2/7 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 117;
      instr->arity = 7;
    }
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Ms */
    instr->a[2] = v2; /* Live */
    /* Store value i=32 */
    instr->a[3].type = TAG_i;
    instr->a[3].val = 32;
    /* Store value u=1 */
    instr->a[4].type = TAG_u;
    instr->a[4].val = 1;
    instr->a[5] = v3; /* Flags */
    /* Store value x=1023 */
    instr->a[6].type = TAG_x;
    instr->a[6].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1302):
     *   bs_get_utf32 Fail=f Ms=xy Live=u Flags=u Dst=d => bs_get_integer2 Fail Ms Live i=32 u=1 Flags Dst | i_bs_validate_unicode_retract Fail Dst Ms
     */

  fail26:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Ms */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* Live */
    /* Test type */
    if (((1 << instr->a[3].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v3 = instr->a[3]; /* Flags */
    /* Test type */
    if (((1 << instr->a[4].type) & 24) == 0) { /* d  */
      return TE_FAIL;
    }
    v4 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 370;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v4; /* Dst */
    instr->a[2] = v1; /* Ms */
    /* Create instruction: bs_get_integer2/7 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 117;
      instr->arity = 7;
    }
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Ms */
    instr->a[2] = v2; /* Live */
    /* Store value i=32 */
    instr->a[3].type = TAG_i;
    instr->a[3].val = 32;
    /* Store value u=1 */
    instr->a[4].type = TAG_u;
    instr->a[4].val = 1;
    instr->a[5] = v3; /* Flags */
    instr->a[6] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 138: /* bs_get_utf8/5 */

    /*
     * Line emu/ops.tab(1285):
     *   bs_get_utf8 Fail=f Ms=xy u u Dst=d => i_bs_get_utf8 Ms Fail Dst
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Ms */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[3].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[4].type) & 24) == 0) { /* d  */
      return TE_FAIL;
    }
    v2 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 368;
    instr->arity = 3;
    instr->a[0] = v1; /* Ms */
    instr->a[1] = v0; /* Fail */
    instr->a[2] = v2; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 182: /* bs_match/3 */

    /*
     * Line emu/ops.tab(1101):
     *   bs_match Fail Ctx Size Rest=* => bs_match(Fail, Ctx, Size, Rest)
     */

    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Ctx */
    v2 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call generator bs_match() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = bs_match(st, v0, v1, v2, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        return TE_FAIL;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 132: /* bs_match_string/4 */

    /*
     * Line emu/ops.tab(1165):
     *   bs_match_string Fail Ms Bits Val => i_bs_match_string Ms Fail Bits Val
     */

    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Ms */
    v2 = instr->a[2]; /* Bits */
    v3 = instr->a[3]; /* Val */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 349;
    instr->arity = 4;
    instr->a[0] = v1; /* Ms */
    instr->a[1] = v0; /* Fail */
    instr->a[2] = v2; /* Bits */
    instr->a[3] = v3; /* Val */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 120: /* bs_skip_bits2/5 */

    /*
     * Line emu/ops.tab(1208):
     *   bs_skip_bits2 Fail=f Ms=xy Sz=xy Unit=u _Flags=u => i_bs_skip_bits2 Ms Sz Fail Unit
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail31;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail31;
    }
    v1 = instr->a[1]; /* Ms */
    /* Test type */
    if (((1 << instr->a[2].type) & 24) == 0) { /* x y  */
      goto fail31;
    }
    v2 = instr->a[2]; /* Sz */
    /* Test type */
    if (((1 << instr->a[3].type) & 1) == 0) { /* u  */
      goto fail31;
    }
    v3 = instr->a[3]; /* Unit */
    /* Test type */
    if (((1 << instr->a[4].type) & 1) == 0) { /* u  */
      goto fail31;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 360;
    instr->arity = 4;
    instr->a[0] = v1; /* Ms */
    instr->a[1] = v2; /* Sz */
    instr->a[2] = v0; /* Fail */
    instr->a[3] = v3; /* Unit */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1215):
     *   bs_skip_bits2 Fail=f Ms=xy Sz Unit=u Flags=u => move Sz x | bs_skip_bits2 Fail Ms x Unit Flags
     */

  fail31:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Ms */
    v2 = instr->a[2]; /* Sz */
    /* Test type */
    if (((1 << instr->a[3].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v3 = instr->a[3]; /* Unit */
    /* Test type */
    if (((1 << instr->a[4].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v4 = instr->a[4]; /* Flags */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 120;
    instr->arity = 5;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Ms */
    /* Store value x=1023 */
    instr->a[2].type = TAG_x;
    instr->a[2].val = 1023;
    instr->a[3] = v3; /* Unit */
    instr->a[4] = v4; /* Flags */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v2; /* Sz */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 141: /* bs_skip_utf16/4 */

    /*
     * Line emu/ops.tab(1291):
     *   bs_skip_utf16 Fail=f Ms=xy Unit=u Flags=u => bs_get_utf16 Fail Ms Unit Flags x
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Ms */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* Unit */
    /* Test type */
    if (((1 << instr->a[3].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v3 = instr->a[3]; /* Flags */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 140;
    instr->arity = 5;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Ms */
    instr->a[2] = v2; /* Unit */
    instr->a[3] = v3; /* Flags */
    /* Store value x=1023 */
    instr->a[4].type = TAG_x;
    instr->a[4].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 143: /* bs_skip_utf32/4 */

    /*
     * Line emu/ops.tab(1306):
     *   bs_skip_utf32 Fail=f Ms=xy Live=u Flags=u => bs_get_integer2 Fail Ms Live i=32 u=1 Flags x | i_bs_validate_unicode_retract Fail x Ms
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Ms */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* Live */
    /* Test type */
    if (((1 << instr->a[3].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v3 = instr->a[3]; /* Flags */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 370;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v1; /* Ms */
    /* Create instruction: bs_get_integer2/7 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 117;
      instr->arity = 7;
    }
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Ms */
    instr->a[2] = v2; /* Live */
    /* Store value i=32 */
    instr->a[3].type = TAG_i;
    instr->a[3].val = 32;
    /* Store value u=1 */
    instr->a[4].type = TAG_u;
    instr->a[4].val = 1;
    instr->a[5] = v3; /* Flags */
    /* Store value x=1023 */
    instr->a[6].type = TAG_x;
    instr->a[6].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 139: /* bs_skip_utf8/4 */

    /*
     * Line emu/ops.tab(1288):
     *   bs_skip_utf8 Fail=f Ms=xy u u => i_bs_get_utf8 Ms Fail x
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Ms */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[3].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 368;
    instr->arity = 3;
    instr->a[0] = v1; /* Ms */
    instr->a[1] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[2].type = TAG_x;
    instr->a[2].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 166: /* bs_start_match3/4 */

    /*
     * Line emu/ops.tab(1255):
     *   bs_start_match3 Fail Bin Live Ctx | bs_get_position Ctx2 Pos=x _Ignored | equal(Ctx, Ctx2) => i_bs_start_match3_gp Bin Live Fail Ctx Pos
     */

    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Bin */
    v2 = instr->a[2]; /* Live */
    v3 = instr->a[3]; /* Ctx */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 167) { /* bs_get_position/3 */
      goto fail36;
    }
    v4 = instr->a[0]; /* Ctx2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail36;
    }
    v5 = instr->a[1]; /* Pos */
    /* Call predicate equal() */
    if (!equal(st, v3, v4)) {
      goto fail36;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 365;
    instr->arity = 5;
    instr->a[0] = v1; /* Bin */
    instr->a[1] = v2; /* Live */
    instr->a[2] = v0; /* Fail */
    instr->a[3] = v3; /* Ctx */
    instr->a[4] = v5; /* Pos */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1265):
     *   bs_start_match3 Fail=j ica _Live _Dst => jump Fail
     */

  fail36:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 544) == 0) { /* j  */
      goto fail37;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* i c a  */
      goto fail37;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1266):
     *   bs_start_match3 Fail Bin Live Dst => i_bs_start_match3 Bin Live Fail Dst
     */

  fail37:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Bin */
    v2 = instr->a[2]; /* Live */
    v3 = instr->a[3]; /* Dst */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 366;
    instr->arity = 4;
    instr->a[0] = v1; /* Bin */
    instr->a[1] = v2; /* Live */
    instr->a[2] = v0; /* Fail */
    instr->a[3] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 170: /* bs_start_match4/4 */

    /*
     * Line emu/ops.tab(1243):
     *   bs_start_match4 a==am_no_fail Live=u Src=xy Ctx=d => bs_start_match3 p Src Live Ctx
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 4) == 0) { /* a  */
      goto fail39;
    }
    /* Test value */
    if (instr->a[0].val != am_no_fail) {
      goto fail39;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      goto fail39;
    }
    v0 = instr->a[1]; /* Live */
    /* Test type */
    if (((1 << instr->a[2].type) & 24) == 0) { /* x y  */
      goto fail39;
    }
    v1 = instr->a[2]; /* Src */
    /* Test type */
    if (((1 << instr->a[3].type) & 24) == 0) { /* d  */
      goto fail39;
    }
    v2 = instr->a[3]; /* Ctx */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 166;
    instr->arity = 4;
    /* Store value p=0 */
    instr->a[0].type = TAG_p;
    instr->a[0].val = 0;
    instr->a[1] = v1; /* Src */
    instr->a[2] = v0; /* Live */
    instr->a[3] = v2; /* Ctx */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1245):
     *   bs_start_match4 Fail=f Live=u Src=xy Ctx=d => bs_start_match3 Fail Src Live Ctx
     */

  fail39:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail40;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      goto fail40;
    }
    v1 = instr->a[1]; /* Live */
    /* Test type */
    if (((1 << instr->a[2].type) & 24) == 0) { /* x y  */
      goto fail40;
    }
    v2 = instr->a[2]; /* Src */
    /* Test type */
    if (((1 << instr->a[3].type) & 24) == 0) { /* d  */
      goto fail40;
    }
    v3 = instr->a[3]; /* Ctx */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 166;
    instr->arity = 4;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v2; /* Src */
    instr->a[2] = v1; /* Live */
    instr->a[3] = v3; /* Ctx */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1250):
     *   bs_start_match4 a==am_resume _Live Ctx Dst | equal(Ctx, Dst) => _
     */

  fail40:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 4) == 0) { /* a  */
      goto fail41;
    }
    /* Test value */
    if (instr->a[0].val != am_resume) {
      goto fail41;
    }
    v1 = instr->a[2]; /* Ctx */
    v2 = instr->a[3]; /* Dst */
    /* Call predicate equal() */
    if (!equal(st, v1, v2)) {
      goto fail41;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1251):
     *   bs_start_match4 a==am_resume _Live Ctx Dst => move Ctx Dst
     */

  fail41:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 4) == 0) { /* a  */
      return TE_FAIL;
    }
    /* Test value */
    if (instr->a[0].val != am_resume) {
      return TE_FAIL;
    }
    v1 = instr->a[2]; /* Ctx */
    v2 = instr->a[3]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 64;
    instr->arity = 2;
    instr->a[0] = v1; /* Ctx */
    instr->a[1] = v2; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 121: /* bs_test_tail2/3 */

    /*
     * Line emu/ops.tab(1219):
     *   bs_test_tail2 Fail=f _Ms=xy o => jump Fail
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail43;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail43;
    }
    /* Test type */
    if (((1 << instr->a[2].type) & 16384) == 0) { /* o  */
      goto fail43;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1220):
     *   bs_test_tail2 Fail=f Ms=xy _Bits=u==0 => bs_test_zero_tail2 Fail Ms
     */

  fail43:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail44;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail44;
    }
    v1 = instr->a[1]; /* Ms */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail44;
    }
    /* Test value */
    if (instr->a[2].val != 0) {
      goto fail44;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 361;
    instr->arity = 2;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Ms */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1221):
     *   bs_test_tail2 Fail=f Ms=xy Bits=u => bs_test_tail_imm2 Fail Ms Bits
     */

  fail44:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Ms */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* Bits */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 362;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Ms */
    instr->a[2] = v2; /* Bits */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 4: /* call/2 */

    /*
     * Line emu/ops.tab(1048):
     *   call _Ar Func => i_call Func
     */

    v1 = instr->a[1]; /* Func */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 323;
    instr->arity = 1;
    instr->a[0] = v1; /* Func */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 7: /* call_ext/2 */

    /*
     * Line emu/ops.tab(857):
     *   call_ext u==2 u$func:erlang:load_nif/2 => i_load_nif
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail47;
    }
    /* Test value */
    if (instr->a[0].val != 2) {
      goto fail47;
    }
    /* Is argument 2 the function am_erlang:am_load_nif/2? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail47;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail47;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_load_nif || import->arity != 2) {
        goto fail47;
      }
    }
    /* Rename instruction keeping the arguments */
    instr->op = 297;
    instr->arity = 0;
    return TE_OK;

    /*
     * Line emu/ops.tab(871):
     *   call_ext u==2 u$func:erlang:apply/2 => i_apply_fun
     */

  fail47:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail48;
    }
    /* Test value */
    if (instr->a[0].val != 2) {
      goto fail48;
    }
    /* Is argument 2 the function am_erlang:am_apply/2? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail48;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail48;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_apply || import->arity != 2) {
        goto fail48;
      }
    }
    /* Rename instruction keeping the arguments */
    instr->op = 301;
    instr->arity = 0;
    return TE_OK;

    /*
     * Line emu/ops.tab(879):
     *   call_ext u==3 u$func:erlang:apply/3 => i_apply
     */

  fail48:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail49;
    }
    /* Test value */
    if (instr->a[0].val != 3) {
      goto fail49;
    }
    /* Is argument 2 the function am_erlang:am_apply/3? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail49;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail49;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_apply || import->arity != 3) {
        goto fail49;
      }
    }
    /* Rename instruction keeping the arguments */
    instr->op = 298;
    instr->arity = 0;
    return TE_OK;

    /*
     * Line emu/ops.tab(887):
     *   call_ext u==0 u$func:erlang:yield/0 => i_yield
     */

  fail49:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail50;
    }
    /* Test value */
    if (instr->a[0].val != 0) {
      goto fail50;
    }
    /* Is argument 2 the function am_erlang:am_yield/0? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail50;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail50;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_yield || import->arity != 0) {
        goto fail50;
      }
    }
    /* Rename instruction keeping the arguments */
    instr->op = 202;
    instr->arity = 0;
    return TE_OK;

    /*
     * Line emu/ops.tab(895):
     *   call_ext u==0 u$func:erlang:hibernate/0 => i_hibernate
     */

  fail50:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail51;
    }
    /* Test value */
    if (instr->a[0].val != 0) {
      goto fail51;
    }
    /* Is argument 2 the function am_erlang:am_hibernate/0? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail51;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail51;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_hibernate || import->arity != 0) {
        goto fail51;
      }
    }
    /* Rename instruction keeping the arguments */
    instr->op = 306;
    instr->arity = 0;
    return TE_OK;

    /*
     * Line emu/ops.tab(900):
     *   call_ext u==0 u$func:os:perf_counter/0 => i_perf_counter
     */

  fail51:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail52;
    }
    /* Test value */
    if (instr->a[0].val != 0) {
      goto fail52;
    }
    /* Is argument 2 the function am_os:am_perf_counter/0? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail52;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail52;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_os || import->function != am_perf_counter || import->arity != 0) {
        goto fail52;
      }
    }
    /* Rename instruction keeping the arguments */
    instr->op = 307;
    instr->arity = 0;
    return TE_OK;

    /*
     * Line emu/ops.tab(912):
     *   call_ext u Bif=u$is_bif | is_heavy_bif(Bif) => i_call_ext Bif
     */

  fail52:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail53;
    }
    /* Is variable Bif a BIF? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail53;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail53;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail53; /* Not a BIF */
        }

      }
    }
    v0 = instr->a[1]; /* Bif */
    /* Call predicate is_heavy_bif() */
    if (!is_heavy_bif(st, v0)) {
      goto fail53;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 326;
    instr->arity = 1;
    instr->a[0] = v0; /* Bif */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(922):
     *   call_ext u Bif=u$is_bif => call_light_bif Bif
     */

  fail53:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail54;
    }
    /* Is variable Bif a BIF? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail54;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail54;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail54; /* Not a BIF */
        }

      }
    }
    v0 = instr->a[1]; /* Bif */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 294;
    instr->arity = 2;
    instr->a[0] = v0; /* Bif */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(940):
     *   call_ext _Ar Func => i_call_ext Func
     */

  fail54:
    instr = first;
    v1 = instr->a[1]; /* Func */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 326;
    instr->arity = 1;
    instr->a[0] = v1; /* Func */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 8: /* call_ext_last/3 */

    /*
     * Line emu/ops.tab(859):
     *   call_ext_last u==2 u$func:erlang:load_nif/2 D => i_load_nif | deallocate_return D
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail56;
    }
    /* Test value */
    if (instr->a[0].val != 2) {
      goto fail56;
    }
    /* Is argument 2 the function am_erlang:am_load_nif/2? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail56;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail56;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_load_nif || import->arity != 2) {
        goto fail56;
      }
    }
    v0 = instr->a[2]; /* D */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 280;
    instr->arity = 1;
    instr->a[0] = v0; /* D */
    /* Create instruction: i_load_nif/0 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 297;
      instr->arity = 0;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(872):
     *   call_ext_last u==2 u$func:erlang:apply/2 D => i_apply_fun_last D
     */

  fail56:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail57;
    }
    /* Test value */
    if (instr->a[0].val != 2) {
      goto fail57;
    }
    /* Is argument 2 the function am_erlang:am_apply/2? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail57;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail57;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_apply || import->arity != 2) {
        goto fail57;
      }
    }
    v0 = instr->a[2]; /* D */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 302;
    instr->arity = 1;
    instr->a[0] = v0; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(880):
     *   call_ext_last u==3 u$func:erlang:apply/3 D => i_apply_last D
     */

  fail57:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail58;
    }
    /* Test value */
    if (instr->a[0].val != 3) {
      goto fail58;
    }
    /* Is argument 2 the function am_erlang:am_apply/3? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail58;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail58;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_apply || import->arity != 3) {
        goto fail58;
      }
    }
    v0 = instr->a[2]; /* D */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 299;
    instr->arity = 1;
    instr->a[0] = v0; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(888):
     *   call_ext_last u==0 u$func:erlang:yield/0 D => i_yield | deallocate_return D
     */

  fail58:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail59;
    }
    /* Test value */
    if (instr->a[0].val != 0) {
      goto fail59;
    }
    /* Is argument 2 the function am_erlang:am_yield/0? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail59;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail59;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_yield || import->arity != 0) {
        goto fail59;
      }
    }
    v0 = instr->a[2]; /* D */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 280;
    instr->arity = 1;
    instr->a[0] = v0; /* D */
    /* Create instruction: i_yield/0 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 202;
      instr->arity = 0;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(896):
     *   call_ext_last u==0 u$func:erlang:hibernate/0 D => i_hibernate | deallocate_return D
     */

  fail59:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail60;
    }
    /* Test value */
    if (instr->a[0].val != 0) {
      goto fail60;
    }
    /* Is argument 2 the function am_erlang:am_hibernate/0? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail60;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail60;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_hibernate || import->arity != 0) {
        goto fail60;
      }
    }
    v0 = instr->a[2]; /* D */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 280;
    instr->arity = 1;
    instr->a[0] = v0; /* D */
    /* Create instruction: i_hibernate/0 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 306;
      instr->arity = 0;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(902):
     *   call_ext_last u==0 u$func:os:perf_counter/0 D => i_perf_counter | deallocate_return D
     */

  fail60:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail61;
    }
    /* Test value */
    if (instr->a[0].val != 0) {
      goto fail61;
    }
    /* Is argument 2 the function am_os:am_perf_counter/0? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail61;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail61;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_os || import->function != am_perf_counter || import->arity != 0) {
        goto fail61;
      }
    }
    v0 = instr->a[2]; /* D */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 280;
    instr->arity = 1;
    instr->a[0] = v0; /* D */
    /* Create instruction: i_perf_counter/0 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 307;
      instr->arity = 0;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(914):
     *   call_ext_last u Bif=u$is_bif D | is_heavy_bif(Bif) => i_call_ext Bif | deallocate_return D
     */

  fail61:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail62;
    }
    /* Is variable Bif a BIF? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail62;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail62;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail62; /* Not a BIF */
        }

      }
    }
    v0 = instr->a[1]; /* Bif */
    v1 = instr->a[2]; /* D */
    /* Call predicate is_heavy_bif() */
    if (!is_heavy_bif(st, v0)) {
      goto fail62;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 280;
    instr->arity = 1;
    instr->a[0] = v1; /* D */
    /* Create instruction: i_call_ext/1 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 326;
      instr->arity = 1;
    }
    instr->a[0] = v0; /* Bif */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(923):
     *   call_ext_last u Bif=u$is_bif D => call_light_bif_last Bif D
     */

  fail62:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail63;
    }
    /* Is variable Bif a BIF? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail63;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail63;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail63; /* Not a BIF */
        }

      }
    }
    v0 = instr->a[1]; /* Bif */
    v1 = instr->a[2]; /* D */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 296;
    instr->arity = 2;
    instr->a[0] = v0; /* Bif */
    instr->a[1] = v1; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(941):
     *   call_ext_last _Ar Func D => i_call_ext_last Func D
     */

  fail63:
    instr = first;
    v1 = instr->a[1]; /* Func */
    v2 = instr->a[2]; /* D */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 327;
    instr->arity = 2;
    instr->a[0] = v1; /* Func */
    instr->a[1] = v2; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 78: /* call_ext_only/2 */

    /*
     * Line emu/ops.tab(861):
     *   call_ext_only u==2 u$func:erlang:load_nif/2 => i_load_nif | return
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail65;
    }
    /* Test value */
    if (instr->a[0].val != 2) {
      goto fail65;
    }
    /* Is argument 2 the function am_erlang:am_load_nif/2? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail65;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail65;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_load_nif || import->arity != 2) {
        goto fail65;
      }
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 19;
    instr->arity = 0;
    /* Create instruction: i_load_nif/0 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 297;
      instr->arity = 0;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(873):
     *   call_ext_only u==2 u$func:erlang:apply/2 => i_apply_fun_only
     */

  fail65:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail66;
    }
    /* Test value */
    if (instr->a[0].val != 2) {
      goto fail66;
    }
    /* Is argument 2 the function am_erlang:am_apply/2? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail66;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail66;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_apply || import->arity != 2) {
        goto fail66;
      }
    }
    /* Rename instruction keeping the arguments */
    instr->op = 303;
    instr->arity = 0;
    return TE_OK;

    /*
     * Line emu/ops.tab(881):
     *   call_ext_only u==3 u$func:erlang:apply/3 => i_apply_only
     */

  fail66:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail67;
    }
    /* Test value */
    if (instr->a[0].val != 3) {
      goto fail67;
    }
    /* Is argument 2 the function am_erlang:am_apply/3? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail67;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail67;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_apply || import->arity != 3) {
        goto fail67;
      }
    }
    /* Rename instruction keeping the arguments */
    instr->op = 300;
    instr->arity = 0;
    return TE_OK;

    /*
     * Line emu/ops.tab(889):
     *   call_ext_only u==0 u$func:erlang:yield/0 => i_yield | return
     */

  fail67:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail68;
    }
    /* Test value */
    if (instr->a[0].val != 0) {
      goto fail68;
    }
    /* Is argument 2 the function am_erlang:am_yield/0? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail68;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail68;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_yield || import->arity != 0) {
        goto fail68;
      }
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 19;
    instr->arity = 0;
    /* Create instruction: i_yield/0 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 202;
      instr->arity = 0;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(897):
     *   call_ext_only u==0 u$func:erlang:hibernate/0 => i_hibernate | return
     */

  fail68:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail69;
    }
    /* Test value */
    if (instr->a[0].val != 0) {
      goto fail69;
    }
    /* Is argument 2 the function am_erlang:am_hibernate/0? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail69;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail69;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_erlang || import->function != am_hibernate || import->arity != 0) {
        goto fail69;
      }
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 19;
    instr->arity = 0;
    /* Create instruction: i_hibernate/0 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 306;
      instr->arity = 0;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(904):
     *   call_ext_only u==0 u$func:os:perf_counter/0 => i_perf_counter | return
     */

  fail69:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail70;
    }
    /* Test value */
    if (instr->a[0].val != 0) {
      goto fail70;
    }
    /* Is argument 2 the function am_os:am_perf_counter/0? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail70;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      BeamFile_ImportEntry* import;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail70;
      }
      import = &st->beam.imports.entries[i];
      if (import->module != am_os || import->function != am_perf_counter || import->arity != 0) {
        goto fail70;
      }
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 19;
    instr->arity = 0;
    /* Create instruction: i_perf_counter/0 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 307;
      instr->arity = 0;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(916):
     *   call_ext_only Ar=u Bif=u$is_bif | is_heavy_bif(Bif) => allocate u Ar | i_call_ext Bif | deallocate_return u
     */

  fail70:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail71;
    }
    v0 = instr->a[0]; /* Ar */
    /* Is variable Bif a BIF? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail71;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail71;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail71; /* Not a BIF */
        }

      }
    }
    v1 = instr->a[1]; /* Bif */
    /* Call predicate is_heavy_bif() */
    if (!is_heavy_bif(st, v1)) {
      goto fail71;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 280;
    instr->arity = 1;
    /* Store value u=0 */
    instr->a[0].type = TAG_u;
    instr->a[0].val = 0;
    /* Create instruction: i_call_ext/1 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 326;
      instr->arity = 1;
    }
    instr->a[0] = v1; /* Bif */
    /* Create instruction: allocate/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 12;
      instr->arity = 2;
    }
    /* Store value u=0 */
    instr->a[0].type = TAG_u;
    instr->a[0].val = 0;
    instr->a[1] = v0; /* Ar */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(924):
     *   call_ext_only _Ar=u Bif=u$is_bif => call_light_bif_only Bif
     */

  fail71:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail72;
    }
    /* Is variable Bif a BIF? */
    TR_REQUIRE(instr->a[1].type == TAG_u);
    if (instr->a[1].type != TAG_u) {
      goto fail72;
    } else {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail72;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail72; /* Not a BIF */
        }

      }
    }
    v1 = instr->a[1]; /* Bif */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 295;
    instr->arity = 2;
    instr->a[0] = v1; /* Bif */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(942):
     *   call_ext_only _Ar Func => i_call_ext_only Func
     */

  fail72:
    instr = first;
    v1 = instr->a[1]; /* Func */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 328;
    instr->arity = 1;
    instr->a[0] = v1; /* Func */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 75: /* call_fun/1 */

    /*
     * Line emu/ops.tab(1066):
     *   call_fun Arity | deallocate D | return => i_call_fun_last Arity D
     */

    v0 = instr->a[0]; /* Arity */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 18) { /* deallocate/1 */
      goto fail74;
    }
    v1 = instr->a[0]; /* D */
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 19) { /* return/0 */
      goto fail74;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 333;
    instr->arity = 2;
    instr->a[0] = v0; /* Arity */
    instr->a[1] = v1; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1067):
     *   call_fun Arity => i_call_fun Arity
     */

  fail74:
    instr = first;
    v0 = instr->a[0]; /* Arity */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 332;
    instr->arity = 1;
    instr->a[0] = v0; /* Arity */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 178: /* call_fun2/3 */

    /*
     * Line emu/ops.tab(1072):
     *   call_fun2 Tag Arity Func => call_fun2(Tag, Arity, Func)
     */

    v0 = instr->a[0]; /* Tag */
    v1 = instr->a[1]; /* Arity */
    v2 = instr->a[2]; /* Func */
    /* Call generator call_fun2() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = call_fun2(st, v0, v1, v2);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        return TE_FAIL;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 5: /* call_last/3 */

    /*
     * Line emu/ops.tab(1049):
     *   call_last _Ar Func D => i_call_last Func D
     */

    v1 = instr->a[1]; /* Func */
    v2 = instr->a[2]; /* D */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 324;
    instr->arity = 2;
    instr->a[0] = v1; /* Func */
    instr->a[1] = v2; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 294: /* call_light_bif/1 */

    /*
     * Line emu/ops.tab(961):
     *   call_light_bif Bif=u$is_bif => call_light_bif Bif Bif
     */

    /* Is variable Bif a BIF? */
    TR_REQUIRE(instr->a[0].type == TAG_u);
    if (instr->a[0].type != TAG_u) {
      return TE_FAIL;
    } else {
      Uint i; TR_REQUIRE(instr->a[0].type == TAG_u && instr->a[0].val >= 0); i = (Uint)instr->a[0].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        return TE_FAIL;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          return TE_FAIL; /* Not a BIF */
        }

      }
    }
    v0 = instr->a[0]; /* Bif */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 304;
    instr->arity = 2;
    instr->a[0] = v0; /* Bif */
    instr->a[1] = v0; /* Bif */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 296: /* call_light_bif_last/2 */

    /*
     * Line emu/ops.tab(964):
     *   call_light_bif_last Bif=u$is_bif D => call_light_bif Bif Bif | deallocate_return D
     */

    /* Is variable Bif a BIF? */
    TR_REQUIRE(instr->a[0].type == TAG_u);
    if (instr->a[0].type != TAG_u) {
      return TE_FAIL;
    } else {
      Uint i; TR_REQUIRE(instr->a[0].type == TAG_u && instr->a[0].val >= 0); i = (Uint)instr->a[0].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        return TE_FAIL;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          return TE_FAIL; /* Not a BIF */
        }

      }
    }
    v0 = instr->a[0]; /* Bif */
    v1 = instr->a[1]; /* D */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 280;
    instr->arity = 1;
    instr->a[0] = v1; /* D */
    /* Create instruction: call_light_bif/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 304;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* Bif */
    instr->a[1] = v0; /* Bif */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 295: /* call_light_bif_only/1 */

    /*
     * Line emu/ops.tab(967):
     *   call_light_bif_only Bif=u$is_bif => call_light_bif_only Bif Bif | deallocate_return u
     */

    /* Is variable Bif a BIF? */
    TR_REQUIRE(instr->a[0].type == TAG_u);
    if (instr->a[0].type != TAG_u) {
      return TE_FAIL;
    } else {
      Uint i; TR_REQUIRE(instr->a[0].type == TAG_u && instr->a[0].val >= 0); i = (Uint)instr->a[0].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        return TE_FAIL;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          return TE_FAIL; /* Not a BIF */
        }

      }
    }
    v0 = instr->a[0]; /* Bif */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 280;
    instr->arity = 1;
    /* Store value u=0 */
    instr->a[0].type = TAG_u;
    instr->a[0].val = 0;
    /* Create instruction: call_light_bif_only/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 305;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* Bif */
    instr->a[1] = v0; /* Bif */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 6: /* call_only/2 */

    /*
     * Line emu/ops.tab(1050):
     *   call_only _Ar Func => i_call_only Func
     */

    v1 = instr->a[1]; /* Func */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 325;
    instr->arity = 1;
    instr->a[0] = v1; /* Func */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 74: /* case_end/1 */

    /*
     * Line emu/ops.tab(272):
     *   case_end NotInX=cy => move NotInX x | case_end x
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8470) == 0) { /* c y  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* NotInX */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 74;
    instr->arity = 1;
    /* Store value x=1023 */
    instr->a[0].type = TAG_x;
    instr->a[0].val = 1023;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* NotInX */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 415: /* create_local_native_record/4 */

    /*
     * Line emu/ops.tab(1658):
     *   create_local_native_record Def=q Dst Live Size New=* | map_key_sort(Size, New) => i_create_local_native_record Def Dst Live Size New
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8192) == 0) { /* q  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Def */
    v1 = instr->a[1]; /* Dst */
    v2 = instr->a[2]; /* Live */
    v3 = instr->a[3]; /* Size */
    /* Store dynamic arguments (New) */
    num_rest_args = instr->arity - 4;
    rest_args = &instr->a[4];
    /* Call predicate map_key_sort() */
    if (!map_key_sort(st, v3, rest_args)) {
      return TE_FAIL;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* Create instruction: i_create_local_native_record/4 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 416;
      instr->arity = 4;
    }
    instr->a[0] = v0; /* Def */
    instr->a[1] = v1; /* Dst */
    instr->a[2] = v2; /* Live */
    instr->a[3] = v3; /* Size */
    /* Store dynamic arguments (New) */
    TR_REQUIRE(instr->a == instr->def_args);
    instr->arity = instr->arity + num_rest_args;
    instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));
    if (!instr->a) return TE_NO_MEMORY;
    memcpy(instr->a, instr->def_args, 4 * sizeof(BeamOpArg));
    memcpy(instr->a+4, rest_args, num_rest_args*sizeof(BeamOpArg));
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 18: /* deallocate/1 */

    /*
     * Skip 6 rules unless the second instruction is return/0.
     */

    /*
     * Note that the caller of transform_engine() guarantees that
     * there is always a second instruction available.
     */
    TR_REQUIRE(instr);
    if (instr->next->op != 19) {
        /* The second instruction is wrong. Skip ahead. */
        goto fail90;
    }

    /*
     * Line emu/ops.tab(642):
     *   deallocate u==0 | return => deallocate_return0
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail85;
    }
    /* Test value */
    if (instr->a[0].val != 0) {
      goto fail85;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 19) { /* return/0 */
      goto fail85;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 275;
    instr->arity = 0;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(643):
     *   deallocate u==1 | return => deallocate_return1
     */

  fail85:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail86;
    }
    /* Test value */
    if (instr->a[0].val != 1) {
      goto fail86;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 19) { /* return/0 */
      goto fail86;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 276;
    instr->arity = 0;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(644):
     *   deallocate u==2 | return => deallocate_return2
     */

  fail86:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail87;
    }
    /* Test value */
    if (instr->a[0].val != 2) {
      goto fail87;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 19) { /* return/0 */
      goto fail87;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 277;
    instr->arity = 0;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(645):
     *   deallocate u==3 | return => deallocate_return3
     */

  fail87:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail88;
    }
    /* Test value */
    if (instr->a[0].val != 3) {
      goto fail88;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 19) { /* return/0 */
      goto fail88;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 278;
    instr->arity = 0;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(646):
     *   deallocate u==4 | return => deallocate_return4
     */

  fail88:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail89;
    }
    /* Test value */
    if (instr->a[0].val != 4) {
      goto fail89;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 19) { /* return/0 */
      goto fail89;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 279;
    instr->arity = 0;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(648):
     *   deallocate D | return => deallocate_return D
     */

  fail89:
    instr = first;
    v0 = instr->a[0]; /* D */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 19) { /* return/0 */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 280;
    instr->arity = 1;
    instr->a[0] = v0; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;
  fail90:
    instr = first;
/* Fail transformation */
return TE_FAIL;


    case 184: /* debug_line/4 */

    /*
     * Line emu/ops.tab(105):
     *   debug_line a==am_entry u u u => _
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 4) == 0) { /* a  */
      goto fail92;
    }
    /* Test value */
    if (instr->a[0].val != am_entry) {
      goto fail92;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      goto fail92;
    }
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail92;
    }
    /* Test type */
    if (((1 << instr->a[3].type) & 1) == 0) { /* u  */
      goto fail92;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(107):
     *   debug_line _Kind _Loc _Index _Live => _
     */

  fail92:
    instr = first;
    /* This rule always succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 231: /* delete_me/0 */

    /*
     * Line emu/ops.tab(294):
     *   delete_me => _
     */

    /* This rule always succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 183: /* executable_line/2 */

    /*
     * Line emu/ops.tab(103):
     *   executable_line _Id _Line => _
     */

    /* This rule always succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 98: /* fadd/4 */

    /*
     * Line emu/ops.tab(1328):
     *   fadd p FR1 FR2 FR3 => i_fadd FR1 FR2 FR3
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      return TE_FAIL;
    }
    v0 = instr->a[1]; /* FR1 */
    v1 = instr->a[2]; /* FR2 */
    v2 = instr->a[3]; /* FR3 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 374;
    instr->arity = 3;
    instr->a[0] = v0; /* FR1 */
    instr->a[1] = v1; /* FR2 */
    instr->a[2] = v2; /* FR3 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 97: /* fconv/2 */

    /*
     * Line emu/ops.tab(1334):
     *   fconv Arg=iqan Dst=l => move Arg x | fconv x Dst
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8454) == 0) { /* i q a n  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Arg */
    /* Test type */
    if (((1 << instr->a[1].type) & 4096) == 0) { /* l  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 97;
    instr->arity = 2;
    /* Store value x=1023 */
    instr->a[0].type = TAG_x;
    instr->a[0].val = 1023;
    instr->a[1] = v1; /* Dst */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* Arg */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 101: /* fdiv/4 */

    /*
     * Line emu/ops.tab(1331):
     *   fdiv p FR1 FR2 FR3 => i_fdiv FR1 FR2 FR3
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      return TE_FAIL;
    }
    v0 = instr->a[1]; /* FR1 */
    v1 = instr->a[2]; /* FR2 */
    v2 = instr->a[3]; /* FR3 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 377;
    instr->arity = 3;
    instr->a[0] = v0; /* FR1 */
    instr->a[1] = v1; /* FR2 */
    instr->a[2] = v2; /* FR3 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 96: /* fmove/2 */

    /*
     * Line emu/ops.tab(1336):
     *   fmove Arg=l Dst=d => fstore Arg Dst
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 4096) == 0) { /* l  */
      goto fail99;
    }
    v0 = instr->a[0]; /* Arg */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* d  */
      goto fail99;
    }
    v1 = instr->a[1]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 372;
    instr->arity = 2;
    instr->a[0] = v0; /* Arg */
    instr->a[1] = v1; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1337):
     *   fmove Arg=dq Dst=l => fload Arg Dst
     */

  fail99:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8216) == 0) { /* d q  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Arg */
    /* Test type */
    if (((1 << instr->a[1].type) & 4096) == 0) { /* l  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 373;
    instr->arity = 2;
    instr->a[0] = v0; /* Arg */
    instr->a[1] = v1; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 100: /* fmul/4 */

    /*
     * Line emu/ops.tab(1330):
     *   fmul p FR1 FR2 FR3 => i_fmul FR1 FR2 FR3
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      return TE_FAIL;
    }
    v0 = instr->a[1]; /* FR1 */
    v1 = instr->a[2]; /* FR2 */
    v2 = instr->a[3]; /* FR3 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 376;
    instr->arity = 3;
    instr->a[0] = v0; /* FR1 */
    instr->a[1] = v1; /* FR2 */
    instr->a[2] = v2; /* FR3 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 102: /* fnegate/3 */

    /*
     * Line emu/ops.tab(1332):
     *   fnegate p FR1 FR2 => i_fnegate FR1 FR2
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      return TE_FAIL;
    }
    v0 = instr->a[1]; /* FR1 */
    v1 = instr->a[2]; /* FR2 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 378;
    instr->arity = 2;
    instr->a[0] = v0; /* FR1 */
    instr->a[1] = v1; /* FR2 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 99: /* fsub/4 */

    /*
     * Line emu/ops.tab(1329):
     *   fsub p FR1 FR2 FR3 => i_fsub FR1 FR2 FR3
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      return TE_FAIL;
    }
    v0 = instr->a[1]; /* FR1 */
    v1 = instr->a[2]; /* FR2 */
    v2 = instr->a[3]; /* FR3 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 375;
    instr->arity = 3;
    instr->a[0] = v0; /* FR1 */
    instr->a[1] = v1; /* FR2 */
    instr->a[2] = v2; /* FR3 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 2: /* func_info/3 */

    /*
     * Line emu/ops.tab(37):
     *   func_info a a u | never() => _
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 4) == 0) { /* a  */
      goto fail104;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 4) == 0) { /* a  */
      goto fail104;
    }
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail104;
    }
    /* Call predicate never() */
    if (!never(st)) {
      goto fail104;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1093):
     *   func_info M F A => i_func_info u M F A
     */

  fail104:
    instr = first;
    v0 = instr->a[0]; /* M */
    v1 = instr->a[1]; /* F */
    v2 = instr->a[2]; /* A */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 194;
    instr->arity = 4;
    /* Store value u=0 */
    instr->a[0].type = TAG_u;
    instr->a[0].val = 0;
    instr->a[1] = v0; /* M */
    instr->a[2] = v1; /* F */
    instr->a[3] = v2; /* A */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 124: /* gc_bif1/5 */

    /*
     * Line emu/ops.tab(1432):
     *   gc_bif1 Fail Live u$bif:erlang:splus/1 Src Dst => gen_plus Fail Live Src i Dst
     */

    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Live */
    /* Is argument 3 BIF_splus_1? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail106;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail106;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail106; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_splus_1]) {
          goto fail106; /* Not BIF_splus_1 */
        }

      }
    }
    v2 = instr->a[3]; /* Src */
    v3 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 389;
    instr->arity = 5;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Live */
    instr->a[2] = v2; /* Src */
    /* Store value i=0 */
    instr->a[3].type = TAG_i;
    instr->a[3].val = 0;
    instr->a[4] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1437):
     *   gc_bif1 Fail _Live u$bif:erlang:sminus/1 Src Dst => i_unary_minus Src Fail Dst
     */

  fail106:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Is argument 3 BIF_sminus_1? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail107;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail107;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail107; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_sminus_1]) {
          goto fail107; /* Not BIF_sminus_1 */
        }

      }
    }
    v2 = instr->a[3]; /* Src */
    v3 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 393;
    instr->arity = 3;
    instr->a[0] = v2; /* Src */
    instr->a[1] = v0; /* Fail */
    instr->a[2] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1494):
     *   gc_bif1 Fail _Live u$bif:erlang:bnot/1 Src Dst=d => i_int_bnot Fail Src Dst
     */

  fail107:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Is argument 3 BIF_bnot_1? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail108;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail108;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail108; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_bnot_1]) {
          goto fail108; /* Not BIF_bnot_1 */
        }

      }
    }
    v2 = instr->a[3]; /* Src */
    /* Test type */
    if (((1 << instr->a[4].type) & 24) == 0) { /* d  */
      goto fail108;
    }
    v3 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 404;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v2; /* Src */
    instr->a[2] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1541):
     *   gc_bif1 Fail=j Live u$bif:erlang:length/1 Src Dst => i_length_setup Live Src | i_length Fail Live Dst
     */

  fail108:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 544) == 0) { /* j  */
      goto fail109;
    }
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Live */
    /* Is argument 3 BIF_length_1? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail109;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail109;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail109; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_length_1]) {
          goto fail109; /* Not BIF_length_1 */
        }

      }
    }
    v2 = instr->a[3]; /* Src */
    v3 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 406;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Live */
    instr->a[2] = v3; /* Dst */
    /* Create instruction: i_length_setup/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 405;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Live */
    instr->a[1] = v2; /* Src */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1551):
     *   gc_bif1 p _Live Bif Src Dst => i_bif1_body Src Bif Dst
     */

  fail109:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      goto fail110;
    }
    v1 = instr->a[2]; /* Bif */
    v2 = instr->a[3]; /* Src */
    v3 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 315;
    instr->arity = 3;
    instr->a[0] = v2; /* Src */
    instr->a[1] = v1; /* Bif */
    instr->a[2] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1552):
     *   gc_bif1 Fail=f _Live Bif Src Dst => i_bif1 Src Fail Bif Dst
     */

  fail110:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    v2 = instr->a[2]; /* Bif */
    v3 = instr->a[3]; /* Src */
    v4 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 314;
    instr->arity = 4;
    instr->a[0] = v3; /* Src */
    instr->a[1] = v0; /* Fail */
    instr->a[2] = v2; /* Bif */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 125: /* gc_bif2/6 */

    /*
     * Line emu/ops.tab(1434):
     *   gc_bif2 Fail Live u$bif:erlang:splus/2 S1 S2 Dst => gen_plus Fail Live S1 S2 Dst
     */

    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Live */
    /* Is argument 3 BIF_splus_2? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail112;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail112;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail112; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_splus_2]) {
          goto fail112; /* Not BIF_splus_2 */
        }

      }
    }
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 389;
    instr->arity = 5;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Live */
    instr->a[2] = v2; /* S1 */
    instr->a[3] = v3; /* S2 */
    instr->a[4] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1439):
     *   gc_bif2 Fail Live u$bif:erlang:sminus/2 S1 S2 Dst => gen_minus Fail Live S1 S2 Dst
     */

  fail112:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Live */
    /* Is argument 3 BIF_sminus_2? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail113;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail113;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail113; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_sminus_2]) {
          goto fail113; /* Not BIF_sminus_2 */
        }

      }
    }
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 390;
    instr->arity = 5;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Live */
    instr->a[2] = v2; /* S1 */
    instr->a[3] = v3; /* S2 */
    instr->a[4] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1469):
     *   gc_bif2 Fail _Live u$bif:erlang:stimes/2 S1 S2 Dst => i_times Fail S1 S2 Dst
     */

  fail113:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Is argument 3 BIF_stimes_2? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail114;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail114;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail114; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_stimes_2]) {
          goto fail114; /* Not BIF_stimes_2 */
        }

      }
    }
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 395;
    instr->arity = 4;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v2; /* S1 */
    instr->a[2] = v3; /* S2 */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1472):
     *   gc_bif2 Fail _Live u$bif:erlang:div/2 S1 S2 Dst => i_m_div Fail S1 S2 Dst
     */

  fail114:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Is argument 3 BIF_div_2? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail115;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail115;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail115; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_div_2]) {
          goto fail115; /* Not BIF_div_2 */
        }

      }
    }
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 396;
    instr->arity = 4;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v2; /* S1 */
    instr->a[2] = v3; /* S2 */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1474):
     *   gc_bif2 Fail _Live u$bif:erlang:intdiv/2 S1 S2 Dst => i_int_div Fail S1 S2 Dst
     */

  fail115:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Is argument 3 BIF_intdiv_2? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail116;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail116;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail116; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_intdiv_2]) {
          goto fail116; /* Not BIF_intdiv_2 */
        }

      }
    }
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 397;
    instr->arity = 4;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v2; /* S1 */
    instr->a[2] = v3; /* S2 */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1477):
     *   gc_bif2 Fail _Live u$bif:erlang:rem/2 S1 S2 Dst => i_rem S1 S2 Fail Dst
     */

  fail116:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Is argument 3 BIF_rem_2? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail117;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail117;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail117; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_rem_2]) {
          goto fail117; /* Not BIF_rem_2 */
        }

      }
    }
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 398;
    instr->arity = 4;
    instr->a[0] = v2; /* S1 */
    instr->a[1] = v3; /* S2 */
    instr->a[2] = v0; /* Fail */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1480):
     *   gc_bif2 Fail _Live u$bif:erlang:bsl/2 S1 S2 Dst => i_bsl S1 S2 Fail Dst
     */

  fail117:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Is argument 3 BIF_bsl_2? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail118;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail118;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail118; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_bsl_2]) {
          goto fail118; /* Not BIF_bsl_2 */
        }

      }
    }
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 399;
    instr->arity = 4;
    instr->a[0] = v2; /* S1 */
    instr->a[1] = v3; /* S2 */
    instr->a[2] = v0; /* Fail */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1482):
     *   gc_bif2 Fail _Live u$bif:erlang:bsr/2 S1 S2 Dst => i_bsr S1 S2 Fail Dst
     */

  fail118:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Is argument 3 BIF_bsr_2? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail119;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail119;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail119; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_bsr_2]) {
          goto fail119; /* Not BIF_bsr_2 */
        }

      }
    }
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 400;
    instr->arity = 4;
    instr->a[0] = v2; /* S1 */
    instr->a[1] = v3; /* S2 */
    instr->a[2] = v0; /* Fail */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1485):
     *   gc_bif2 Fail _Live u$bif:erlang:band/2 S1 S2 Dst => i_band S1 S2 Fail Dst
     */

  fail119:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Is argument 3 BIF_band_2? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail120;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail120;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail120; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_band_2]) {
          goto fail120; /* Not BIF_band_2 */
        }

      }
    }
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 401;
    instr->arity = 4;
    instr->a[0] = v2; /* S1 */
    instr->a[1] = v3; /* S2 */
    instr->a[2] = v0; /* Fail */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1488):
     *   gc_bif2 Fail _Live u$bif:erlang:bor/2 S1 S2 Dst => i_bor Fail S1 S2 Dst
     */

  fail120:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Is argument 3 BIF_bor_2? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail121;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail121;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail121; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_bor_2]) {
          goto fail121; /* Not BIF_bor_2 */
        }

      }
    }
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 402;
    instr->arity = 4;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v2; /* S1 */
    instr->a[2] = v3; /* S2 */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1491):
     *   gc_bif2 Fail _Live u$bif:erlang:bxor/2 S1 S2 Dst => i_bxor Fail S1 S2 Dst
     */

  fail121:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Is argument 3 BIF_bxor_2? */
    TR_REQUIRE(instr->a[2].type == TAG_u);
    if (instr->a[2].type != TAG_u) {
      goto fail122;
    } else {
      Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;
      TR_REQUIRE(i < st->beam.imports.count);
      if (i >= st->beam.imports.count) {
        goto fail122;
      } else {
        const BifEntry *entry = st->bif_imports[i];

        if (!entry) {
          goto fail122; /* Not a BIF */
        }
        if (entry != &bif_table[BIF_bxor_2]) {
          goto fail122; /* Not BIF_bxor_2 */
        }

      }
    }
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 403;
    instr->arity = 4;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v2; /* S1 */
    instr->a[2] = v3; /* S2 */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1554):
     *   gc_bif2 p _Live Bif S1 S2 Dst => i_bif2_body S2 S1 Bif Dst
     */

  fail122:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      goto fail123;
    }
    v1 = instr->a[2]; /* Bif */
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 317;
    instr->arity = 4;
    instr->a[0] = v3; /* S2 */
    instr->a[1] = v2; /* S1 */
    instr->a[2] = v1; /* Bif */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1555):
     *   gc_bif2 Fail=f _Live Bif S1 S2 Dst => i_bif2 S2 S1 Fail Bif Dst
     */

  fail123:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    v2 = instr->a[2]; /* Bif */
    v3 = instr->a[3]; /* S1 */
    v4 = instr->a[4]; /* S2 */
    v5 = instr->a[5]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 316;
    instr->arity = 5;
    instr->a[0] = v4; /* S2 */
    instr->a[1] = v3; /* S1 */
    instr->a[2] = v0; /* Fail */
    instr->a[3] = v2; /* Bif */
    instr->a[4] = v5; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 152: /* gc_bif3/7 */

    /*
     * Line emu/ops.tab(1557):
     *   gc_bif3 p _Live Bif S1 S2 S3 Dst => i_bif3_body S3 S2 S1 Bif Dst
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      goto fail125;
    }
    v1 = instr->a[2]; /* Bif */
    v2 = instr->a[3]; /* S1 */
    v3 = instr->a[4]; /* S2 */
    v4 = instr->a[5]; /* S3 */
    v5 = instr->a[6]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 319;
    instr->arity = 5;
    instr->a[0] = v4; /* S3 */
    instr->a[1] = v3; /* S2 */
    instr->a[2] = v2; /* S1 */
    instr->a[3] = v1; /* Bif */
    instr->a[4] = v5; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1558):
     *   gc_bif3 Fail=f _Live Bif S1 S2 S3 Dst => i_bif3 S3 S2 S1 Fail Bif Dst
     */

  fail125:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    v2 = instr->a[2]; /* Bif */
    v3 = instr->a[3]; /* S1 */
    v4 = instr->a[4]; /* S2 */
    v5 = instr->a[5]; /* S3 */
    v6 = instr->a[6]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 318;
    instr->arity = 6;
    instr->a[0] = v5; /* S3 */
    instr->a[1] = v4; /* S2 */
    instr->a[2] = v3; /* S1 */
    instr->a[3] = v0; /* Fail */
    instr->a[4] = v2; /* Bif */
    instr->a[5] = v6; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 390: /* gen_minus/5 */

    /*
     * Line emu/ops.tab(1452):
     *   gen_minus p _Live Reg=d Int=i Dst | negation_is_small(Int) => increment_from_minus(Reg, Int, Dst)
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      goto fail127;
    }
    /* Test type */
    if (((1 << instr->a[2].type) & 24) == 0) { /* d  */
      goto fail127;
    }
    v1 = instr->a[2]; /* Reg */
    /* Test type */
    if (((1 << instr->a[3].type) & 2) == 0) { /* i  */
      goto fail127;
    }
    v2 = instr->a[3]; /* Int */
    v3 = instr->a[4]; /* Dst */
    /* Call predicate negation_is_small() */
    if (!negation_is_small(st, v2)) {
      goto fail127;
    }
    /* Call generator increment_from_minus() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = increment_from_minus(st, v1, v2, v3);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail127;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1462):
     *   gen_minus Fail=f Live S1 S2=i Dst | negation_is_small(S2) => plus_from_minus(Fail, Live, S1, S2, Dst)
     */

  fail127:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail128;
    }
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Live */
    v2 = instr->a[2]; /* S1 */
    /* Test type */
    if (((1 << instr->a[3].type) & 2) == 0) { /* i  */
      goto fail128;
    }
    v3 = instr->a[3]; /* S2 */
    v4 = instr->a[4]; /* Dst */
    /* Call predicate negation_is_small() */
    if (!negation_is_small(st, v3)) {
      goto fail128;
    }
    /* Call generator plus_from_minus() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = plus_from_minus(st, v0, v1, v2, v3, v4);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail128;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1466):
     *   gen_minus Fail _Live S1 S2 Dst => i_minus S1 S2 Fail Dst
     */

  fail128:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    v2 = instr->a[2]; /* S1 */
    v3 = instr->a[3]; /* S2 */
    v4 = instr->a[4]; /* Dst */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 394;
    instr->arity = 4;
    instr->a[0] = v2; /* S1 */
    instr->a[1] = v3; /* S2 */
    instr->a[2] = v0; /* Fail */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 389: /* gen_plus/5 */

    /*
     * Line emu/ops.tab(1447):
     *   gen_plus p _Live Int=i Reg=d Dst => increment(Reg, Int, Dst)
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      goto fail130;
    }
    /* Test type */
    if (((1 << instr->a[2].type) & 2) == 0) { /* i  */
      goto fail130;
    }
    v1 = instr->a[2]; /* Int */
    /* Test type */
    if (((1 << instr->a[3].type) & 24) == 0) { /* d  */
      goto fail130;
    }
    v2 = instr->a[3]; /* Reg */
    v3 = instr->a[4]; /* Dst */
    /* Call generator increment() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = increment(st, v2, v1, v3);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail130;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1449):
     *   gen_plus p _Live Reg=d Int=i Dst => increment(Reg, Int, Dst)
     */

  fail130:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      goto fail131;
    }
    /* Test type */
    if (((1 << instr->a[2].type) & 24) == 0) { /* d  */
      goto fail131;
    }
    v1 = instr->a[2]; /* Reg */
    /* Test type */
    if (((1 << instr->a[3].type) & 2) == 0) { /* i  */
      goto fail131;
    }
    v2 = instr->a[3]; /* Int */
    v3 = instr->a[4]; /* Dst */
    /* Call generator increment() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = increment(st, v1, v2, v3);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail131;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1460):
     *   gen_plus Fail=f _Live S1=c S2 Dst => i_plus S2 S1 Fail Dst
     */

  fail131:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail132;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[2].type) & 8454) == 0) { /* c  */
      goto fail132;
    }
    v2 = instr->a[2]; /* S1 */
    v3 = instr->a[3]; /* S2 */
    v4 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 392;
    instr->arity = 4;
    instr->a[0] = v3; /* S2 */
    instr->a[1] = v2; /* S1 */
    instr->a[2] = v0; /* Fail */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1464):
     *   gen_plus Fail _Live S1 S2 Dst => i_plus S1 S2 Fail Dst
     */

  fail132:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    v2 = instr->a[2]; /* S1 */
    v3 = instr->a[3]; /* S2 */
    v4 = instr->a[4]; /* Dst */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 392;
    instr->arity = 4;
    instr->a[0] = v2; /* S1 */
    instr->a[1] = v3; /* S2 */
    instr->a[2] = v0; /* Fail */
    instr->a[3] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 158: /* get_map_elements/3 */
      return TE_UNSUPPORTED;

    case 188: /* get_record_elements/3 */

    /*
     * Line emu/ops.tab(1642):
     *   get_record_elements Fail Src Size Matches=* | map_key_sort(Size, Matches) => i_get_record_elements Fail Src Size Matches
     */

    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Src */
    v2 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Matches) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call predicate map_key_sort() */
    if (!map_key_sort(st, v2, rest_args)) {
      return TE_FAIL;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* Create instruction: i_get_record_elements/3 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 417;
      instr->arity = 3;
    }
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Src */
    instr->a[2] = v2; /* Size */
    /* Store dynamic arguments (Matches) */
    TR_REQUIRE(instr->a == instr->def_args);
    instr->arity = instr->arity + num_rest_args;
    instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));
    if (!instr->a) return TE_NO_MEMORY;
    memcpy(instr->a, instr->def_args, 3 * sizeof(BeamOpArg));
    memcpy(instr->a+3, rest_args, num_rest_args*sizeof(BeamOpArg));
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 192: /* get_record_elements_id/4 */

    /*
     * Line emu/ops.tab(1646):
     *   get_record_elements_id Fail _Id Src Size Matches=* | map_key_sort(Size, Matches) => i_get_record_elements Fail Src Size Matches
     */

    v0 = instr->a[0]; /* Fail */
    v2 = instr->a[2]; /* Src */
    v3 = instr->a[3]; /* Size */
    /* Store dynamic arguments (Matches) */
    num_rest_args = instr->arity - 4;
    rest_args = &instr->a[4];
    /* Call predicate map_key_sort() */
    if (!map_key_sort(st, v3, rest_args)) {
      return TE_FAIL;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* Create instruction: i_get_record_elements/3 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 417;
      instr->arity = 3;
    }
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v2; /* Src */
    instr->a[2] = v3; /* Size */
    /* Store dynamic arguments (Matches) */
    TR_REQUIRE(instr->a == instr->def_args);
    instr->arity = instr->arity + num_rest_args;
    instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));
    if (!instr->a) return TE_NO_MEMORY;
    memcpy(instr->a, instr->def_args, 3 * sizeof(BeamOpArg));
    memcpy(instr->a+3, rest_args, num_rest_args*sizeof(BeamOpArg));
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 191: /* get_record_field/5 */

    /*
     * Line emu/ops.tab(1681):
     *   get_record_field Fail BadRecord=c Mod Name Dst => move BadRecord x | get_record_field Fail x Mod Name Dst
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      goto fail138;
    }
    v1 = instr->a[1]; /* BadRecord */
    v2 = instr->a[2]; /* Mod */
    v3 = instr->a[3]; /* Name */
    v4 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 191;
    instr->arity = 5;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* Mod */
    instr->a[3] = v3; /* Name */
    instr->a[4] = v4; /* Dst */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* BadRecord */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1684):
     *   get_record_field Fail Src Id=a Field Dst => i_get_local_record_field Fail Src Id Field Dst
     */

  fail138:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Src */
    /* Test type */
    if (((1 << instr->a[2].type) & 4) == 0) { /* a  */
      goto fail139;
    }
    v2 = instr->a[2]; /* Id */
    v3 = instr->a[3]; /* Field */
    v4 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 422;
    instr->arity = 5;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Src */
    instr->a[2] = v2; /* Id */
    instr->a[3] = v3; /* Field */
    instr->a[4] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1686):
     *   get_record_field Fail Src Id Field Dst => i_get_record_field Fail Src Id Field Dst
     */

  fail139:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Src */
    v2 = instr->a[2]; /* Id */
    v3 = instr->a[3]; /* Field */
    v4 = instr->a[4]; /* Dst */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 423;
    instr->arity = 5;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Src */
    instr->a[2] = v2; /* Id */
    instr->a[3] = v3; /* Field */
    instr->a[4] = v4; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 66: /* get_tuple_element/3 */

    /*
     * Skip 4 rules unless the second instruction is get_tuple_element/3.
     */

    /*
     * Note that the caller of transform_engine() guarantees that
     * there is always a second instruction available.
     */
    TR_REQUIRE(instr);
    if (instr->next->op != 66) {
        /* The second instruction is wrong. Skip ahead. */
        goto fail145;
    }

    /*
     * Line emu/ops.tab(707):
     *   get_tuple_element Reg=x P1 D1=x | get_tuple_element Reg2 P2 D2=x | get_tuple_element Reg3 P3 D3=x | equal(Reg, Reg2) | equal(Reg, Reg3) | succ(P1, P2) | succ(P2, P3) | succ(D1, D2) | succ(D2, D3) | distinct(D1, Reg) | distinct(D2, Reg) => i_get_tuple_element3 Reg P1 D1
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail142;
    }
    v0 = instr->a[0]; /* Reg */
    v1 = instr->a[1]; /* P1 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      goto fail142;
    }
    v2 = instr->a[2]; /* D1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 66) { /* get_tuple_element/3 */
      goto fail142;
    }
    v3 = instr->a[0]; /* Reg2 */
    v4 = instr->a[1]; /* P2 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      goto fail142;
    }
    v5 = instr->a[2]; /* D2 */
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 66) { /* get_tuple_element/3 */
      goto fail142;
    }
    v6 = instr->a[0]; /* Reg3 */
    v7 = instr->a[1]; /* P3 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      goto fail142;
    }
    v8 = instr->a[2]; /* D3 */
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail142;
    }
    /* Call predicate equal() */
    if (!equal(st, v0, v6)) {
      goto fail142;
    }
    /* Call predicate succ() */
    if (!succ(st, v1, v4)) {
      goto fail142;
    }
    /* Call predicate succ() */
    if (!succ(st, v4, v7)) {
      goto fail142;
    }
    /* Call predicate succ() */
    if (!succ(st, v2, v5)) {
      goto fail142;
    }
    /* Call predicate succ() */
    if (!succ(st, v5, v8)) {
      goto fail142;
    }
    /* Call predicate distinct() */
    if (!distinct(st, v2, v0)) {
      goto fail142;
    }
    /* Call predicate distinct() */
    if (!distinct(st, v5, v0)) {
      goto fail142;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 229;
    instr->arity = 3;
    instr->a[0] = v0; /* Reg */
    instr->a[1] = v1; /* P1 */
    instr->a[2] = v2; /* D1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(714):
     *   get_tuple_element Reg=x P1 D1=x | get_tuple_element Reg2 P2 D2=x | equal(Reg, Reg2) | succ(P1, P2) | succ(D1, D2) | distinct(D1, Reg) => i_get_tuple_element2 Reg P1 D1
     */

  fail142:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail143;
    }
    v0 = instr->a[0]; /* Reg */
    v1 = instr->a[1]; /* P1 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      goto fail143;
    }
    v2 = instr->a[2]; /* D1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 66) { /* get_tuple_element/3 */
      goto fail143;
    }
    v3 = instr->a[0]; /* Reg2 */
    v4 = instr->a[1]; /* P2 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      goto fail143;
    }
    v5 = instr->a[2]; /* D2 */
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail143;
    }
    /* Call predicate succ() */
    if (!succ(st, v1, v4)) {
      goto fail143;
    }
    /* Call predicate succ() */
    if (!succ(st, v2, v5)) {
      goto fail143;
    }
    /* Call predicate distinct() */
    if (!distinct(st, v2, v0)) {
      goto fail143;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 227;
    instr->arity = 3;
    instr->a[0] = v0; /* Reg */
    instr->a[1] = v1; /* P1 */
    instr->a[2] = v2; /* D1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(718):
     *   get_tuple_element Reg=x P1 D1=x | get_tuple_element Reg2=x P2 D2=x | equal(Reg, Reg2) | succ(P1, P2) | distinct(D1, Reg) => i_get_tuple_element2_dst Reg P1 D1 D2
     */

  fail143:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail144;
    }
    v0 = instr->a[0]; /* Reg */
    v1 = instr->a[1]; /* P1 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      goto fail144;
    }
    v2 = instr->a[2]; /* D1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 66) { /* get_tuple_element/3 */
      goto fail144;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail144;
    }
    v3 = instr->a[0]; /* Reg2 */
    v4 = instr->a[1]; /* P2 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      goto fail144;
    }
    v5 = instr->a[2]; /* D2 */
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail144;
    }
    /* Call predicate succ() */
    if (!succ(st, v1, v4)) {
      goto fail144;
    }
    /* Call predicate distinct() */
    if (!distinct(st, v2, v0)) {
      goto fail144;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 228;
    instr->arity = 4;
    instr->a[0] = v0; /* Reg */
    instr->a[1] = v1; /* P1 */
    instr->a[2] = v2; /* D1 */
    instr->a[3] = v5; /* D2 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(722):
     *   get_tuple_element Reg=x P1 D1=y | get_tuple_element Reg2=x P2 D2=y | equal(Reg, Reg2) | succ(P1, P2) => i_get_tuple_element2_dst Reg P1 D1 D2
     */

  fail144:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail145;
    }
    v0 = instr->a[0]; /* Reg */
    v1 = instr->a[1]; /* P1 */
    /* Test type */
    if (((1 << instr->a[2].type) & 16) == 0) { /* y  */
      goto fail145;
    }
    v2 = instr->a[2]; /* D1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 66) { /* get_tuple_element/3 */
      goto fail145;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail145;
    }
    v3 = instr->a[0]; /* Reg2 */
    v4 = instr->a[1]; /* P2 */
    /* Test type */
    if (((1 << instr->a[2].type) & 16) == 0) { /* y  */
      goto fail145;
    }
    v5 = instr->a[2]; /* D2 */
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail145;
    }
    /* Call predicate succ() */
    if (!succ(st, v1, v4)) {
      goto fail145;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 228;
    instr->arity = 4;
    instr->a[0] = v0; /* Reg */
    instr->a[1] = v1; /* P1 */
    instr->a[2] = v2; /* D1 */
    instr->a[3] = v5; /* D2 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(724):
     *   get_tuple_element Reg P Dst => i_get_tuple_element Reg P Dst
     */

  fail145:
    instr = first;
    v0 = instr->a[0]; /* Reg */
    v1 = instr->a[1]; /* P */
    v2 = instr->a[2]; /* Dst */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 226;
    instr->arity = 3;
    instr->a[0] = v0; /* Reg */
    instr->a[1] = v1; /* P */
    instr->a[2] = v2; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 157: /* has_map_fields/3 */
      return TE_UNSUPPORTED;

    case 210: /* i_allocate_heap_zero/3 */

    /*
     * Line emu/ops.tab(142):
     *   i_allocate_heap_zero S u==0 R => i_allocate_zero S R
     */

    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      return TE_FAIL;
    }
    v1 = instr->a[2]; /* R */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 209;
    instr->arity = 2;
    instr->a[0] = v0; /* S */
    instr->a[1] = v1; /* R */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 336: /* i_bs_ensure_bits/3 */

    /*
     * Skip 4 rules unless the second instruction is i_bs_read_bits/2.
     */

    /*
     * Note that the caller of transform_engine() guarantees that
     * there is always a second instruction available.
     */
    TR_REQUIRE(instr);
    if (instr->next->op != 338) {
        /* The second instruction is wrong. Skip ahead. */
        goto fail153;
    }

    /*
     * Line emu/ops.tab(1132):
     *   i_bs_ensure_bits Ctx1 Size1 Fail | i_bs_read_bits Ctx2 Size2 | equal(Ctx1, Ctx2) | equal(Size1, Size2) => i_bs_ensure_bits_read Ctx1 Size1 Fail
     */

    v0 = instr->a[0]; /* Ctx1 */
    v1 = instr->a[1]; /* Size1 */
    v2 = instr->a[2]; /* Fail */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 338) { /* i_bs_read_bits/2 */
      goto fail150;
    }
    v3 = instr->a[0]; /* Ctx2 */
    v4 = instr->a[1]; /* Size2 */
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail150;
    }
    /* Call predicate equal() */
    if (!equal(st, v1, v4)) {
      goto fail150;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 347;
    instr->arity = 3;
    instr->a[0] = v0; /* Ctx1 */
    instr->a[1] = v1; /* Size1 */
    instr->a[2] = v2; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1140):
     *   i_bs_ensure_bits Ctx1 u==8 Fail | i_bs_read_bits Ctx2 u==8 | i_bs_extract_integer u==8 Dst=x | equal(Ctx1, Ctx2) => i_bs_get_integer_8 Ctx1 Fail Dst
     */

  fail150:
    instr = first;
    v0 = instr->a[0]; /* Ctx1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      goto fail151;
    }
    /* Test value */
    if (instr->a[1].val != 8) {
      goto fail151;
    }
    v1 = instr->a[2]; /* Fail */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 338) { /* i_bs_read_bits/2 */
      goto fail151;
    }
    v2 = instr->a[0]; /* Ctx2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      goto fail151;
    }
    /* Test value */
    if (instr->a[1].val != 8) {
      goto fail151;
    }
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 340) { /* i_bs_extract_integer/2 */
      goto fail151;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail151;
    }
    /* Test value */
    if (instr->a[0].val != 8) {
      goto fail151;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail151;
    }
    v3 = instr->a[1]; /* Dst */
    /* Call predicate equal() */
    if (!equal(st, v0, v2)) {
      goto fail151;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 353;
    instr->arity = 3;
    instr->a[0] = v0; /* Ctx1 */
    instr->a[1] = v1; /* Fail */
    instr->a[2] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1144):
     *   i_bs_ensure_bits Ctx1 u==16 Fail | i_bs_read_bits Ctx2 u==16 | i_bs_extract_integer u==16 Dst=x | equal(Ctx1, Ctx2) => i_bs_get_integer_16 Ctx1 Fail Dst
     */

  fail151:
    instr = first;
    v0 = instr->a[0]; /* Ctx1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      goto fail152;
    }
    /* Test value */
    if (instr->a[1].val != 16) {
      goto fail152;
    }
    v1 = instr->a[2]; /* Fail */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 338) { /* i_bs_read_bits/2 */
      goto fail152;
    }
    v2 = instr->a[0]; /* Ctx2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      goto fail152;
    }
    /* Test value */
    if (instr->a[1].val != 16) {
      goto fail152;
    }
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 340) { /* i_bs_extract_integer/2 */
      goto fail152;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail152;
    }
    /* Test value */
    if (instr->a[0].val != 16) {
      goto fail152;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail152;
    }
    v3 = instr->a[1]; /* Dst */
    /* Call predicate equal() */
    if (!equal(st, v0, v2)) {
      goto fail152;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 354;
    instr->arity = 3;
    instr->a[0] = v0; /* Ctx1 */
    instr->a[1] = v1; /* Fail */
    instr->a[2] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1149):
     *   i_bs_ensure_bits Ctx1 u==32 Fail | i_bs_read_bits Ctx2 u==32 | i_bs_extract_integer u==32 Dst=x | equal(Ctx1, Ctx2) => i_bs_get_integer_32 Ctx1 Fail Dst
     */

  fail152:
    instr = first;
    v0 = instr->a[0]; /* Ctx1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    /* Test value */
    if (instr->a[1].val != 32) {
      return TE_FAIL;
    }
    v1 = instr->a[2]; /* Fail */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 338) { /* i_bs_read_bits/2 */
      return TE_FAIL;
    }
    v2 = instr->a[0]; /* Ctx2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    /* Test value */
    if (instr->a[1].val != 32) {
      return TE_FAIL;
    }
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 340) { /* i_bs_extract_integer/2 */
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    /* Test value */
    if (instr->a[0].val != 32) {
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v3 = instr->a[1]; /* Dst */
    /* Call predicate equal() */
    if (!equal(st, v0, v2)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 355;
    instr->arity = 3;
    instr->a[0] = v0; /* Ctx1 */
    instr->a[1] = v1; /* Fail */
    instr->a[2] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;
  fail153:
    instr = first;
/* Fail transformation */
return TE_FAIL;


    case 351: /* i_bs_get_integer_imm/6 */

    /*
     * Line emu/ops.tab(1177):
     *   i_bs_get_integer_imm Ms Bits Live Fail Flags Y=y => i_bs_get_integer_imm Ms Bits Live Fail Flags x | move x Y
     */

    v0 = instr->a[0]; /* Ms */
    v1 = instr->a[1]; /* Bits */
    v2 = instr->a[2]; /* Live */
    v3 = instr->a[3]; /* Fail */
    v4 = instr->a[4]; /* Flags */
    /* Test type */
    if (((1 << instr->a[5].type) & 16) == 0) { /* y  */
      return TE_FAIL;
    }
    v5 = instr->a[5]; /* Y */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 64;
    instr->arity = 2;
    /* Store value x=1023 */
    instr->a[0].type = TAG_x;
    instr->a[0].val = 1023;
    instr->a[1] = v5; /* Y */
    /* Create instruction: i_bs_get_integer_imm/6 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 351;
      instr->arity = 6;
    }
    instr->a[0] = v0; /* Ms */
    instr->a[1] = v1; /* Bits */
    instr->a[2] = v2; /* Live */
    instr->a[3] = v3; /* Fail */
    instr->a[4] = v4; /* Flags */
    /* Store value x=1023 */
    instr->a[5].type = TAG_x;
    instr->a[5].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 350: /* i_bs_get_integer_small_imm/5 */

    /*
     * Line emu/ops.tab(1174):
     *   i_bs_get_integer_small_imm Ms Bits Fail Flags Y=y => i_bs_get_integer_small_imm Ms Bits Fail Flags x | move x Y
     */

    v0 = instr->a[0]; /* Ms */
    v1 = instr->a[1]; /* Bits */
    v2 = instr->a[2]; /* Fail */
    v3 = instr->a[3]; /* Flags */
    /* Test type */
    if (((1 << instr->a[4].type) & 16) == 0) { /* y  */
      return TE_FAIL;
    }
    v4 = instr->a[4]; /* Y */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 64;
    instr->arity = 2;
    /* Store value x=1023 */
    instr->a[0].type = TAG_x;
    instr->a[0].val = 1023;
    instr->a[1] = v4; /* Y */
    /* Create instruction: i_bs_get_integer_small_imm/5 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 350;
      instr->arity = 5;
    }
    instr->a[0] = v0; /* Ms */
    instr->a[1] = v1; /* Bits */
    instr->a[2] = v2; /* Fail */
    instr->a[3] = v3; /* Flags */
    /* Store value x=1023 */
    instr->a[4].type = TAG_x;
    instr->a[4].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 338: /* i_bs_read_bits/2 */

    /*
     * Line emu/ops.tab(1116):
     *   i_bs_read_bits Ctx=x u==8 | i_bs_extract_integer u==8 Dst=x => i_bs_read_integer_8 Ctx Dst
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Ctx */
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    /* Test value */
    if (instr->a[1].val != 8) {
      return TE_FAIL;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 340) { /* i_bs_extract_integer/2 */
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    /* Test value */
    if (instr->a[0].val != 8) {
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 341;
    instr->arity = 2;
    instr->a[0] = v0; /* Ctx */
    instr->a[1] = v1; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 388: /* i_get_map_element/4 */

    /*
     * Line emu/ops.tab(1422):
     *   i_get_map_element Fail Src=c Key Dst => move Src x | i_get_map_element Fail x Key Dst
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Src */
    v2 = instr->a[2]; /* Key */
    v3 = instr->a[3]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 388;
    instr->arity = 4;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* Key */
    instr->a[3] = v3; /* Dst */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Src */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 387: /* i_get_map_element_hash/5 */

    /*
     * Line emu/ops.tab(1418):
     *   i_get_map_element_hash Fail Src=c Key Hash Dst => move Src x | i_get_map_element_hash Fail x Key Hash Dst
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Src */
    v2 = instr->a[2]; /* Key */
    v3 = instr->a[3]; /* Hash */
    v4 = instr->a[4]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 387;
    instr->arity = 5;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* Key */
    instr->a[3] = v3; /* Hash */
    instr->a[4] = v4; /* Dst */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Src */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 211: /* i_init/1 */

    /*
     * Skip 4 rules unless the second instruction is i_init/1.
     */

    /*
     * Note that the caller of transform_engine() guarantees that
     * there is always a second instruction available.
     */
    TR_REQUIRE(instr);
    if (instr->next->op != 211) {
        /* The second instruction is wrong. Skip ahead. */
        goto fail164;
    }

    /*
     * Line emu/ops.tab(144):
     *   i_init Y1 | i_init Y2 | i_init Y3 | succ(Y1,Y2) | succ(Y2,Y3) => i_init_seq3 Y1
     */

    v0 = instr->a[0]; /* Y1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 211) { /* i_init/1 */
      goto fail161;
    }
    v1 = instr->a[0]; /* Y2 */
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 211) { /* i_init/1 */
      goto fail161;
    }
    v2 = instr->a[0]; /* Y3 */
    /* Call predicate succ() */
    if (!succ(st, v0, v1)) {
      goto fail161;
    }
    /* Call predicate succ() */
    if (!succ(st, v1, v2)) {
      goto fail161;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 214;
    instr->arity = 1;
    instr->a[0] = v0; /* Y1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(152):
     *   i_init Y1 | i_init Y2 | i_init Y3 => i_init3 Y1 Y2 Y3
     */

  fail161:
    instr = first;
    v0 = instr->a[0]; /* Y1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 211) { /* i_init/1 */
      goto fail162;
    }
    v1 = instr->a[0]; /* Y2 */
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 211) { /* i_init/1 */
      goto fail162;
    }
    v2 = instr->a[0]; /* Y3 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 218;
    instr->arity = 3;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v1; /* Y2 */
    instr->a[2] = v2; /* Y3 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(153):
     *   i_init Y1 | i_init Y2 => i_init2 Y1 Y2
     */

  fail162:
    instr = first;
    v0 = instr->a[0]; /* Y1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 211) { /* i_init/1 */
      goto fail163;
    }
    v1 = instr->a[0]; /* Y2 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 217;
    instr->arity = 2;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v1; /* Y2 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(839):
     *   i_init Y1 | i_init Y2 => i_init2 Y1 Y2
     */

  fail163:
    instr = first;
    v0 = instr->a[0]; /* Y1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 211) { /* i_init/1 */
      return TE_FAIL;
    }
    v1 = instr->a[0]; /* Y2 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 217;
    instr->arity = 2;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v1; /* Y2 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;
  fail164:
    instr = first;
/* Fail transformation */
return TE_FAIL;


    case 214: /* i_init_seq3/1 */

    /*
     * Line emu/ops.tab(145):
     *   i_init_seq3 Y1 | i_init Y4 | succ3(Y1,Y4) => i_init_seq4 Y1
     */

    v0 = instr->a[0]; /* Y1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 211) { /* i_init/1 */
      return TE_FAIL;
    }
    v1 = instr->a[0]; /* Y4 */
    /* Call predicate succ3() */
    if (!succ3(st, v0, v1)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 215;
    instr->arity = 1;
    instr->a[0] = v0; /* Y1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 215: /* i_init_seq4/1 */

    /*
     * Line emu/ops.tab(146):
     *   i_init_seq4 Y1 | i_init Y5 | succ4(Y1,Y5) => i_init_seq5 Y1
     */

    v0 = instr->a[0]; /* Y1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 211) { /* i_init/1 */
      return TE_FAIL;
    }
    v1 = instr->a[0]; /* Y5 */
    /* Call predicate succ4() */
    if (!succ4(st, v0, v1)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 216;
    instr->arity = 1;
    instr->a[0] = v0; /* Y1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 404: /* i_int_bnot/3 */

    /*
     * Line emu/ops.tab(1532):
     *   i_int_bnot Fail Src=c Dst => move Src x | i_int_bnot Fail x Dst
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Src */
    v2 = instr->a[2]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 404;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* Dst */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Src */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 405: /* i_length_setup/2 */

    /*
     * Line emu/ops.tab(1543):
     *   i_length_setup Live Src=c => move Src x | i_length_setup Live x
     */

    v0 = instr->a[0]; /* Live */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Src */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 405;
    instr->arity = 2;
    instr->a[0] = v0; /* Live */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Src */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 394: /* i_minus/4 */

    /*
     * Line emu/ops.tab(1510):
     *   i_minus S1 S2=c Fail Dst => move S2 x | i_minus S1 x Fail Dst
     */

    v0 = instr->a[0]; /* S1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* S2 */
    v2 = instr->a[2]; /* Fail */
    v3 = instr->a[3]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 394;
    instr->arity = 4;
    instr->a[0] = v0; /* S1 */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* Fail */
    instr->a[3] = v3; /* Dst */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* S2 */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 392: /* i_plus/4 */

    /*
     * Line emu/ops.tab(1499):
     *   i_plus S1=c S2=c Fail Dst => move S1 x | i_plus x S2 Fail Dst
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8454) == 0) { /* c  */
      goto fail171;
    }
    v0 = instr->a[0]; /* S1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      goto fail171;
    }
    v1 = instr->a[1]; /* S2 */
    v2 = instr->a[2]; /* Fail */
    v3 = instr->a[3]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 392;
    instr->arity = 4;
    /* Store value x=1023 */
    instr->a[0].type = TAG_x;
    instr->a[0].val = 1023;
    instr->a[1] = v1; /* S2 */
    instr->a[2] = v2; /* Fail */
    instr->a[3] = v3; /* Dst */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* S1 */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1500):
     *   i_plus S1=c S2=xy Fail Dst => i_plus S2 S1 Fail Dst
     */

  fail171:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* S1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* S2 */
    v2 = instr->a[2]; /* Fail */
    v3 = instr->a[3]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 392;
    instr->arity = 4;
    instr->a[0] = v1; /* S2 */
    instr->a[1] = v0; /* S1 */
    instr->a[2] = v2; /* Fail */
    instr->a[3] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 379: /* i_put_map_assoc/4 */

    /*
     * Line emu/ops.tab(1374):
     *   i_put_map_assoc Map Dst Live Size Rest=* | map_key_sort(Size, Rest) => sorted_put_map_assoc Map Dst Live Size Rest
     */

    v0 = instr->a[0]; /* Map */
    v1 = instr->a[1]; /* Dst */
    v2 = instr->a[2]; /* Live */
    v3 = instr->a[3]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 4;
    rest_args = &instr->a[4];
    /* Call predicate map_key_sort() */
    if (!map_key_sort(st, v3, rest_args)) {
      return TE_FAIL;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* Create instruction: sorted_put_map_assoc/4 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 380;
      instr->arity = 4;
    }
    instr->a[0] = v0; /* Map */
    instr->a[1] = v1; /* Dst */
    instr->a[2] = v2; /* Live */
    instr->a[3] = v3; /* Size */
    /* Store dynamic arguments (Rest) */
    TR_REQUIRE(instr->a == instr->def_args);
    instr->arity = instr->arity + num_rest_args;
    instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));
    if (!instr->a) return TE_NO_MEMORY;
    memcpy(instr->a, instr->def_args, 4 * sizeof(BeamOpArg));
    memcpy(instr->a+4, rest_args, num_rest_args*sizeof(BeamOpArg));
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 410: /* i_update_record_copy/5 */

    /*
     * Line emu/ops.tab(1614):
     *   i_update_record_copy Size=u Src=c Dst=xy Offset=u Element=s => move Src x | i_update_record_copy Size x Dst Offset Element
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Size */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Src */
    /* Test type */
    if (((1 << instr->a[2].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* Dst */
    /* Test type */
    if (((1 << instr->a[3].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v3 = instr->a[3]; /* Offset */
    /* Test type */
    if (((1 << instr->a[4].type) & 8478) == 0) { /* s  */
      return TE_FAIL;
    }
    v4 = instr->a[4]; /* Element */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 410;
    instr->arity = 5;
    instr->a[0] = v0; /* Size */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* Dst */
    instr->a[3] = v3; /* Offset */
    instr->a[4] = v4; /* Element */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Src */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 411: /* i_update_record_in_place/5 */

    /*
     * Line emu/ops.tab(1617):
     *   i_update_record_in_place Size=u Src=c Dst=xy Offset=u Element=s => move Src x | i_update_record_in_place Size x Dst Offset Element
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Size */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Src */
    /* Test type */
    if (((1 << instr->a[2].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* Dst */
    /* Test type */
    if (((1 << instr->a[3].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v3 = instr->a[3]; /* Offset */
    /* Test type */
    if (((1 << instr->a[4].type) & 8478) == 0) { /* s  */
      return TE_FAIL;
    }
    v4 = instr->a[4]; /* Element */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 411;
    instr->arity = 5;
    instr->a[0] = v0; /* Size */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* Dst */
    instr->a[3] = v3; /* Offset */
    instr->a[4] = v4; /* Element */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Src */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 172: /* init_yregs/1 */

    /*
     * Line emu/ops.tab(120):
     *   init_yregs N Yregs=* => init_yregs(N, Yregs)
     */

    v0 = instr->a[0]; /* N */
    /* Store dynamic arguments (Yregs) */
    num_rest_args = instr->arity - 1;
    rest_args = &instr->a[1];
    /* Call generator init_yregs() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = init_yregs(st, v0, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        return TE_FAIL;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 205: /* int_func_end/2 */

    /*
     * Line emu/ops.tab(64):
     *   int_func_end _Func _Entry | needs_nif_padding() => i_nif_padding
     */

    /* Call predicate needs_nif_padding() */
    if (!needs_nif_padding(st)) {
      goto fail177;
    }
    /* Rename instruction keeping the arguments */
    instr->op = 206;
    instr->arity = 0;
    return TE_OK;

    /*
     * Line emu/ops.tab(65):
     *   int_func_end _Func _Entry => _
     */

  fail177:
    instr = first;
    /* This rule always succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 204: /* int_func_start/5 */

    /*
     * Line emu/ops.tab(60):
     *   int_func_start Lbl Line M F A => label Lbl | i_func_info u M F A | line Line
     */

    v0 = instr->a[0]; /* Lbl */
    v1 = instr->a[1]; /* Line */
    v2 = instr->a[2]; /* M */
    v3 = instr->a[3]; /* F */
    v4 = instr->a[4]; /* A */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 153;
    instr->arity = 1;
    instr->a[0] = v1; /* Line */
    /* Create instruction: i_func_info/4 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 194;
      instr->arity = 4;
    }
    /* Store value u=0 */
    instr->a[0].type = TAG_u;
    instr->a[0].val = 0;
    instr->a[1] = v2; /* M */
    instr->a[2] = v3; /* F */
    instr->a[3] = v4; /* A */
    /* Create instruction: label/1 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 1;
      instr->arity = 1;
    }
    instr->a[0] = v0; /* Lbl */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 48: /* is_atom/2 */

    /*
     * Line emu/ops.tab(186):
     *   is_atom Fail=f S | select_val S2=d Fail2=f Size=u Rest=* | equal(Fail, Fail2) | equal(S, S2) | fixed_size_values(Size, Rest) => select_val(S, Fail, Size, Rest)
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail180;
    }
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* S */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 59) { /* select_val/3 */
      goto fail180;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 24) == 0) { /* d  */
      goto fail180;
    }
    v2 = instr->a[0]; /* S2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      goto fail180;
    }
    v3 = instr->a[1]; /* Fail2 */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail180;
    }
    v4 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail180;
    }
    /* Call predicate equal() */
    if (!equal(st, v1, v2)) {
      goto fail180;
    }
    /* Call predicate fixed_size_values() */
    if (!fixed_size_values(st, v4, rest_args)) {
      goto fail180;
    }
    /* Call generator select_val() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = select_val(st, v1, v0, v4, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail180;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(772):
     *   is_atom _Fail=f a => _
     */

  fail180:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail181;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 4) == 0) { /* a  */
      goto fail181;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(773):
     *   is_atom Fail=f niq => jump Fail
     */

  fail181:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8450) == 0) { /* n i q  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 53: /* is_binary/2 */

    /*
     * Line emu/ops.tab(787):
     *   is_binary Fail Literal=q => move Literal x | is_binary Fail x
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8192) == 0) { /* q  */
      goto fail183;
    }
    v1 = instr->a[1]; /* Literal */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 53;
    instr->arity = 2;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Literal */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(788):
     *   is_binary Fail=f c => jump Fail
     */

  fail183:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 129: /* is_bitstr/2 */

    /*
     * Line emu/ops.tab(795):
     *   is_bitstr Fail Term => is_bitstring Fail Term
     */

    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Term */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 290;
    instr->arity = 2;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Term */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 290: /* is_bitstring/2 */

    /*
     * Line emu/ops.tab(797):
     *   is_bitstring Fail Literal=q => move Literal x | is_bitstring Fail x
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8192) == 0) { /* q  */
      goto fail186;
    }
    v1 = instr->a[1]; /* Literal */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 290;
    instr->arity = 2;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Literal */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(798):
     *   is_bitstring Fail=f c => jump Fail
     */

  fail186:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 114: /* is_boolean/2 */

    /*
     * Line emu/ops.tab(822):
     *   is_boolean _Fail=f a==am_true => _
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail188;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 4) == 0) { /* a  */
      goto fail188;
    }
    /* Test value */
    if (instr->a[1].val != am_true) {
      goto fail188;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(823):
     *   is_boolean _Fail=f a==am_false => _
     */

  fail188:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail189;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 4) == 0) { /* a  */
      goto fail189;
    }
    /* Test value */
    if (instr->a[1].val != am_false) {
      goto fail189;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(824):
     *   is_boolean Fail=f ac => jump Fail
     */

  fail189:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* a c  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 41: /* is_eq/3 */

    /*
     * Line emu/ops.tab(554):
     *   is_eq Fail=f Const=c Reg=xy => is_eq Fail Reg Const
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail191;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      goto fail191;
    }
    v1 = instr->a[1]; /* Const */
    /* Test type */
    if (((1 << instr->a[2].type) & 24) == 0) { /* x y  */
      goto fail191;
    }
    v2 = instr->a[2]; /* Reg */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 41;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v2; /* Reg */
    instr->a[2] = v1; /* Const */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(555):
     *   is_eq Fail=f C1=c C2=c => move C1 x | is_eq Fail x C2
     */

  fail191:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* C1 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* C2 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 41;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* C2 */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* C1 */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 43: /* is_eq_exact/3 */

    /*
     * Line emu/ops.tab(499):
     *   is_eq_exact _Lbl LHS RHS | equal(LHS, RHS) => _
     */

    v1 = instr->a[1]; /* LHS */
    v2 = instr->a[2]; /* RHS */
    /* Call predicate equal() */
    if (!equal(st, v1, v2)) {
      goto fail193;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(501):
     *   is_eq_exact Lbl C1=c C2=c => move C1 x | is_eq_exact Lbl x C2
     */

  fail193:
    instr = first;
    v0 = instr->a[0]; /* Lbl */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      goto fail194;
    }
    v1 = instr->a[1]; /* C1 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8454) == 0) { /* c  */
      goto fail194;
    }
    v2 = instr->a[2]; /* C2 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 43;
    instr->arity = 3;
    instr->a[0] = v0; /* Lbl */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* C2 */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* C1 */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(502):
     *   is_eq_exact Lbl C=c R=xy => is_eq_exact Lbl R C
     */

  fail194:
    instr = first;
    v0 = instr->a[0]; /* Lbl */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      goto fail195;
    }
    v1 = instr->a[1]; /* C */
    /* Test type */
    if (((1 << instr->a[2].type) & 24) == 0) { /* x y  */
      goto fail195;
    }
    v2 = instr->a[2]; /* R */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 43;
    instr->arity = 3;
    instr->a[0] = v0; /* Lbl */
    instr->a[1] = v2; /* R */
    instr->a[2] = v1; /* C */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(504):
     *   is_eq_exact Lbl R=xy n => is_nil Lbl R
     */

  fail195:
    instr = first;
    v0 = instr->a[0]; /* Lbl */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail196;
    }
    v1 = instr->a[1]; /* R */
    /* Test type */
    if (((1 << instr->a[2].type) & 256) == 0) { /* n  */
      goto fail196;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 52;
    instr->arity = 2;
    instr->a[0] = v0; /* Lbl */
    instr->a[1] = v1; /* R */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(505):
     *   is_eq_exact Lbl R=xy C=ia => i_is_eq_exact_immed Lbl R C
     */

  fail196:
    instr = first;
    v0 = instr->a[0]; /* Lbl */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail197;
    }
    v1 = instr->a[1]; /* R */
    /* Test type */
    if (((1 << instr->a[2].type) & 6) == 0) { /* i a  */
      goto fail197;
    }
    v2 = instr->a[2]; /* C */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 258;
    instr->arity = 3;
    instr->a[0] = v0; /* Lbl */
    instr->a[1] = v1; /* R */
    instr->a[2] = v2; /* C */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(506):
     *   is_eq_exact Lbl R=xy C=q => i_is_eq_exact_literal Lbl R C
     */

  fail197:
    instr = first;
    v0 = instr->a[0]; /* Lbl */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail198;
    }
    v1 = instr->a[1]; /* R */
    /* Test type */
    if (((1 << instr->a[2].type) & 8192) == 0) { /* q  */
      goto fail198;
    }
    v2 = instr->a[2]; /* C */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 259;
    instr->arity = 3;
    instr->a[0] = v0; /* Lbl */
    instr->a[1] = v1; /* R */
    instr->a[2] = v2; /* C */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(523):
     *   is_eq_exact Lbl Y=y X=x => is_eq_exact Lbl X Y
     */

  fail198:
    instr = first;
    v0 = instr->a[0]; /* Lbl */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Y */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* X */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 43;
    instr->arity = 3;
    instr->a[0] = v0; /* Lbl */
    instr->a[1] = v2; /* X */
    instr->a[2] = v1; /* Y */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 46: /* is_float/2 */

    /*
     * Line emu/ops.tab(779):
     *   is_float Fail=f nai => jump Fail
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail200;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 262) == 0) { /* n a i  */
      goto fail200;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(780):
     *   is_float Fail Literal=q => move Literal x | is_float Fail x
     */

  fail200:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8192) == 0) { /* q  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Literal */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 46;
    instr->arity = 2;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Literal */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 77: /* is_function/2 */

    /*
     * Line emu/ops.tab(1091):
     *   is_function Fail=f c => jump Fail
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 115: /* is_function2/3 */

    /*
     * Line emu/ops.tab(830):
     *   is_function2 Fail=f Fun Arity => is_function2(Fail, Fun, Arity)
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Fun */
    v2 = instr->a[2]; /* Arity */
    /* Call generator is_function2() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = is_function2(st, v0, v1, v2);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        return TE_FAIL;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 40: /* is_ge/3 */

    /*
     * Line emu/ops.tab(544):
     *   is_ge Fail Src=x Lit=c => is_ge_literal Fail Src Lit
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail204;
    }
    v1 = instr->a[1]; /* Src */
    /* Test type */
    if (((1 << instr->a[2].type) & 8454) == 0) { /* c  */
      goto fail204;
    }
    v2 = instr->a[2]; /* Lit */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 263;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Src */
    instr->a[2] = v2; /* Lit */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(545):
     *   is_ge Fail Lit=c Src=x => is_ge_literal Fail Lit Src
     */

  fail204:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Lit */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* Src */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 263;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Lit */
    instr->a[2] = v2; /* Src */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 45: /* is_integer/2 */

    /*
     * Skip 3 rules unless the second instruction is select_val/3.
     */

    /*
     * Note that the caller of transform_engine() guarantees that
     * there is always a second instruction available.
     */
    TR_REQUIRE(instr);
    if (instr->next->op != 59) {
        /* The second instruction is wrong. Skip ahead. */
        goto fail209;
    }

    /*
     * Line emu/ops.tab(168):
     *   is_integer Fail=f S | select_val S2=s Fail2=f Size=u Rest=* | equal(Fail, Fail2) | equal(S, S2) | use_jump_tab(Size, Rest, 2) => jump_tab(S, Fail, Size, Rest)
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail207;
    }
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* S */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 59) { /* select_val/3 */
      goto fail207;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8478) == 0) { /* s  */
      goto fail207;
    }
    v2 = instr->a[0]; /* S2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      goto fail207;
    }
    v3 = instr->a[1]; /* Fail2 */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail207;
    }
    v4 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail207;
    }
    /* Call predicate equal() */
    if (!equal(st, v1, v2)) {
      goto fail207;
    }
    /* Call predicate use_jump_tab() */
    if (!use_jump_tab(st, v4, rest_args, 2)) {
      goto fail207;
    }
    /* Call generator jump_tab() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = jump_tab(st, v1, v0, v4, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail207;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(173):
     *   is_integer TypeFail=f S | select_val S2=s Fail=f Size=u Rest=* | equal(S, S2) | mixed_types(Size, Rest) => split_values(S, TypeFail, Fail, Size, Rest)
     */

  fail207:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail208;
    }
    v0 = instr->a[0]; /* TypeFail */
    v1 = instr->a[1]; /* S */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 59) { /* select_val/3 */
      goto fail208;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8478) == 0) { /* s  */
      goto fail208;
    }
    v2 = instr->a[0]; /* S2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      goto fail208;
    }
    v3 = instr->a[1]; /* Fail */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail208;
    }
    v4 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call predicate equal() */
    if (!equal(st, v1, v2)) {
      goto fail208;
    }
    /* Call predicate mixed_types() */
    if (!mixed_types(st, v4, rest_args)) {
      goto fail208;
    }
    /* Call generator split_values() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = split_values(st, v1, v0, v3, v4, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail208;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(181):
     *   is_integer Fail=f S | select_val S2=d Fail2=f Size=u Rest=* | equal(Fail, Fail2) | equal(S, S2) | fixed_size_values(Size, Rest) => select_val(S, Fail, Size, Rest)
     */

  fail208:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail209;
    }
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* S */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 59) { /* select_val/3 */
      goto fail209;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 24) == 0) { /* d  */
      goto fail209;
    }
    v2 = instr->a[0]; /* S2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      goto fail209;
    }
    v3 = instr->a[1]; /* Fail2 */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail209;
    }
    v4 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail209;
    }
    /* Call predicate equal() */
    if (!equal(st, v1, v2)) {
      goto fail209;
    }
    /* Call predicate fixed_size_values() */
    if (!fixed_size_values(st, v4, rest_args)) {
      goto fail209;
    }
    /* Call generator select_val() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = select_val(st, v1, v0, v4, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail209;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(726):
     *   is_integer _Fail=f i => _
     */

  fail209:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail210;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 2) == 0) { /* i  */
      goto fail210;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(727):
     *   is_integer Fail=f an => jump Fail
     */

  fail210:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail211;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 260) == 0) { /* a n  */
      goto fail211;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(728):
     *   is_integer Fail Literal=q => move Literal x | is_integer Fail x
     */

  fail211:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8192) == 0) { /* q  */
      goto fail212;
    }
    v1 = instr->a[1]; /* Literal */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 45;
    instr->arity = 2;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Literal */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(731):
     *   is_integer Fail=f S=x | allocate Need Regs => is_integer_allocate Fail S Need Regs
     */

  fail212:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* S */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 12) { /* allocate/2 */
      return TE_FAIL;
    }
    v2 = instr->a[0]; /* Need */
    v3 = instr->a[1]; /* Regs */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 285;
    instr->arity = 4;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* S */
    instr->a[2] = v2; /* Need */
    instr->a[3] = v3; /* Regs */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 55: /* is_list/2 */

    /*
     * Line emu/ops.tab(737):
     *   is_list _Fail=f n => _
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail214;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 256) == 0) { /* n  */
      goto fail214;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(738):
     *   is_list Fail Literal=q => move Literal x | is_list Fail x
     */

  fail214:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8192) == 0) { /* q  */
      goto fail215;
    }
    v1 = instr->a[1]; /* Literal */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 55;
    instr->arity = 2;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Literal */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(739):
     *   is_list Fail=f c => jump Fail
     */

  fail215:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 39: /* is_lt/3 */

    /*
     * Line emu/ops.tab(534):
     *   is_lt Fail Src=x Lit=c => is_lt_literal Fail Src Lit
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail217;
    }
    v1 = instr->a[1]; /* Src */
    /* Test type */
    if (((1 << instr->a[2].type) & 8454) == 0) { /* c  */
      goto fail217;
    }
    v2 = instr->a[2]; /* Lit */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 262;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Src */
    instr->a[2] = v2; /* Lit */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(535):
     *   is_lt Fail Lit=c Src=x => is_lt_literal Fail Lit Src
     */

  fail217:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Lit */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* Src */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 262;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Lit */
    instr->a[2] = v2; /* Src */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 156: /* is_map/2 */

    /*
     * Line emu/ops.tab(1400):
     *   is_map _Fail Lit=q | literal_is_map(Lit) => _
     */

    /* Test type */
    if (((1 << instr->a[1].type) & 8192) == 0) { /* q  */
      goto fail219;
    }
    v1 = instr->a[1]; /* Lit */
    /* Call predicate literal_is_map() */
    if (!literal_is_map(st, v1)) {
      goto fail219;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1401):
     *   is_map Fail cq => jump Fail
     */

  fail219:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c q  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 187: /* is_native_record/4 */

    /*
     * Line emu/ops.tab(1637):
     *   is_native_record Fail Src Mod Name => i_is_native_record Fail Src Mod Name
     */

    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Src */
    v2 = instr->a[2]; /* Mod */
    v3 = instr->a[3]; /* Name */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 414;
    instr->arity = 4;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Src */
    instr->a[2] = v2; /* Mod */
    instr->a[3] = v3; /* Name */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 42: /* is_ne/3 */

    /*
     * Line emu/ops.tab(558):
     *   is_ne Fail=f Const=c Reg=xy => is_ne Fail Reg Const
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail222;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      goto fail222;
    }
    v1 = instr->a[1]; /* Const */
    /* Test type */
    if (((1 << instr->a[2].type) & 24) == 0) { /* x y  */
      goto fail222;
    }
    v2 = instr->a[2]; /* Reg */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 42;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v2; /* Reg */
    instr->a[2] = v1; /* Const */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(559):
     *   is_ne Fail=f C1=c C2=c => move C1 x | is_ne Fail x C2
     */

  fail222:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* C1 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* C2 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 42;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* C2 */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* C1 */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 44: /* is_ne_exact/3 */

    /*
     * Line emu/ops.tab(508):
     *   is_ne_exact Lbl LHS RHS | equal(LHS, RHS) => jump Lbl
     */

    v0 = instr->a[0]; /* Lbl */
    v1 = instr->a[1]; /* LHS */
    v2 = instr->a[2]; /* RHS */
    /* Call predicate equal() */
    if (!equal(st, v1, v2)) {
      goto fail224;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Lbl */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(509):
     *   is_ne_exact Lbl C1=c C2=c => move C1 x | is_ne_exact Lbl x C2
     */

  fail224:
    instr = first;
    v0 = instr->a[0]; /* Lbl */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      goto fail225;
    }
    v1 = instr->a[1]; /* C1 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8454) == 0) { /* c  */
      goto fail225;
    }
    v2 = instr->a[2]; /* C2 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 44;
    instr->arity = 3;
    instr->a[0] = v0; /* Lbl */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* C2 */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* C1 */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(510):
     *   is_ne_exact Lbl C=c R=xy => is_ne_exact Lbl R C
     */

  fail225:
    instr = first;
    v0 = instr->a[0]; /* Lbl */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      goto fail226;
    }
    v1 = instr->a[1]; /* C */
    /* Test type */
    if (((1 << instr->a[2].type) & 24) == 0) { /* x y  */
      goto fail226;
    }
    v2 = instr->a[2]; /* R */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 44;
    instr->arity = 3;
    instr->a[0] = v0; /* Lbl */
    instr->a[1] = v2; /* R */
    instr->a[2] = v1; /* C */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(512):
     *   is_ne_exact Lbl R=xy C=ian => i_is_ne_exact_immed Lbl R C
     */

  fail226:
    instr = first;
    v0 = instr->a[0]; /* Lbl */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail227;
    }
    v1 = instr->a[1]; /* R */
    /* Test type */
    if (((1 << instr->a[2].type) & 262) == 0) { /* i a n  */
      goto fail227;
    }
    v2 = instr->a[2]; /* C */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 260;
    instr->arity = 3;
    instr->a[0] = v0; /* Lbl */
    instr->a[1] = v1; /* R */
    instr->a[2] = v2; /* C */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(513):
     *   is_ne_exact Lbl R=xy C=q => i_is_ne_exact_literal Lbl R C
     */

  fail227:
    instr = first;
    v0 = instr->a[0]; /* Lbl */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* R */
    /* Test type */
    if (((1 << instr->a[2].type) & 8192) == 0) { /* q  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* C */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 261;
    instr->arity = 3;
    instr->a[0] = v0; /* Lbl */
    instr->a[1] = v1; /* R */
    instr->a[2] = v2; /* C */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 52: /* is_nil/2 */

    /*
     * Line emu/ops.tab(782):
     *   is_nil _Fail=f n => _
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail229;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 256) == 0) { /* n  */
      goto fail229;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(783):
     *   is_nil Fail=f qia => jump Fail
     */

  fail229:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8198) == 0) { /* q i a  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 56: /* is_nonempty_list/2 */

    /*
     * Line emu/ops.tab(746):
     *   is_nonempty_list Fail=f S=x | allocate Need Rs => is_nonempty_list_allocate Fail S Need Rs
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail231;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail231;
    }
    v1 = instr->a[1]; /* S */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 12) { /* allocate/2 */
      goto fail231;
    }
    v2 = instr->a[0]; /* Need */
    v3 = instr->a[1]; /* Rs */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 286;
    instr->arity = 4;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* S */
    instr->a[2] = v2; /* Need */
    instr->a[3] = v3; /* Rs */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(750):
     *   is_nonempty_list Fail=f S=x | get_list S2 D1=x D2=x | equal(S, S2) => is_nonempty_list_get_list Fail S D1 D2
     */

  fail231:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail232;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail232;
    }
    v1 = instr->a[1]; /* S */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 65) { /* get_list/3 */
      goto fail232;
    }
    v2 = instr->a[0]; /* S2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail232;
    }
    v3 = instr->a[1]; /* D1 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      goto fail232;
    }
    v4 = instr->a[2]; /* D2 */
    /* Call predicate equal() */
    if (!equal(st, v1, v2)) {
      goto fail232;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 287;
    instr->arity = 4;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* S */
    instr->a[2] = v3; /* D1 */
    instr->a[3] = v4; /* D2 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(754):
     *   is_nonempty_list Fail=f S=x | get_hd S2 Dst=x | equal(S, S2) => is_nonempty_list_get_hd Fail S Dst
     */

  fail232:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail233;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail233;
    }
    v1 = instr->a[1]; /* S */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 162) { /* get_hd/2 */
      goto fail233;
    }
    v2 = instr->a[0]; /* S2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail233;
    }
    v3 = instr->a[1]; /* Dst */
    /* Call predicate equal() */
    if (!equal(st, v1, v2)) {
      goto fail233;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 288;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* S */
    instr->a[2] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(758):
     *   is_nonempty_list Fail=f S=x | get_tl S2 Dst=x | equal(S, S2) => is_nonempty_list_get_tl Fail S Dst
     */

  fail233:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* S */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 163) { /* get_tl/2 */
      return TE_FAIL;
    }
    v2 = instr->a[0]; /* S2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v3 = instr->a[1]; /* Dst */
    /* Call predicate equal() */
    if (!equal(st, v1, v2)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 289;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* S */
    instr->a[2] = v3; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 47: /* is_number/2 */

    /*
     * Line emu/ops.tab(260):
     *   is_number _Fail=f i => _
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail235;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 2) == 0) { /* i  */
      goto fail235;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(262):
     *   is_number Fail=f na => jump Fail
     */

  fail235:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail236;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 260) == 0) { /* n a  */
      goto fail236;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(263):
     *   is_number Fail Literal=q => move Literal x | is_number Fail x
     */

  fail236:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8192) == 0) { /* q  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Literal */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 47;
    instr->arity = 2;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Literal */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 49: /* is_pid/2 */

    /*
     * Line emu/ops.tab(810):
     *   is_pid Fail=f cq => jump Fail
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c q  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 51: /* is_port/2 */

    /*
     * Line emu/ops.tab(816):
     *   is_port Fail=f cq => jump Fail
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c q  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 190: /* is_record_accessible/3 */

    /*
     * Line emu/ops.tab(1673):
     *   is_record_accessible Fail=f Src=xy a==am_external => i_is_record_accessible Fail Src
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail240;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail240;
    }
    v1 = instr->a[1]; /* Src */
    /* Test type */
    if (((1 << instr->a[2].type) & 4) == 0) { /* a  */
      goto fail240;
    }
    /* Test value */
    if (instr->a[2].val != am_external) {
      goto fail240;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 420;
    instr->arity = 2;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Src */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1675):
     *   is_record_accessible Fail=f Src=xy a => i_is_wildcard_record_accessible Fail Src a=$MODULE
     */

  fail240:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Src */
    /* Test type */
    if (((1 << instr->a[2].type) & 4) == 0) { /* a  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 421;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Src */
    /* Store value a=st->module */
    instr->a[2].type = TAG_a;
    instr->a[2].val = st->module;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 50: /* is_reference/2 */

    /*
     * Line emu/ops.tab(804):
     *   is_reference Fail=f cq => jump Fail
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c q  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 159: /* is_tagged_tuple/4 */

    /*
     * Line emu/ops.tab(667):
     *   is_tagged_tuple Fail Literal=q Arity Atom => move Literal x | is_tagged_tuple Fail x Arity Atom
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8192) == 0) { /* q  */
      goto fail243;
    }
    v1 = instr->a[1]; /* Literal */
    v2 = instr->a[2]; /* Arity */
    v3 = instr->a[3]; /* Atom */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 159;
    instr->arity = 4;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* Arity */
    instr->a[3] = v3; /* Atom */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Literal */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(668):
     *   is_tagged_tuple Fail=f c _Arity _Atom => jump Fail
     */

  fail243:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 57: /* is_tuple/2 */

    /*
     * Line emu/ops.tab(196):
     *   is_tuple Fail=f S | select_tuple_arity S2=d Fail2=f Size=u Rest=* | equal(Fail, Fail2) | equal(S, S2) => select_tuple_arity(S, Fail, Size, Rest)
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail245;
    }
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* S */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 60) { /* select_tuple_arity/3 */
      goto fail245;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 24) == 0) { /* d  */
      goto fail245;
    }
    v2 = instr->a[0]; /* S2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      goto fail245;
    }
    v3 = instr->a[1]; /* Fail2 */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail245;
    }
    v4 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail245;
    }
    /* Call predicate equal() */
    if (!equal(st, v1, v2)) {
      goto fail245;
    }
    /* Call generator select_tuple_arity() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = select_tuple_arity(st, v1, v0, v4, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail245;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(674):
     *   is_tuple Fail Literal=q => move Literal x | is_tuple Fail x
     */

  fail245:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8192) == 0) { /* q  */
      goto fail246;
    }
    v1 = instr->a[1]; /* Literal */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 57;
    instr->arity = 2;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Literal */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(675):
     *   is_tuple Fail=f c => jump Fail
     */

  fail246:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail247;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      goto fail247;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(678):
     *   is_tuple Fail=f S=xy | test_arity Fail2=f S2=xy Arity | equal(Fail, Fail2) | equal(S, S2) => is_tuple_of_arity Fail S Arity
     */

  fail247:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail248;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail248;
    }
    v1 = instr->a[1]; /* S */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 58) { /* test_arity/3 */
      goto fail248;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail248;
    }
    v2 = instr->a[0]; /* Fail2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail248;
    }
    v3 = instr->a[1]; /* S2 */
    v4 = instr->a[2]; /* Arity */
    /* Call predicate equal() */
    if (!equal(st, v0, v2)) {
      goto fail248;
    }
    /* Call predicate equal() */
    if (!equal(st, v1, v3)) {
      goto fail248;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 282;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* S */
    instr->a[2] = v4; /* Arity */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(697):
     *   is_tuple NotTupleFail Src=x | is_tagged_tuple WrongRecordFail Tuple Arity Atom | equal(Src, Tuple) => is_tagged_tuple_ff NotTupleFail WrongRecordFail Src Arity Atom
     */

  fail248:
    instr = first;
    v0 = instr->a[0]; /* NotTupleFail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Src */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 159) { /* is_tagged_tuple/4 */
      return TE_FAIL;
    }
    v2 = instr->a[0]; /* WrongRecordFail */
    v3 = instr->a[1]; /* Tuple */
    v4 = instr->a[2]; /* Arity */
    v5 = instr->a[3]; /* Atom */
    /* Call predicate equal() */
    if (!equal(st, v1, v3)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 284;
    instr->arity = 5;
    instr->a[0] = v0; /* NotTupleFail */
    instr->a[1] = v2; /* WrongRecordFail */
    instr->a[2] = v1; /* Src */
    instr->a[3] = v4; /* Arity */
    instr->a[4] = v5; /* Atom */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 1: /* label/1 */

    /*
     * Line emu/ops.tab(463):
     *   label L | wait_timeout Fail Src | smp_already_locked(L) => label L | wait_timeout_locked Src Fail
     */

    v0 = instr->a[0]; /* L */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 26) { /* wait_timeout/2 */
      goto fail250;
    }
    v1 = instr->a[0]; /* Fail */
    v2 = instr->a[1]; /* Src */
    /* Call predicate smp_already_locked() */
    if (!smp_already_locked(st, v0)) {
      goto fail250;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 255;
    instr->arity = 2;
    instr->a[0] = v2; /* Src */
    instr->a[1] = v1; /* Fail */
    /* Create instruction: label/1 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 1;
      instr->arity = 1;
    }
    instr->a[0] = v0; /* L */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(469):
     *   label L | wait Fail | smp_already_locked(L) => label L | wait_locked Fail
     */

  fail250:
    instr = first;
    v0 = instr->a[0]; /* L */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 25) { /* wait/1 */
      goto fail251;
    }
    v1 = instr->a[0]; /* Fail */
    /* Call predicate smp_already_locked() */
    if (!smp_already_locked(st, v0)) {
      goto fail251;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 250;
    instr->arity = 1;
    instr->a[0] = v1; /* Fail */
    /* Create instruction: label/1 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 1;
      instr->arity = 1;
    }
    instr->a[0] = v0; /* L */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(472):
     *   label L | timeout | smp_already_locked(L) => label L | timeout_locked
     */

  fail251:
    instr = first;
    v0 = instr->a[0]; /* L */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 22) { /* timeout/0 */
      return TE_FAIL;
    }
    /* Call predicate smp_already_locked() */
    if (!smp_already_locked(st, v0)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 248;
    instr->arity = 0;
    /* Create instruction: label/1 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 1;
      instr->arity = 1;
    }
    instr->a[0] = v0; /* L */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 153: /* line/1 */

    /*
     * Line emu/ops.tab(100):
     *   line n => _
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 256) == 0) { /* n  */
      return TE_FAIL;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 23: /* loop_rec/2 */

    /*
     * Line emu/ops.tab(460):
     *   loop_rec Fail x==0 | smp_mark_target_label(Fail) => i_loop_rec Fail
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      return TE_FAIL;
    }
    /* Call predicate smp_mark_target_label() */
    if (!smp_mark_target_label(st, v0)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 249;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 171: /* make_fun3/3 */

    /*
     * Line emu/ops.tab(1079):
     *   make_fun3 OldIndex=u Dst=d NumFree=u Env=* => make_fun3(OldIndex, Dst, NumFree, Env)
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* OldIndex */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* d  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Dst */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* NumFree */
    /* Store dynamic arguments (Env) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call generator make_fun3() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = make_fun3(st, v0, v1, v2, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        return TE_FAIL;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 64: /* move/2 */

    /*
     * Skip 5 rules unless the second instruction is line/1.
     */

    /*
     * Note that the caller of transform_engine() guarantees that
     * there is always a second instruction available.
     */
    TR_REQUIRE(instr);
    if (instr->next->op != 153) {
        /* The second instruction is wrong. Skip ahead. */
        goto fail261;
    }

    /*
     * Line emu/ops.tab(81):
     *   move S X0=x==0 | line _Loc | call_ext_last Ar Func=u$is_not_bif D => move S X0 | call_ext_last Ar Func D
     */

    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail257;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail257;
    }
    v1 = instr->a[1]; /* X0 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 153) { /* line/1 */
      goto fail257;
    }
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 8) { /* call_ext_last/3 */
      goto fail257;
    }
    /* Is variable Func not a BIF? */
    {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;

      /*
       * In debug build, the type must be 'u'.
       */
      TR_REQUIRE(instr->a[1].type == TAG_u);
      if (instr->a[1].type != TAG_u) {
        goto fail257;
      } else if (i < st->beam.imports.count) {
        BeamFile_ImportEntry *import;

        if (st->bif_imports[i]) {
          goto fail257;
        }

        /* erlang:apply/2,3 are strange. They exist as (dummy) BIFs
         * so that they are included in the export table before
         * the erlang module is loaded. They also exist in the
         * erlang module as functions. When used in code, a special
         * Beam instruction is used.
         *
         * Below we recognize erlang:apply/2,3 as special. This is
         * necessary because after setting a trace pattern on
         * them, you can no longer see from the export entry that
         * they are special. */
        import = &st->beam.imports.entries[i];

        if (import->module == am_erlang) {
          if (import->function == am_apply) {
            if (import->arity == 2 || import->arity == 3) {
              goto fail257;
            }
          }
        }
      }
    }
    /* Keep the current instruction unchanged */
    keep = instr;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* S */
    instr->a[1] = v1; /* X0 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(83):
     *   move S X0=x==0 | line _Loc | call_ext_only Ar Func=u$is_not_bif => move S X0 | call_ext_only Ar Func
     */

  fail257:
    instr = first;
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail258;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail258;
    }
    v1 = instr->a[1]; /* X0 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 153) { /* line/1 */
      goto fail258;
    }
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 78) { /* call_ext_only/2 */
      goto fail258;
    }
    /* Is variable Func not a BIF? */
    {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;

      /*
       * In debug build, the type must be 'u'.
       */
      TR_REQUIRE(instr->a[1].type == TAG_u);
      if (instr->a[1].type != TAG_u) {
        goto fail258;
      } else if (i < st->beam.imports.count) {
        BeamFile_ImportEntry *import;

        if (st->bif_imports[i]) {
          goto fail258;
        }

        /* erlang:apply/2,3 are strange. They exist as (dummy) BIFs
         * so that they are included in the export table before
         * the erlang module is loaded. They also exist in the
         * erlang module as functions. When used in code, a special
         * Beam instruction is used.
         *
         * Below we recognize erlang:apply/2,3 as special. This is
         * necessary because after setting a trace pattern on
         * them, you can no longer see from the export entry that
         * they are special. */
        import = &st->beam.imports.entries[i];

        if (import->module == am_erlang) {
          if (import->function == am_apply) {
            if (import->arity == 2 || import->arity == 3) {
              goto fail258;
            }
          }
        }
      }
    }
    /* Keep the current instruction unchanged */
    keep = instr;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* S */
    instr->a[1] = v1; /* X0 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(86):
     *   move S X0=x==0 | line _Loc | call_last Ar Func D => move S X0 | call_last Ar Func D
     */

  fail258:
    instr = first;
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail259;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail259;
    }
    v1 = instr->a[1]; /* X0 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 153) { /* line/1 */
      goto fail259;
    }
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 5) { /* call_last/3 */
      goto fail259;
    }
    /* Keep the current instruction unchanged */
    keep = instr;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* S */
    instr->a[1] = v1; /* X0 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(88):
     *   move S X0=x==0 | line _Loc | call_only Ar Func => move S X0 | call_only Ar Func
     */

  fail259:
    instr = first;
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail260;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail260;
    }
    v1 = instr->a[1]; /* X0 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 153) { /* line/1 */
      goto fail260;
    }
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 6) { /* call_only/2 */
      goto fail260;
    }
    /* Keep the current instruction unchanged */
    keep = instr;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* S */
    instr->a[1] = v1; /* X0 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(97):
     *   move S X0=x==0 | line Loc => line Loc | move S X0
     */

  fail260:
    instr = first;
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail261;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail261;
    }
    v1 = instr->a[1]; /* X0 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 153) { /* line/1 */
      goto fail261;
    }
    v2 = instr->a[0]; /* Loc */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 64;
    instr->arity = 2;
    instr->a[0] = v0; /* S */
    instr->a[1] = v1; /* X0 */
    /* Create instruction: line/1 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 153;
      instr->arity = 1;
    }
    instr->a[0] = v2; /* Loc */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(133):
     *   move Src=y Dst=x | trim N _Remaining => move_trim Src Dst N
     */

  fail261:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail262;
    }
    v0 = instr->a[0]; /* Src */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail262;
    }
    v1 = instr->a[1]; /* Dst */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 136) { /* trim/2 */
      goto fail262;
    }
    v2 = instr->a[0]; /* N */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 212;
    instr->arity = 3;
    instr->a[0] = v0; /* Src */
    instr->a[1] = v1; /* Dst */
    instr->a[2] = v2; /* N */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(308):
     *   move Src=cxy Dst=xy | jump Lbl => move_jump Lbl Src Dst
     */

  fail262:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8478) == 0) { /* c x y  */
      goto fail263;
    }
    v0 = instr->a[0]; /* Src */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail263;
    }
    v1 = instr->a[1]; /* Dst */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 61) { /* jump/1 */
      goto fail263;
    }
    v2 = instr->a[0]; /* Lbl */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 234;
    instr->arity = 3;
    instr->a[0] = v2; /* Lbl */
    instr->a[1] = v0; /* Src */
    instr->a[2] = v1; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Skip 15 rules unless the second instruction is move/2.
     */

  fail263:
    instr = first;
    /*
     * Note that the caller of transform_engine() guarantees that
     * there is always a second instruction available.
     */
    TR_REQUIRE(instr);
    if (instr->next->op != 64) {
        /* The second instruction is wrong. Skip ahead. */
        goto fail279;
    }

    /*
     * Line emu/ops.tab(320):
     *   move X1=x Y1=y | move X2=x Y2=y | succ(Y1, Y2) => move_window2 X1 X2 Y1
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail265;
    }
    v0 = instr->a[0]; /* X1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail265;
    }
    v1 = instr->a[1]; /* Y1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail265;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail265;
    }
    v2 = instr->a[0]; /* X2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail265;
    }
    v3 = instr->a[1]; /* Y2 */
    /* Call predicate succ() */
    if (!succ(st, v1, v3)) {
      goto fail265;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 235;
    instr->arity = 3;
    instr->a[0] = v0; /* X1 */
    instr->a[1] = v2; /* X2 */
    instr->a[2] = v1; /* Y1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(342):
     *   move Y1=y X1=x | move Y2=y X2=x | succ(Y1, Y2) => move_src_window Y1 Y2 X1 X2
     */

  fail265:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail266;
    }
    v0 = instr->a[0]; /* Y1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail266;
    }
    v1 = instr->a[1]; /* X1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail266;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail266;
    }
    v2 = instr->a[0]; /* Y2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail266;
    }
    v3 = instr->a[1]; /* X2 */
    /* Call predicate succ() */
    if (!succ(st, v0, v2)) {
      goto fail266;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 239;
    instr->arity = 5;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v2; /* Y2 */
    instr->a[2] = v1; /* X1 */
    instr->a[3] = v3; /* X2 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(374):
     *   move SD=x D=x | move Src=cxy SDOther=x | equal(SD, SDOther) | distinct(D, Src) => move_shift Src SD D
     */

  fail266:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail267;
    }
    v0 = instr->a[0]; /* SD */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail267;
    }
    v1 = instr->a[1]; /* D */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail267;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8478) == 0) { /* c x y  */
      goto fail267;
    }
    v2 = instr->a[0]; /* Src */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail267;
    }
    v3 = instr->a[1]; /* SDOther */
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail267;
    }
    /* Call predicate distinct() */
    if (!distinct(st, v1, v2)) {
      goto fail267;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 245;
    instr->arity = 3;
    instr->a[0] = v2; /* Src */
    instr->a[1] = v0; /* SD */
    instr->a[2] = v1; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(386):
     *   move SD=x D=y | move Src=x SDOther=x | equal(SD, SDOther) | distinct(D, Src) => move_shift Src SD D
     */

  fail267:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail268;
    }
    v0 = instr->a[0]; /* SD */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail268;
    }
    v1 = instr->a[1]; /* D */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail268;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail268;
    }
    v2 = instr->a[0]; /* Src */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail268;
    }
    v3 = instr->a[1]; /* SDOther */
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail268;
    }
    /* Call predicate distinct() */
    if (!distinct(st, v1, v2)) {
      goto fail268;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 245;
    instr->arity = 3;
    instr->a[0] = v2; /* Src */
    instr->a[1] = v0; /* SD */
    instr->a[2] = v1; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(390):
     *   move SD=x==0 D=y | move Src=y SDOther | equal(SD, SDOther) | distinct(D, Src) => move_shift Src SD D
     */

  fail268:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail269;
    }
    /* Test value */
    if (instr->a[0].val != 0) {
      goto fail269;
    }
    v0 = instr->a[0]; /* SD */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail269;
    }
    v1 = instr->a[1]; /* D */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail269;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail269;
    }
    v2 = instr->a[0]; /* Src */
    v3 = instr->a[1]; /* SDOther */
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail269;
    }
    /* Call predicate distinct() */
    if (!distinct(st, v1, v2)) {
      goto fail269;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 245;
    instr->arity = 3;
    instr->a[0] = v2; /* Src */
    instr->a[1] = v0; /* SD */
    instr->a[2] = v1; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(400):
     *   move X1=x X2=x | move X3=x X4=x | independent_moves(X1, X2, X3, X4) => move2_par X1 X2 X3 X4
     */

  fail269:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail270;
    }
    v0 = instr->a[0]; /* X1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail270;
    }
    v1 = instr->a[1]; /* X2 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail270;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail270;
    }
    v2 = instr->a[0]; /* X3 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail270;
    }
    v3 = instr->a[1]; /* X4 */
    /* Call predicate independent_moves() */
    if (!independent_moves(st, v0, v1, v2, v3)) {
      goto fail270;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 246;
    instr->arity = 4;
    instr->a[0] = v0; /* X1 */
    instr->a[1] = v1; /* X2 */
    instr->a[2] = v2; /* X3 */
    instr->a[3] = v3; /* X4 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(406):
     *   move X1=x X2=x | move X3=x Y1=y | independent_moves(X1, X2, X3, Y1) => move2_par X1 X2 X3 Y1
     */

  fail270:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail271;
    }
    v0 = instr->a[0]; /* X1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail271;
    }
    v1 = instr->a[1]; /* X2 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail271;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail271;
    }
    v2 = instr->a[0]; /* X3 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail271;
    }
    v3 = instr->a[1]; /* Y1 */
    /* Call predicate independent_moves() */
    if (!independent_moves(st, v0, v1, v2, v3)) {
      goto fail271;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 246;
    instr->arity = 4;
    instr->a[0] = v0; /* X1 */
    instr->a[1] = v1; /* X2 */
    instr->a[2] = v2; /* X3 */
    instr->a[3] = v3; /* Y1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(408):
     *   move X3=x Y1=y | move X1=x X2=x | independent_moves(X3, Y1, X1, X2) => move2_par X1 X2 X3 Y1
     */

  fail271:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail272;
    }
    v0 = instr->a[0]; /* X3 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail272;
    }
    v1 = instr->a[1]; /* Y1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail272;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail272;
    }
    v2 = instr->a[0]; /* X1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail272;
    }
    v3 = instr->a[1]; /* X2 */
    /* Call predicate independent_moves() */
    if (!independent_moves(st, v0, v1, v2, v3)) {
      goto fail272;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 246;
    instr->arity = 4;
    instr->a[0] = v2; /* X1 */
    instr->a[1] = v3; /* X2 */
    instr->a[2] = v0; /* X3 */
    instr->a[3] = v1; /* Y1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(413):
     *   move Y1=y X1=x | move Y2=y X2=x => move2_par Y1 X1 Y2 X2
     */

  fail272:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail273;
    }
    v0 = instr->a[0]; /* Y1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail273;
    }
    v1 = instr->a[1]; /* X1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail273;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail273;
    }
    v2 = instr->a[0]; /* Y2 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail273;
    }
    v3 = instr->a[1]; /* X2 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 246;
    instr->arity = 4;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v1; /* X1 */
    instr->a[2] = v2; /* Y2 */
    instr->a[3] = v3; /* X2 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(419):
     *   move S1=y S2=x | move X1=x Y1=y | independent_moves(S1, S2, X1, Y1) => move2_par S1 S2 X1 Y1
     */

  fail273:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail274;
    }
    v0 = instr->a[0]; /* S1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail274;
    }
    v1 = instr->a[1]; /* S2 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail274;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail274;
    }
    v2 = instr->a[0]; /* X1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail274;
    }
    v3 = instr->a[1]; /* Y1 */
    /* Call predicate independent_moves() */
    if (!independent_moves(st, v0, v1, v2, v3)) {
      goto fail274;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 246;
    instr->arity = 4;
    instr->a[0] = v0; /* S1 */
    instr->a[1] = v1; /* S2 */
    instr->a[2] = v2; /* X1 */
    instr->a[3] = v3; /* Y1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(421):
     *   move X1=x Y1=y | move S1=y S2=x | independent_moves(S1, S2, X1, Y1) => move2_par S1 S2 X1 Y1
     */

  fail274:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail275;
    }
    v0 = instr->a[0]; /* X1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail275;
    }
    v1 = instr->a[1]; /* Y1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail275;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail275;
    }
    v2 = instr->a[0]; /* S1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail275;
    }
    v3 = instr->a[1]; /* S2 */
    /* Call predicate independent_moves() */
    if (!independent_moves(st, v2, v3, v0, v1)) {
      goto fail275;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 246;
    instr->arity = 4;
    instr->a[0] = v2; /* S1 */
    instr->a[1] = v3; /* S2 */
    instr->a[2] = v0; /* X1 */
    instr->a[3] = v1; /* Y1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(427):
     *   move Y1=y X1=x | move S1=x D1=x | independent_moves(Y1, X1, S1, D1) => move2_par Y1 X1 S1 D1
     */

  fail275:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail276;
    }
    v0 = instr->a[0]; /* Y1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail276;
    }
    v1 = instr->a[1]; /* X1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail276;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail276;
    }
    v2 = instr->a[0]; /* S1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail276;
    }
    v3 = instr->a[1]; /* D1 */
    /* Call predicate independent_moves() */
    if (!independent_moves(st, v0, v1, v2, v3)) {
      goto fail276;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 246;
    instr->arity = 4;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v1; /* X1 */
    instr->a[2] = v2; /* S1 */
    instr->a[3] = v3; /* D1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(429):
     *   move S1=x D1=x | move Y1=y X1=x | independent_moves(Y1, X1, S1, D1) => move2_par Y1 X1 S1 D1
     */

  fail276:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail277;
    }
    v0 = instr->a[0]; /* S1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail277;
    }
    v1 = instr->a[1]; /* D1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail277;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail277;
    }
    v2 = instr->a[0]; /* Y1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail277;
    }
    v3 = instr->a[1]; /* X1 */
    /* Call predicate independent_moves() */
    if (!independent_moves(st, v2, v3, v0, v1)) {
      goto fail277;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 246;
    instr->arity = 4;
    instr->a[0] = v2; /* Y1 */
    instr->a[1] = v3; /* X1 */
    instr->a[2] = v0; /* S1 */
    instr->a[3] = v1; /* D1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(435):
     *   move Y1=y Y2=y | move Y3=y Y4=y | independent_moves(Y1, Y2, Y3, Y4) => move2_par Y1 Y2 Y3 Y4
     */

  fail277:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail278;
    }
    v0 = instr->a[0]; /* Y1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail278;
    }
    v1 = instr->a[1]; /* Y2 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail278;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail278;
    }
    v2 = instr->a[0]; /* Y3 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail278;
    }
    v3 = instr->a[1]; /* Y4 */
    /* Call predicate independent_moves() */
    if (!independent_moves(st, v0, v1, v2, v3)) {
      goto fail278;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 246;
    instr->arity = 4;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v1; /* Y2 */
    instr->a[2] = v2; /* Y3 */
    instr->a[3] = v3; /* Y4 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(378):
     *   move SD=y D=x | move Src=x SDOther=y | equal(SD, SDOther) | distinct(D, Src) => move_shift Src SD D
     */

  fail278:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail279;
    }
    v0 = instr->a[0]; /* SD */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail279;
    }
    v1 = instr->a[1]; /* D */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail279;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail279;
    }
    v2 = instr->a[0]; /* Src */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail279;
    }
    v3 = instr->a[1]; /* SDOther */
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      goto fail279;
    }
    /* Call predicate distinct() */
    if (!distinct(st, v1, v2)) {
      goto fail279;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 245;
    instr->arity = 3;
    instr->a[0] = v2; /* Src */
    instr->a[1] = v0; /* SD */
    instr->a[2] = v1; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(382):
     *   move SD=y D=x | i_init SDOther | equal(SD, SDOther) => move_shift n SD D
     */

  fail279:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail280;
    }
    v0 = instr->a[0]; /* SD */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail280;
    }
    v1 = instr->a[1]; /* D */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 211) { /* i_init/1 */
      goto fail280;
    }
    v2 = instr->a[0]; /* SDOther */
    /* Call predicate equal() */
    if (!equal(st, v0, v2)) {
      goto fail280;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 245;
    instr->arity = 3;
    /* Store value n=0 */
    instr->a[0].type = TAG_n;
    instr->a[0].val = 0;
    instr->a[1] = v0; /* SD */
    instr->a[2] = v1; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(634):
     *   move S x==0 | return => move_return S
     */

  fail280:
    instr = first;
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail281;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail281;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 19) { /* return/0 */
      goto fail281;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 273;
    instr->arity = 1;
    instr->a[0] = v0; /* S */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(638):
     *   move S x==0 | deallocate D | return => move_deallocate_return S D
     */

  fail281:
    instr = first;
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail282;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail282;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 18) { /* deallocate/1 */
      goto fail282;
    }
    v1 = instr->a[0]; /* D */
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 19) { /* return/0 */
      goto fail282;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 274;
    instr->arity = 2;
    instr->a[0] = v0; /* S */
    instr->a[1] = v1; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(934):
     *   move S=c x==0 | call_ext _Ar=u Func=u$is_not_bif => i_move_call_ext S Func
     */

  fail282:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8454) == 0) { /* c  */
      goto fail283;
    }
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail283;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail283;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 7) { /* call_ext/2 */
      goto fail283;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail283;
    }
    /* Is variable Func not a BIF? */
    {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;

      /*
       * In debug build, the type must be 'u'.
       */
      TR_REQUIRE(instr->a[1].type == TAG_u);
      if (instr->a[1].type != TAG_u) {
        goto fail283;
      } else if (i < st->beam.imports.count) {
        BeamFile_ImportEntry *import;

        if (st->bif_imports[i]) {
          goto fail283;
        }

        /* erlang:apply/2,3 are strange. They exist as (dummy) BIFs
         * so that they are included in the export table before
         * the erlang module is loaded. They also exist in the
         * erlang module as functions. When used in code, a special
         * Beam instruction is used.
         *
         * Below we recognize erlang:apply/2,3 as special. This is
         * necessary because after setting a trace pattern on
         * them, you can no longer see from the export entry that
         * they are special. */
        import = &st->beam.imports.entries[i];

        if (import->module == am_erlang) {
          if (import->function == am_apply) {
            if (import->arity == 2 || import->arity == 3) {
              goto fail283;
            }
          }
        }
      }
    }
    v2 = instr->a[1]; /* Func */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 329;
    instr->arity = 2;
    instr->a[0] = v0; /* S */
    instr->a[1] = v2; /* Func */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(936):
     *   move S=c x==0 | call_ext_last _Ar=u Func=u$is_not_bif D => i_move_call_ext_last Func D S
     */

  fail283:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8454) == 0) { /* c  */
      goto fail284;
    }
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail284;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail284;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 8) { /* call_ext_last/3 */
      goto fail284;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail284;
    }
    /* Is variable Func not a BIF? */
    {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;

      /*
       * In debug build, the type must be 'u'.
       */
      TR_REQUIRE(instr->a[1].type == TAG_u);
      if (instr->a[1].type != TAG_u) {
        goto fail284;
      } else if (i < st->beam.imports.count) {
        BeamFile_ImportEntry *import;

        if (st->bif_imports[i]) {
          goto fail284;
        }

        /* erlang:apply/2,3 are strange. They exist as (dummy) BIFs
         * so that they are included in the export table before
         * the erlang module is loaded. They also exist in the
         * erlang module as functions. When used in code, a special
         * Beam instruction is used.
         *
         * Below we recognize erlang:apply/2,3 as special. This is
         * necessary because after setting a trace pattern on
         * them, you can no longer see from the export entry that
         * they are special. */
        import = &st->beam.imports.entries[i];

        if (import->module == am_erlang) {
          if (import->function == am_apply) {
            if (import->arity == 2 || import->arity == 3) {
              goto fail284;
            }
          }
        }
      }
    }
    v2 = instr->a[1]; /* Func */
    v3 = instr->a[2]; /* D */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 330;
    instr->arity = 3;
    instr->a[0] = v2; /* Func */
    instr->a[1] = v3; /* D */
    instr->a[2] = v0; /* S */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(938):
     *   move S=c x==0 | call_ext_only _Ar=u Func=u$is_not_bif => i_move_call_ext_only Func S
     */

  fail284:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8454) == 0) { /* c  */
      goto fail285;
    }
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail285;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail285;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 78) { /* call_ext_only/2 */
      goto fail285;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 1) == 0) { /* u  */
      goto fail285;
    }
    /* Is variable Func not a BIF? */
    {
      Uint i; TR_REQUIRE(instr->a[1].type == TAG_u && instr->a[1].val >= 0); i = (Uint)instr->a[1].val;

      /*
       * In debug build, the type must be 'u'.
       */
      TR_REQUIRE(instr->a[1].type == TAG_u);
      if (instr->a[1].type != TAG_u) {
        goto fail285;
      } else if (i < st->beam.imports.count) {
        BeamFile_ImportEntry *import;

        if (st->bif_imports[i]) {
          goto fail285;
        }

        /* erlang:apply/2,3 are strange. They exist as (dummy) BIFs
         * so that they are included in the export table before
         * the erlang module is loaded. They also exist in the
         * erlang module as functions. When used in code, a special
         * Beam instruction is used.
         *
         * Below we recognize erlang:apply/2,3 as special. This is
         * necessary because after setting a trace pattern on
         * them, you can no longer see from the export entry that
         * they are special. */
        import = &st->beam.imports.entries[i];

        if (import->module == am_erlang) {
          if (import->function == am_apply) {
            if (import->arity == 2 || import->arity == 3) {
              goto fail285;
            }
          }
        }
      }
    }
    v2 = instr->a[1]; /* Func */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 331;
    instr->arity = 2;
    instr->a[0] = v2; /* Func */
    instr->a[1] = v0; /* S */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1033):
     *   move S=cxy x==0 | call _Ar P=f => move_call S P
     */

  fail285:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8478) == 0) { /* c x y  */
      goto fail286;
    }
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail286;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail286;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 4) { /* call/2 */
      goto fail286;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      goto fail286;
    }
    v2 = instr->a[1]; /* P */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 320;
    instr->arity = 2;
    instr->a[0] = v0; /* S */
    instr->a[1] = v2; /* P */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1038):
     *   move S x==0 | call_last _Ar P=f D => move_call_last S P D
     */

  fail286:
    instr = first;
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail287;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail287;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 5) { /* call_last/3 */
      goto fail287;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      goto fail287;
    }
    v2 = instr->a[1]; /* P */
    v3 = instr->a[2]; /* D */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 321;
    instr->arity = 3;
    instr->a[0] = v0; /* S */
    instr->a[1] = v2; /* P */
    instr->a[2] = v3; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1043):
     *   move S=cx x==0 | call_only _Ar P=f => move_call_only S P
     */

  fail287:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8462) == 0) { /* c x  */
      goto fail288;
    }
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail288;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      goto fail288;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 6) { /* call_only/2 */
      goto fail288;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      goto fail288;
    }
    v2 = instr->a[1]; /* P */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 322;
    instr->arity = 2;
    instr->a[0] = v0; /* S */
    instr->a[1] = v2; /* P */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1589):
     *   move C=aiq _X=x==1 => move_x1 C
     */

  fail288:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8198) == 0) { /* a i q  */
      goto fail289;
    }
    v0 = instr->a[0]; /* C */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail289;
    }
    /* Test value */
    if (instr->a[1].val != 1) {
      goto fail289;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 408;
    instr->arity = 1;
    instr->a[0] = v0; /* C */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1590):
     *   move C=aiq _X=x==2 => move_x2 C
     */

  fail289:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8198) == 0) { /* a i q  */
      goto fail290;
    }
    v0 = instr->a[0]; /* C */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail290;
    }
    /* Test value */
    if (instr->a[1].val != 2) {
      goto fail290;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 409;
    instr->arity = 1;
    instr->a[0] = v0; /* C */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1592):
     *   move n D=y => i_init D
     */

  fail290:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 256) == 0) { /* n  */
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      return TE_FAIL;
    }
    v0 = instr->a[1]; /* D */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 211;
    instr->arity = 1;
    instr->a[0] = v0; /* D */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 246: /* move2_par/4 */

    /*
     * Skip 2 rules unless the second instruction is move/2.
     */

    /*
     * Note that the caller of transform_engine() guarantees that
     * there is always a second instruction available.
     */
    TR_REQUIRE(instr);
    if (instr->next->op != 64) {
        /* The second instruction is wrong. Skip ahead. */
        goto fail294;
    }

    /*
     * Line emu/ops.tab(440):
     *   move2_par Y1=y X1=x Y2=y X2=x | move Y3=y X3=x => move3 Y1 X1 Y2 X2 Y3 X3
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail293;
    }
    v0 = instr->a[0]; /* Y1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail293;
    }
    v1 = instr->a[1]; /* X1 */
    /* Test type */
    if (((1 << instr->a[2].type) & 16) == 0) { /* y  */
      goto fail293;
    }
    v2 = instr->a[2]; /* Y2 */
    /* Test type */
    if (((1 << instr->a[3].type) & 8) == 0) { /* x  */
      goto fail293;
    }
    v3 = instr->a[3]; /* X2 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail293;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail293;
    }
    v4 = instr->a[0]; /* Y3 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail293;
    }
    v5 = instr->a[1]; /* X3 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 247;
    instr->arity = 6;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v1; /* X1 */
    instr->a[2] = v2; /* Y2 */
    instr->a[3] = v3; /* X2 */
    instr->a[4] = v4; /* Y3 */
    instr->a[5] = v5; /* X3 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(441):
     *   move2_par X1=x X2=x X3=x X4=x | move X5=x X6=x => move3 X1 X2 X3 X4 X5 X6
     */

  fail293:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* X1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* X2 */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* X3 */
    /* Test type */
    if (((1 << instr->a[3].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v3 = instr->a[3]; /* X4 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v4 = instr->a[0]; /* X5 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v5 = instr->a[1]; /* X6 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 247;
    instr->arity = 6;
    instr->a[0] = v0; /* X1 */
    instr->a[1] = v1; /* X2 */
    instr->a[2] = v2; /* X3 */
    instr->a[3] = v3; /* X4 */
    instr->a[4] = v4; /* X5 */
    instr->a[5] = v5; /* X6 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;
  fail294:
    instr = first;
/* Fail transformation */
return TE_FAIL;


    case 239: /* move_src_window/4 */

    /*
     * Skip 3 rules unless the second instruction is move/2.
     */

    /*
     * Note that the caller of transform_engine() guarantees that
     * there is always a second instruction available.
     */
    TR_REQUIRE(instr);
    if (instr->next->op != 64) {
        /* The second instruction is wrong. Skip ahead. */
        goto fail299;
    }

    /*
     * Line emu/ops.tab(345):
     *   move_src_window Y1 Y2 X1 X2 | move Y3=y X3=x | succ(Y2, Y3) => move_src_window Y1 Y3 X1 X2 X3
     */

    v0 = instr->a[0]; /* Y1 */
    v1 = instr->a[1]; /* Y2 */
    v2 = instr->a[2]; /* X1 */
    v3 = instr->a[3]; /* X2 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail297;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail297;
    }
    v4 = instr->a[0]; /* Y3 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail297;
    }
    v5 = instr->a[1]; /* X3 */
    /* Call predicate succ() */
    if (!succ(st, v1, v4)) {
      goto fail297;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 240;
    instr->arity = 5;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v4; /* Y3 */
    instr->a[2] = v2; /* X1 */
    instr->a[3] = v3; /* X2 */
    instr->a[4] = v5; /* X3 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(347):
     *   move_src_window Y1 _Y2 X1 X2 | move Y3=y X3=x | move Y4=y X4=x | succ(Y3, Y4) => move_src_window2 Y1 X1 X2 | move_src_window Y3 Y4 X3 X4
     */

  fail297:
    instr = first;
    v0 = instr->a[0]; /* Y1 */
    v2 = instr->a[2]; /* X1 */
    v3 = instr->a[3]; /* X2 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail298;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail298;
    }
    v4 = instr->a[0]; /* Y3 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail298;
    }
    v5 = instr->a[1]; /* X3 */
    /* Advance to next instruction */
    instr = instr->next;
    if (instr == NULL) return TE_SHORT_WINDOW;
    if (instr->op != 64) { /* move/2 */
      goto fail298;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail298;
    }
    v6 = instr->a[0]; /* Y4 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail298;
    }
    v7 = instr->a[1]; /* X4 */
    /* Call predicate succ() */
    if (!succ(st, v4, v6)) {
      goto fail298;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 239;
    instr->arity = 5;
    instr->a[0] = v4; /* Y3 */
    instr->a[1] = v6; /* Y4 */
    instr->a[2] = v5; /* X3 */
    instr->a[3] = v7; /* X4 */
    /* Create instruction: move_src_window2/3 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 241;
      instr->arity = 3;
    }
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v2; /* X1 */
    instr->a[2] = v3; /* X2 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(349):
     *   move_src_window Y1 Y2 X1 X2 | move Y3=y X3=x => move3 Y1 X1 Y2 X2 Y3 X3
     */

  fail298:
    instr = first;
    v0 = instr->a[0]; /* Y1 */
    v1 = instr->a[1]; /* Y2 */
    v2 = instr->a[2]; /* X1 */
    v3 = instr->a[3]; /* X2 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail299;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail299;
    }
    v4 = instr->a[0]; /* Y3 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail299;
    }
    v5 = instr->a[1]; /* X3 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 247;
    instr->arity = 6;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v2; /* X1 */
    instr->a[2] = v1; /* Y2 */
    instr->a[3] = v3; /* X2 */
    instr->a[4] = v4; /* Y3 */
    instr->a[5] = v5; /* X3 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(354):
     *   move_src_window Y1 y X1 X2 => move_src_window2 Y1 X1 X2
     */

  fail299:
    instr = first;
    v0 = instr->a[0]; /* Y1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      return TE_FAIL;
    }
    v1 = instr->a[2]; /* X1 */
    v2 = instr->a[3]; /* X2 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 241;
    instr->arity = 3;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v1; /* X1 */
    instr->a[2] = v2; /* X2 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 240: /* move_src_window/5 */

    /*
     * Line emu/ops.tab(352):
     *   move_src_window Y1 Y3 X1 X2 X3 | move Y4=y X4=x | succ(Y3, Y4) => move_src_window4 Y1 X1 X2 X3 X4
     */

    v0 = instr->a[0]; /* Y1 */
    v1 = instr->a[1]; /* Y3 */
    v2 = instr->a[2]; /* X1 */
    v3 = instr->a[3]; /* X2 */
    v4 = instr->a[4]; /* X3 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      goto fail301;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail301;
    }
    v5 = instr->a[0]; /* Y4 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail301;
    }
    v6 = instr->a[1]; /* X4 */
    /* Call predicate succ() */
    if (!succ(st, v1, v5)) {
      goto fail301;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 243;
    instr->arity = 5;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v2; /* X1 */
    instr->a[2] = v3; /* X2 */
    instr->a[3] = v4; /* X3 */
    instr->a[4] = v6; /* X4 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(355):
     *   move_src_window Y1 y X1 X2 X3 => move_src_window3 Y1 X1 X2 X3
     */

  fail301:
    instr = first;
    v0 = instr->a[0]; /* Y1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      return TE_FAIL;
    }
    v1 = instr->a[2]; /* X1 */
    v2 = instr->a[3]; /* X2 */
    v3 = instr->a[4]; /* X3 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 242;
    instr->arity = 4;
    instr->a[0] = v0; /* Y1 */
    instr->a[1] = v1; /* X1 */
    instr->a[2] = v2; /* X2 */
    instr->a[3] = v3; /* X3 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 235: /* move_window2/3 */

    /*
     * Line emu/ops.tab(323):
     *   move_window2 X1 X2 Y1 | move X3=x Y3=y | is_offset(Y1, Y3, 2) => move_window3 X1 X2 X3 Y1
     */

    v0 = instr->a[0]; /* X1 */
    v1 = instr->a[1]; /* X2 */
    v2 = instr->a[2]; /* Y1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v3 = instr->a[0]; /* X3 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      return TE_FAIL;
    }
    v4 = instr->a[1]; /* Y3 */
    /* Call predicate is_offset() */
    if (!is_offset(st, v2, v4, 2)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 236;
    instr->arity = 4;
    instr->a[0] = v0; /* X1 */
    instr->a[1] = v1; /* X2 */
    instr->a[2] = v3; /* X3 */
    instr->a[3] = v2; /* Y1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 236: /* move_window3/4 */

    /*
     * Line emu/ops.tab(326):
     *   move_window3 X1 X2 X3 Y1 | move X4=x Y4=y | is_offset(Y1, Y4, 3) => move_window4 X1 X2 X3 X4 Y1
     */

    v0 = instr->a[0]; /* X1 */
    v1 = instr->a[1]; /* X2 */
    v2 = instr->a[2]; /* X3 */
    v3 = instr->a[3]; /* Y1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v4 = instr->a[0]; /* X4 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      return TE_FAIL;
    }
    v5 = instr->a[1]; /* Y4 */
    /* Call predicate is_offset() */
    if (!is_offset(st, v3, v5, 3)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 237;
    instr->arity = 5;
    instr->a[0] = v0; /* X1 */
    instr->a[1] = v1; /* X2 */
    instr->a[2] = v2; /* X3 */
    instr->a[3] = v4; /* X4 */
    instr->a[4] = v3; /* Y1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 237: /* move_window4/5 */

    /*
     * Line emu/ops.tab(329):
     *   move_window4 X1 X2 X3 X4 Y1=y | move X5=x Y5=y | is_offset(Y1, Y5, 4) => move_window5 X1 X2 X3 X4 X5 Y1
     */

    v0 = instr->a[0]; /* X1 */
    v1 = instr->a[1]; /* X2 */
    v2 = instr->a[2]; /* X3 */
    v3 = instr->a[3]; /* X4 */
    /* Test type */
    if (((1 << instr->a[4].type) & 16) == 0) { /* y  */
      return TE_FAIL;
    }
    v4 = instr->a[4]; /* Y1 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 64) { /* move/2 */
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v5 = instr->a[0]; /* X5 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      return TE_FAIL;
    }
    v6 = instr->a[1]; /* Y5 */
    /* Call predicate is_offset() */
    if (!is_offset(st, v4, v6, 4)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 238;
    instr->arity = 6;
    instr->a[0] = v0; /* X1 */
    instr->a[1] = v1; /* X2 */
    instr->a[2] = v2; /* X3 */
    instr->a[3] = v3; /* X4 */
    instr->a[4] = v5; /* X5 */
    instr->a[5] = v4; /* Y1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 382: /* new_map/3 */
      return TE_UNSUPPORTED;

    case 69: /* put_list/3 */

    /*
     * Line emu/ops.tab(578):
     *   put_list Const=c n Dst => move Const x | put_list x n Dst
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8454) == 0) { /* c  */
      goto fail307;
    }
    v0 = instr->a[0]; /* Const */
    /* Test type */
    if (((1 << instr->a[1].type) & 256) == 0) { /* n  */
      goto fail307;
    }
    v1 = instr->a[2]; /* Dst */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 69;
    instr->arity = 3;
    /* Store value x=1023 */
    instr->a[0].type = TAG_x;
    instr->a[0].val = 1023;
    /* Store value n=0 */
    instr->a[1].type = TAG_n;
    instr->a[1].val = 0;
    instr->a[2] = v1; /* Dst */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* Const */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(580):
     *   put_list Head Tail=x Dst | equal(Tail, Dst) => update_list Head Dst
     */

  fail307:
    instr = first;
    v0 = instr->a[0]; /* Head */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Tail */
    v2 = instr->a[2]; /* Dst */
    /* Call predicate equal() */
    if (!equal(st, v1, v2)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 264;
    instr->arity = 2;
    instr->a[0] = v0; /* Head */
    instr->a[1] = v2; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 154: /* put_map_assoc/5 */

    /*
     * Line emu/ops.tab(1368):
     *   put_map_assoc _Fail Map Dst Live Size Rest=* => i_put_map_assoc Map Dst Live Size Rest
     */

    v1 = instr->a[1]; /* Map */
    v2 = instr->a[2]; /* Dst */
    v3 = instr->a[3]; /* Live */
    v4 = instr->a[4]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 5;
    rest_args = &instr->a[5];
    /* This rule always succeeds */
    keep = instr = instr->next;
    /* Create instruction: i_put_map_assoc/4 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 379;
      instr->arity = 4;
    }
    instr->a[0] = v1; /* Map */
    instr->a[1] = v2; /* Dst */
    instr->a[2] = v3; /* Live */
    instr->a[3] = v4; /* Size */
    /* Store dynamic arguments (Rest) */
    TR_REQUIRE(instr->a == instr->def_args);
    instr->arity = instr->arity + num_rest_args;
    instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));
    if (!instr->a) return TE_NO_MEMORY;
    memcpy(instr->a, instr->def_args, 4 * sizeof(BeamOpArg));
    memcpy(instr->a+4, rest_args, num_rest_args*sizeof(BeamOpArg));
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 155: /* put_map_exact/5 */

    /*
     * Line emu/ops.tab(1378):
     *   put_map_exact F Map Dst Live Size Rest=* | map_key_sort(Size, Rest) => sorted_put_map_exact F Map Dst Live Size Rest
     */

    v0 = instr->a[0]; /* F */
    v1 = instr->a[1]; /* Map */
    v2 = instr->a[2]; /* Dst */
    v3 = instr->a[3]; /* Live */
    v4 = instr->a[4]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 5;
    rest_args = &instr->a[5];
    /* Call predicate map_key_sort() */
    if (!map_key_sort(st, v4, rest_args)) {
      return TE_FAIL;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* Create instruction: sorted_put_map_exact/5 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 381;
      instr->arity = 5;
    }
    instr->a[0] = v0; /* F */
    instr->a[1] = v1; /* Map */
    instr->a[2] = v2; /* Dst */
    instr->a[3] = v3; /* Live */
    instr->a[4] = v4; /* Size */
    /* Store dynamic arguments (Rest) */
    TR_REQUIRE(instr->a == instr->def_args);
    instr->arity = instr->arity + num_rest_args;
    instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));
    if (!instr->a) return TE_NO_MEMORY;
    memcpy(instr->a, instr->def_args, 5 * sizeof(BeamOpArg));
    memcpy(instr->a+5, rest_args, num_rest_args*sizeof(BeamOpArg));
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 189: /* put_record/6 */
      return TE_UNSUPPORTED;

    case 108: /* raise/2 */

    /*
     * Line emu/ops.tab(285):
     *   raise x==2 x==1 => i_raise
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail314;
    }
    /* Test value */
    if (instr->a[0].val != 2) {
      goto fail314;
    }
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      goto fail314;
    }
    /* Test value */
    if (instr->a[1].val != 1) {
      goto fail314;
    }
    /* Rename instruction keeping the arguments */
    instr->op = 230;
    instr->arity = 0;
    return TE_OK;

    /*
     * Line emu/ops.tab(286):
     *   raise Trace=y Value=y => move Trace x=2 | move Value x=1 | i_raise
     */

  fail314:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      goto fail315;
    }
    v0 = instr->a[0]; /* Trace */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail315;
    }
    v1 = instr->a[1]; /* Value */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 230;
    instr->arity = 0;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Value */
    /* Store value x=1 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* Trace */
    /* Store value x=2 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 2;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(287):
     *   raise Trace Value => move Trace x | move Value x=1 | move x x=2 | i_raise
     */

  fail315:
    instr = first;
    v0 = instr->a[0]; /* Trace */
    v1 = instr->a[1]; /* Value */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 230;
    instr->arity = 0;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    /* Store value x=1023 */
    instr->a[0].type = TAG_x;
    instr->a[0].val = 1023;
    /* Store value x=2 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 2;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Value */
    /* Store value x=1 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1;
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v0; /* Trace */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 60: /* select_tuple_arity/3 */

    /*
     * Line emu/ops.tab(199):
     *   select_tuple_arity S=d Fail=f Size=u Rest=* => select_tuple_arity(S, Fail, Size, Rest)
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 24) == 0) { /* d  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Fail */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call generator select_tuple_arity() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = select_tuple_arity(st, v0, v1, v2, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        return TE_FAIL;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 59: /* select_val/3 */

    /*
     * Line emu/ops.tab(160):
     *   select_val S=aiq Fail=f Size=u Rest=* => const_select_val(S, Fail, Size, Rest)
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8198) == 0) { /* a i q  */
      goto fail318;
    }
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      goto fail318;
    }
    v1 = instr->a[1]; /* Fail */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail318;
    }
    v2 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call generator const_select_val() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = const_select_val(st, v0, v1, v2, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail318;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(163):
     *   select_val S=s Fail=f Size=u Rest=* | use_jump_tab(Size, Rest, 2) => jump_tab(S, Fail, Size, Rest)
     */

  fail318:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8478) == 0) { /* s  */
      goto fail319;
    }
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      goto fail319;
    }
    v1 = instr->a[1]; /* Fail */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail319;
    }
    v2 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call predicate use_jump_tab() */
    if (!use_jump_tab(st, v2, rest_args, 2)) {
      goto fail319;
    }
    /* Call generator jump_tab() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = jump_tab(st, v0, v1, v2, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail319;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(176):
     *   select_val S=s Fail=f Size=u Rest=* | mixed_types(Size, Rest) => split_values(S, Fail, Fail, Size, Rest)
     */

  fail319:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8478) == 0) { /* s  */
      goto fail320;
    }
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      goto fail320;
    }
    v1 = instr->a[1]; /* Fail */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail320;
    }
    v2 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call predicate mixed_types() */
    if (!mixed_types(st, v2, rest_args)) {
      goto fail320;
    }
    /* Call generator split_values() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = split_values(st, v0, v1, v1, v2, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail320;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(189):
     *   select_val S=s Fail=f Size=u Rest=* | floats_or_bignums(Size, Rest) => select_literals(S, Fail, Size, Rest)
     */

  fail320:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8478) == 0) { /* s  */
      goto fail321;
    }
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      goto fail321;
    }
    v1 = instr->a[1]; /* Fail */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      goto fail321;
    }
    v2 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call predicate floats_or_bignums() */
    if (!floats_or_bignums(st, v2, rest_args)) {
      goto fail321;
    }
    /* Call generator select_literals() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = select_literals(st, v0, v1, v2, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        goto fail321;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(192):
     *   select_val S=d Fail=f Size=u Rest=* | fixed_size_values(Size, Rest) => select_val(S, Fail, Size, Rest)
     */

  fail321:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 24) == 0) { /* d  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* S */
    /* Test type */
    if (((1 << instr->a[1].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Fail */
    /* Test type */
    if (((1 << instr->a[2].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    v2 = instr->a[2]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 3;
    rest_args = &instr->a[3];
    /* Call predicate fixed_size_values() */
    if (!fixed_size_values(st, v2, rest_args)) {
      return TE_FAIL;
    }
    /* Call generator select_val() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = select_val(st, v0, v1, v2, rest_args);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        return TE_FAIL;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 380: /* sorted_put_map_assoc/4 */

    /*
     * Line emu/ops.tab(1381):
     *   sorted_put_map_assoc Map Dst Live Size Rest=* | is_empty_map(Map) => new_map Dst Live Size Rest
     */

    v0 = instr->a[0]; /* Map */
    v1 = instr->a[1]; /* Dst */
    v2 = instr->a[2]; /* Live */
    v3 = instr->a[3]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 4;
    rest_args = &instr->a[4];
    /* Call predicate is_empty_map() */
    if (!is_empty_map(st, v0)) {
      goto fail323;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* Create instruction: new_map/3 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 382;
      instr->arity = 3;
    }
    instr->a[0] = v1; /* Dst */
    instr->a[1] = v2; /* Live */
    instr->a[2] = v3; /* Size */
    /* Store dynamic arguments (Rest) */
    TR_REQUIRE(instr->a == instr->def_args);
    instr->arity = instr->arity + num_rest_args;
    instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));
    if (!instr->a) return TE_NO_MEMORY;
    memcpy(instr->a, instr->def_args, 3 * sizeof(BeamOpArg));
    memcpy(instr->a+3, rest_args, num_rest_args*sizeof(BeamOpArg));
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1383):
     *   sorted_put_map_assoc Src=xyc Dst Live Size Rest=* => update_map_assoc Src Dst Live Size Rest
     */

  fail323:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8478) == 0) { /* x y c  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Src */
    v1 = instr->a[1]; /* Dst */
    v2 = instr->a[2]; /* Live */
    v3 = instr->a[3]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 4;
    rest_args = &instr->a[4];
    /* This rule succeeds */
    keep = instr = instr->next;
    /* Create instruction: update_map_assoc/4 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 384;
      instr->arity = 4;
    }
    instr->a[0] = v0; /* Src */
    instr->a[1] = v1; /* Dst */
    instr->a[2] = v2; /* Live */
    instr->a[3] = v3; /* Size */
    /* Store dynamic arguments (Rest) */
    TR_REQUIRE(instr->a == instr->def_args);
    instr->arity = instr->arity + num_rest_args;
    instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));
    if (!instr->a) return TE_NO_MEMORY;
    memcpy(instr->a, instr->def_args, 4 * sizeof(BeamOpArg));
    memcpy(instr->a+4, rest_args, num_rest_args*sizeof(BeamOpArg));
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 381: /* sorted_put_map_exact/5 */

    /*
     * Line emu/ops.tab(1386):
     *   sorted_put_map_exact Fail Src=xy Dst Live Size Rest=* => update_map_exact Src Fail Dst Live Size Rest
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 24) == 0) { /* x y  */
      goto fail325;
    }
    v1 = instr->a[1]; /* Src */
    v2 = instr->a[2]; /* Dst */
    v3 = instr->a[3]; /* Live */
    v4 = instr->a[4]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 5;
    rest_args = &instr->a[5];
    /* This rule succeeds */
    keep = instr = instr->next;
    /* Create instruction: update_map_exact/5 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 385;
      instr->arity = 5;
    }
    instr->a[0] = v1; /* Src */
    instr->a[1] = v0; /* Fail */
    instr->a[2] = v2; /* Dst */
    instr->a[3] = v3; /* Live */
    instr->a[4] = v4; /* Size */
    /* Store dynamic arguments (Rest) */
    TR_REQUIRE(instr->a == instr->def_args);
    instr->arity = instr->arity + num_rest_args;
    instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));
    if (!instr->a) return TE_NO_MEMORY;
    memcpy(instr->a, instr->def_args, 5 * sizeof(BeamOpArg));
    memcpy(instr->a+5, rest_args, num_rest_args*sizeof(BeamOpArg));
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(1390):
     *   sorted_put_map_exact Fail Src Dst Live Size Rest=* => move Src x | update_map_exact x Fail Dst Live Size Rest
     */

  fail325:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Src */
    v2 = instr->a[2]; /* Dst */
    v3 = instr->a[3]; /* Live */
    v4 = instr->a[4]; /* Size */
    /* Store dynamic arguments (Rest) */
    num_rest_args = instr->arity - 5;
    rest_args = &instr->a[5];
    /* This rule always succeeds */
    keep = instr = instr->next;
    /* Create instruction: update_map_exact/5 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 385;
      instr->arity = 5;
    }
    /* Store value x=1023 */
    instr->a[0].type = TAG_x;
    instr->a[0].val = 1023;
    instr->a[1] = v0; /* Fail */
    instr->a[2] = v2; /* Dst */
    instr->a[3] = v3; /* Live */
    instr->a[4] = v4; /* Size */
    /* Store dynamic arguments (Rest) */
    TR_REQUIRE(instr->a == instr->def_args);
    instr->arity = instr->arity + num_rest_args;
    instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));
    if (!instr->a) return TE_NO_MEMORY;
    memcpy(instr->a, instr->def_args, 5 * sizeof(BeamOpArg));
    memcpy(instr->a+5, rest_args, num_rest_args*sizeof(BeamOpArg));
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Src */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 169: /* swap/2 */

    /*
     * Line emu/ops.tab(361):
     *   swap R1=x R2=y => swap R2 R1
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      goto fail327;
    }
    v0 = instr->a[0]; /* R1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 16) == 0) { /* y  */
      goto fail327;
    }
    v1 = instr->a[1]; /* R2 */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 169;
    instr->arity = 2;
    instr->a[0] = v1; /* R2 */
    instr->a[1] = v0; /* R1 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(366):
     *   swap R1=x R2=x | swap R3=x R1Other | equal(R1, R1Other) => swap2 R1 R2 R3
     */

  fail327:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* R1 */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* R2 */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 169) { /* swap/2 */
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v2 = instr->a[0]; /* R3 */
    v3 = instr->a[1]; /* R1Other */
    /* Call predicate equal() */
    if (!equal(st, v0, v3)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 244;
    instr->arity = 3;
    instr->a[0] = v0; /* R1 */
    instr->a[1] = v1; /* R2 */
    instr->a[2] = v2; /* R3 */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 232: /* system_limit/1 */

    /*
     * Line emu/ops.tab(297):
     *   system_limit p => system_limit_body
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 512) == 0) { /* p  */
      goto fail329;
    }
    /* Rename instruction keeping the arguments */
    instr->op = 233;
    instr->arity = 0;
    return TE_OK;

    /*
     * Line emu/ops.tab(298):
     *   system_limit Fail=f => jump Fail
     */

  fail329:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 58: /* test_arity/3 */

    /*
     * Line emu/ops.tab(684):
     *   test_arity Fail Literal=q Arity => move Literal x | test_arity Fail x Arity
     */

    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8192) == 0) { /* q  */
      goto fail331;
    }
    v1 = instr->a[1]; /* Literal */
    v2 = instr->a[2]; /* Arity */
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 58;
    instr->arity = 3;
    instr->a[0] = v0; /* Fail */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    instr->a[2] = v2; /* Arity */
    /* Create instruction: move/2 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 64;
      instr->arity = 2;
    }
    instr->a[0] = v1; /* Literal */
    /* Store value x=1023 */
    instr->a[1].type = TAG_x;
    instr->a[1].val = 1023;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(685):
     *   test_arity Fail=f c _Arity => jump Fail
     */

  fail331:
    instr = first;
    /* Test type */
    if (((1 << instr->a[0].type) & 32) == 0) { /* f  */
      goto fail332;
    }
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8454) == 0) { /* c  */
      goto fail332;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 61;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    /*
     * Line emu/ops.tab(688):
     *   test_arity Fail Tuple=x Arity | get_tuple_element Tuple2 Pos Dst=x | equal(Tuple, Tuple2) => test_arity_get_tuple_element Fail Tuple Arity Pos Dst
     */

  fail332:
    instr = first;
    v0 = instr->a[0]; /* Fail */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v1 = instr->a[1]; /* Tuple */
    v2 = instr->a[2]; /* Arity */
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 66) { /* get_tuple_element/3 */
      return TE_FAIL;
    }
    v3 = instr->a[0]; /* Tuple2 */
    v4 = instr->a[1]; /* Pos */
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    v5 = instr->a[2]; /* Dst */
    /* Call predicate equal() */
    if (!equal(st, v1, v3)) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 283;
    instr->arity = 5;
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v1; /* Tuple */
    instr->a[2] = v2; /* Arity */
    instr->a[3] = v4; /* Pos */
    instr->a[4] = v5; /* Dst */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 16: /* test_heap/2 */

    /*
     * Line emu/ops.tab(658):
     *   test_heap Need u==1 | put_list Y=y x==0 x==0 => test_heap_1_put_list Need Y
     */

    v0 = instr->a[0]; /* Need */
    /* Test type */
    if (((1 << instr->a[1].type) & 1) == 0) { /* u  */
      return TE_FAIL;
    }
    /* Test value */
    if (instr->a[1].val != 1) {
      return TE_FAIL;
    }
    /* Advance to next instruction */
    instr = instr->next;
    TR_REQUIRE(instr);
    if (instr->op != 69) { /* put_list/3 */
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[0].type) & 16) == 0) { /* y  */
      return TE_FAIL;
    }
    v1 = instr->a[0]; /* Y */
    /* Test type */
    if (((1 << instr->a[1].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    /* Test value */
    if (instr->a[1].val != 0) {
      return TE_FAIL;
    }
    /* Test type */
    if (((1 << instr->a[2].type) & 8) == 0) { /* x  */
      return TE_FAIL;
    }
    /* Test value */
    if (instr->a[2].val != 0) {
      return TE_FAIL;
    }
    /* This rule succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 281;
    instr->arity = 2;
    instr->a[0] = v0; /* Need */
    instr->a[1] = v1; /* Y */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 136: /* trim/2 */

    /*
     * Line emu/ops.tab(134):
     *   trim N _Remaining => i_trim N
     */

    v0 = instr->a[0]; /* N */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 213;
    instr->arity = 1;
    instr->a[0] = v0; /* N */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 104: /* try/2 */

    /*
     * Line emu/ops.tab(233):
     *   try Y F => catch Y F
     */

    v0 = instr->a[0]; /* Y */
    v1 = instr->a[1]; /* F */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 62;
    instr->arity = 2;
    instr->a[0] = v0; /* Y */
    instr->a[1] = v1; /* F */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 407: /* unsupported_guard_bif/3 */

    /*
     * Line emu/ops.tab(1566):
     *   unsupported_guard_bif _A _B _C | never() => _
     */

    /* Call predicate never() */
    if (!never(st)) {
      return TE_FAIL;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 181: /* update_record/5 */
      return TE_UNSUPPORTED;

    case 193: /* update_record_id/7 */

    /*
     * Line emu/ops.tab(1664):
     *   update_record_id Fail=j _Hint _Id Src Dst Live Size Updates=* | map_key_sort(Size, Updates) => i_update_native_record Fail Src Dst Live Size Updates
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 544) == 0) { /* j  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Fail */
    v3 = instr->a[3]; /* Src */
    v4 = instr->a[4]; /* Dst */
    v5 = instr->a[5]; /* Live */
    v6 = instr->a[6]; /* Size */
    /* Store dynamic arguments (Updates) */
    num_rest_args = instr->arity - 7;
    rest_args = &instr->a[7];
    /* Call predicate map_key_sort() */
    if (!map_key_sort(st, v6, rest_args)) {
      return TE_FAIL;
    }
    /* This rule succeeds */
    keep = instr = instr->next;
    /* Create instruction: i_update_native_record/5 */
    {
      BeamOp* new_instr = beam_load_new_op(st);
      if (!new_instr) return TE_NO_MEMORY;
      new_instr->next = instr;
      instr = new_instr;
      instr->op = 419;
      instr->arity = 5;
    }
    instr->a[0] = v0; /* Fail */
    instr->a[1] = v3; /* Src */
    instr->a[2] = v4; /* Dst */
    instr->a[3] = v5; /* Live */
    instr->a[4] = v6; /* Size */
    /* Store dynamic arguments (Updates) */
    TR_REQUIRE(instr->a == instr->def_args);
    instr->arity = instr->arity + num_rest_args;
    instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));
    if (!instr->a) return TE_NO_MEMORY;
    memcpy(instr->a, instr->def_args, 5 * sizeof(BeamOpArg));
    memcpy(instr->a+5, rest_args, num_rest_args*sizeof(BeamOpArg));
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 25: /* wait/1 */

    /*
     * Line emu/ops.tab(470):
     *   wait Fail => wait_unlocked Fail
     */

    v0 = instr->a[0]; /* Fail */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 251;
    instr->arity = 1;
    instr->a[0] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 26: /* wait_timeout/2 */

    /*
     * Line emu/ops.tab(464):
     *   wait_timeout Fail Src => wait_timeout_unlocked Src Fail
     */

    v0 = instr->a[0]; /* Fail */
    v1 = instr->a[1]; /* Src */
    /* This rule always succeeds; reusing last instruction on the left-hand side */
    TR_REQUIRE(instr->a == instr->def_args);
    keep = instr;
    instr->op = 253;
    instr->arity = 2;
    instr->a[0] = v1; /* Src */
    instr->a[1] = v0; /* Fail */
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 255: /* wait_timeout_locked/2 */

    /*
     * Line emu/ops.tab(467):
     *   wait_timeout_locked Src=aiq Fail => literal_timeout_locked(Fail, Src)
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8198) == 0) { /* a i q  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Src */
    v1 = instr->a[1]; /* Fail */
    /* Call generator literal_timeout_locked() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = literal_timeout_locked(st, v1, v0);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        return TE_FAIL;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;


    case 253: /* wait_timeout_unlocked/2 */

    /*
     * Line emu/ops.tab(466):
     *   wait_timeout_unlocked Src=aiq Fail => literal_timeout(Fail, Src)
     */

    /* Test type */
    if (((1 << instr->a[0].type) & 8198) == 0) { /* a i q  */
      return TE_FAIL;
    }
    v0 = instr->a[0]; /* Src */
    v1 = instr->a[1]; /* Fail */
    /* Call generator literal_timeout() */
    {
      BeamOp** lastp;
      BeamOp* new_instr = literal_timeout(st, v1, v0);
      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;

      if (new_instr == NULL) {
        return TE_FAIL;
      }

      keep = instr->next; /* The next_instr was optimized away. */

      lastp = &new_instr;
      while (*lastp != NULL) {
          lastp = &((*lastp)->next);
      }

      *lastp = keep;
      instr = new_instr;
    }
    /* End of transformation */
    st->genop = instr;
    while (first != keep) {
      BeamOp* next = first->next;
      beam_load_free_op(st, first);
      first = next;
    }
    return TE_OK;

    default: return TE_UNSUPPORTED;
  }
}
