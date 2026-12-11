#include <limits.h>
#include "common.h"
#include "nsel.h"

/*
 * nsel_stmt.c - instruction selection for statements. Control flow
 * maps directly onto conditional and unconditional jumps; range loops
 * keep their upper bound in a reserved stack slot so it is evaluated
 * exactly once. Array literals as let initialisers store one word per
 * element into the slot inline. Match parks the subject on the stack
 * and compares it against every case pattern in order; the first
 * equal pattern enters the case body (the subject is reloaded with a
 * pop/push pair because an RSP-based ModRM load is not encodable).
 * Blocks run their defer items at the closing point. Unlabeled
 * break/continue target the innermost enclosing loop. An inline-asm
 * statement is handed to the built-in assembler. A T! function
 * propagates a callee's error code by jumping to the shared epilogue
 * with rdx untouched; success paths zero rdx before the jump.
 */


/* Binds the innermost pending named label entry to this loop's exit
 * and continue targets. Returns the entry index, or -1 when no
 * named label is waiting for this loop. */
static int nlabel_bind(NSel *s, int lbrk, int lcont) {
    if (s->nnamed > 0 && s->named[s->nnamed - 1].brk == -1) {
        int i = s->nnamed - 1;
        s->named[i].brk = lbrk;
        s->named[i].cont = lcont;
        return i;
    }
    return -1;
}

static int ncur_is_err(NSel *s) {
    return s->cur_func && s->cur_func->type &&
           s->cur_func->type->kind == HTY_ERROR;
}

void ndrain_to(NSel *s, int marker, int errmode);

static void ntry_call(NSel *s, const HNode *call) {
    NXBuf *b = s->text;
    int lok = nx_label(b);
    nexpr(s, call);
    nx_test_rr(b, NRDX, NRDX);
    nx_jcc(b, NCC_E, lok);
    /* Propagating out of the function runs the defer chain; the px_res
     * pair in rax/rdx survives the deferred calls. */
    if (s->has_def) {
        nx_push(b, NRAX);
        nx_push(b, NRDX);
        ndrain_to(s, INT_MIN, 1);
        nx_pop(b, NRDX);
        nx_pop(b, NRAX);
    }
    nx_jmp(b, s->ep);
    nx_def(b, lok);
}

/* Drain the defer chain down to `marker` (a frame offset holding a
 * saved chain-head value; INT_MIN drains the whole chain), calling
 * stubs in LIFO order. In success mode errdefer entries are skipped;
 * in error mode every entry runs. */
void ndrain_to(NSel *s, int marker, int errmode) {
    NXBuf *b = s->text;
    int loop = nx_label(b), skip = nx_label(b), done = nx_label(b);
    nx_def(b, loop);
    nx_mov_rm(b, NR11, NRBP, s->dhead);
    if (marker != INT_MIN) {
        nx_mov_rm(b, NRAX, NRBP, marker);
        nx_cmp_rr(b, NR11, NRAX);
    } else {
        nx_test_rr(b, NR11, NR11);
    }
    nx_jcc(b, NCC_E, done);
    nx_mov_rm(b, NR10, NR11, 0);          /* stub address */
    nx_mov_rm(b, NRAX, NR11, 8);          /* entry flags  */
    nx_mov_rm(b, NR11, NR11, 16);         /* next entry   */
    nx_mov_mr(b, NRBP, s->dhead, NR11);
    if (!errmode) {
        nx_test_rr(b, NRAX, NRAX);
        nx_jcc(b, NCC_NE, skip);
    }
    nx_b(b, 0x41); nx_b(b, 0xFF); nx_b(b, 0xD2);   /* call r10 */
    nx_def(b, skip);
    nx_jmp(b, loop);
    nx_def(b, done);
}

/* Error exit: run the full chain (error mode) and keep the px_res pair
 * in rax/rdx intact across the deferred calls. */
static void nerr_exit(NSel *s) {
    NXBuf *b = s->text;
    if (s->has_def) {
        nx_push(b, NRAX);
        nx_push(b, NRDX);
        ndrain_to(s, INT_MIN, 1);
        nx_pop(b, NRDX);
        nx_pop(b, NRAX);
    }
    nx_jmp(b, s->ep);
}

static void nret_success(NSel *s) {
    NXBuf *b = s->text;
    if (s->has_def) {
        nx_push(b, NRAX);
        ndrain_to(s, INT_MIN, 0);
        nx_pop(b, NRAX);
    }
    if (ncur_is_err(s)) nx_mov_ri(b, NRDX, 0);
    nx_jmp(b, s->ep);
}

void nstmt(NSel *s, const HNode *n) {
    NXBuf *b = s->text;
    if (!n) return;
    switch (n->kind) {
    case HK_BLOCK: {
        int mrk = -1, saved_mrk = s->cur_mrk;
        if (s->has_def) {
            ++s->blkdepth;
            mrk = s->dmark_base - 8 * s->blkdepth;
            s->cur_mrk = mrk;
            nx_mov_rm(b, NR11, NRBP, s->dhead);
            nx_mov_mr(b, NRBP, mrk, NR11);
        }
        for (int i = 0; i < n->nitems; i++) {
            const HNode *it = n->items[i];
            if (it->kind == HK_DEFER) {
                if (s->has_def && s->ndef < 64) {
                    int lbl = nx_label(b);
                    int flags = it->u.index & 1;   /* errdefer marker */
                    /* Linked entry: [rsp] stub, [rsp+8] flags,
                     * [rsp+16] previous head (0 ends the chain). */
                    nx_mov_rm(b, NRAX, NRBP, s->dhead);
                    nx_push(b, NRAX);
                    if (flags) nx_mov_ri(b, NRAX, 1);
                    else nx_xor_rr(b, NRAX, NRAX);
                    nx_push(b, NRAX);
                    nx_lea_rip(b, NRAX, lbl);
                    nx_push(b, NRAX);
                    /* modrm_mem has no SIB path, so rsp is moved through
                     * the push/pop idiom instead of a direct store. */
                    nx_push(b, NRSP);
                    nx_pop(b, NRAX);
                    nx_mov_mr(b, NRBP, s->dhead, NRAX);
                    s->d_lbl[s->ndef] = lbl;
                    s->d_body[s->ndef] = it->child[0];
                    ++s->ndef;
                } else if (!s->has_def && it->child[0]) {
                    /* No chain: keep the legacy block-end emission. */
                    nstmt(s, it->child[0]);
                }
                continue;
            }
            nstmt(s, it);
        }
        if (s->has_def) {
            ndrain_to(s, mrk, 0);
            --s->blkdepth;
            s->cur_mrk = saved_mrk;
        }
        break;
    }
    case HK_LET: {
        const HNode *init = n->child[1];
        int off = nslot_off(s, n->u.index);
        if (init && init->kind == HK_TRY) {
            const HNode *call = init->child[0];
            int lok = nx_label(b);
            nexpr(s, call);
            nx_test_rr(b, NRDX, NRDX);
            nx_jcc(b, NCC_E, lok);
            nerr_exit(s);
            nx_def(b, lok);
            nx_mov_mr(b, NRBP, off, NRAX);
            break;
        }
        /* A named-type binding without an initializer still owns its
         * scratch object: point the slot at fresh scratch so that
         * later field stores write through a valid address. */
        if (!init && n->type && n->type->kind == HTY_NAMED) {
            nalloc_named(s, n->type);
            nx_mov_mr(b, NRBP, off, NRAX);
            break;
        }
        /* A tuple literal yields a pointer: the slot stores it as a
         * whole. Homogeneous arrays keep the in-place expansion. */
        if (init && init->kind == HK_ARRAY_LIT &&
            !(init->type && init->type->kind == HTY_TUPLE)) {
            const HType *elem = n->type && n->type->kind == HTY_ARRAY
                                   ? n->type->u.array.elem : NULL;
            long stride = ncell_bytes(elem);
            for (int i = 0; i < init->nitems; i++) {
                const HNode *item = init->items[i];
                nexpr(s, item);
                if (elem && elem->kind == HTY_REAL && elem->width == 32)
                    nstore_convert_mem(s, elem, item ? item->type : NULL);
                else
                    nstore_convert(s, elem, item ? item->type : NULL);
                nstore_mem_width(s, NRBP, off + (int)(stride * i), elem, NRAX);
            }
            break;
        }
        if (init) {
            nexpr(s, init);
            nstore_convert(s, n->type, init->type);
        } else nx_mov_ri(b, NRAX, 0);
        nx_mov_mr(b, NRBP, off, NRAX);
        /* error-typed slots hold the px_res pair: the tag word
         * travels in rdx and must be stored beside the value. */
        if (n->type && n->type->kind == HTY_ERROR)
            nx_mov_mr(b, NRBP, off + 8, NRDX);
        break;
    }
    case HK_STORE:
    case HK_GO_ROUTINE: {
        int f = nrt_find(s, "std::chanrt::px_spawn");
        int lbl;
        if (f < 0) { nerr(s, n, "channel runtime unavailable (std::chanrt)"); break; }
        if (s->rt_n >= 64) { nerr(s, n, "too many routine bodies in one function"); break; }
        nensure_chanrt(s);
        lbl = nx_label(b);
        s->rt_lbl[s->rt_n] = lbl;
        s->rt_body[s->rt_n] = n->child[0];
        s->rt_frame[s->rt_n] = s->frame_bytes;
        s->rt_flags[s->rt_n] = 0;
        s->rt_chan[s->rt_n] = 0;
        s->rt_val[s->rt_n] = 0;
        s->rt_n++;
        nx_lea_rip(b, NRAX, lbl);
        nx_mov_rr(b, NRDI, NRAX);
        nx_mov_ri(b, NRSI, 0);          /* no result channel */
        nx_mov_rr(b, NRDX, NRBP);       /* parent frame base */
        nx_call(b, s->fn[f].lbl);
        break;
    }
    case HK_ASYNC: {
        int fnew = nrt_find(s, "std::chanrt::px_chan_new");
        int fsp = nrt_find(s, "std::chanrt::px_chan_send");
        int fx = nrt_find(s, "std::chanrt::px_spawn");
        int32_t ch_off, val_off;
        int lbl;
        long esz = 8;
        if (fnew < 0 || fx < 0 || fsp < 0) {
            nerr(s, n, "channel runtime unavailable (std::chanrt)");
            nx_mov_ri(b, NRAX, 0);
            break;
        }
        if (s->rt_n >= 64) { nerr(s, n, "too many async bodies in one function"); nx_mov_ri(b, NRAX, 0); break; }
        nensure_chanrt(s);
        ch_off = nslot8(s);
        val_off = nslot8(s);
        lbl = nx_label(b);
        s->rt_lbl[s->rt_n] = lbl;
        s->rt_body[s->rt_n] = n->child[0];
        s->rt_frame[s->rt_n] = s->frame_bytes;
        s->rt_flags[s->rt_n] = 1;
        s->rt_chan[s->rt_n] = ch_off;
        s->rt_val[s->rt_n] = val_off;
        s->rt_n++;
        /* chan of the block's result type, capacity one */
        if (n->type && n->type->kind == HTY_CHAN &&
            n->type->u.chan.elem && n->type->u.chan.elem->width)
            esz = n->type->u.chan.elem->width / 8;
        nx_mov_ri(b, NRDI, (int32_t)esz);
        nx_mov_ri(b, NRSI, 1);
        nx_call(b, s->fn[fnew].lbl);
        nx_mov_mr(b, NRBP, ch_off, NRAX);
        /* spawn the stub: arg1 = result channel, arg2 = parent frame */
        nx_lea_rip(b, NRAX, lbl);
        nx_mov_rr(b, NRDI, NRAX);
        nx_mov_rm(b, NRSI, NRBP, ch_off);
        nx_mov_rr(b, NRDX, NRBP);
        nx_call(b, s->fn[fx].lbl);
        /* the async expression evaluates to the channel */
        nx_mov_rm(b, NRAX, NRBP, ch_off);
        break;
    }
    case HK_SELECT: {
        /* Multiplexed channel wait, lowered to a poll loop over the
         * runtime's non-blocking primitives: snapshot the global
         * generation, try every arm, run the else arm or park on the
         * generation word when nothing is ready. A channel operation
         * that lands between the scan and the park bumps the word, so
         * the futex wait returns immediately and the arms rescan. */
        int frecv = nrt_find(s, "std::chanrt::px_chan_try_recv");
        int fsend = nrt_find(s, "std::chanrt::px_chan_try_send");
        int fwait = nrt_find(s, "std::chanrt::px_chan_wait");
        int fgen  = nrt_find(s, "std::chanrt::px_chan_gen");
        int narm = n->nitems;
        int32_t g0off;
        int ltop, ldone;
        int *larm;
        int i;
        if (frecv < 0 || fsend < 0 || fwait < 0 || fgen < 0) {
            nerr(s, n, "channel runtime unavailable (std::chanrt)");
            break;
        }
        ltop = nx_label(b);
        ldone = nx_label(b);
        larm = calloc((size_t)(narm > 0 ? narm : 1), sizeof(int));
        for (i = 0; i < narm; i++) larm[i] = nx_label(b);
        g0off = nslot8(s);
        nx_def(b, ltop);
        nx_call(b, s->fn[fgen].lbl);
        nx_mov_mr(b, NRBP, g0off, NRAX);
        for (i = 0; i < narm; i++) {
            const HNode *a = n->items[i];
            if (a->child[0]) {
                /* receive arm: the value lands in the binding slot */
                int32_t boff = nslot_off(s, a->u.index);
                nexpr(s, a->child[0]);
                nx_mov_rr(b, NRDI, NRAX);
                nx_lea(b, NRSI, NRBP, boff);
                nx_call(b, s->fn[frecv].lbl);
            } else {
                /* send arm: stage the value in scratch, then the chan */
                int32_t voff = nslot8(s);
                nexpr(s, a->child[2]);
                nx_mov_mr(b, NRBP, voff, NRAX);
                nexpr(s, a->child[1]);
                nx_mov_rr(b, NRDI, NRAX);
                nx_lea(b, NRSI, NRBP, voff);
                nx_call(b, s->fn[fsend].lbl);
            }
            nx_test_rr(b, NRAX, NRAX);
            nx_jcc(b, NCC_NE, larm[i]);
        }
        if (n->child[3]) {
            /* default arm: no parking, take it when nothing is ready */
            nstmt(s, n->child[3]);
            nx_jmp(b, ldone);
        } else {
            nx_mov_rm(b, NRDI, NRBP, g0off);
            nx_call(b, s->fn[fwait].lbl);
            nx_jmp(b, ltop);
        }
        for (i = 0; i < narm; i++) {
            nx_def(b, larm[i]);
            nstmt(s, n->items[i]->child[3]);
            nx_jmp(b, ldone);
        }
        nx_def(b, ldone);
        free(larm);
        break;
    }
    case HK_CLOSE: {
        int f = nrt_find(s, "std::chanrt::px_chan_close");
        if (f < 0) { nerr(s, n, "channel runtime unavailable (std::chanrt)"); break; }
        nensure_chanrt(s);
        nexpr(s, n->child[0]);
        nx_mov_rr(b, NRDI, NRAX);
        nx_call(b, s->fn[f].lbl);
        break;
    }
    case HK_EXPR_STMT: {
        const HNode *e = n->kind == HK_EXPR_STMT ? n->child[0] : n;
        const HNode *lv = n->kind == HK_EXPR_STMT ? e->child[0] : n->child[0];
        const HNode *rv = n->kind == HK_EXPR_STMT ? e->child[1] : n->child[1];
        if (n->kind == HK_EXPR_STMT && !e) break;
        if (n->kind == HK_EXPR_STMT && e->kind == HK_STORE) {
            nlval(s, lv);
            nx_push(b, NRAX);
            nexpr(s, rv);
            if (lv->type && lv->type->kind == HTY_REAL &&
                lv->type->width == 32 &&
                lv->kind != HK_LOCAL && lv->kind != HK_PARAM)
                nstore_convert_mem(s, lv->type, rv->type);
            else
                nstore_convert(s, lv->type, rv->type);
            nx_mov_rr(b, NRCX, NRAX);
            nx_pop(b, NRAX);
            nstore_mem_width(s, NRAX, 0, lv->type, NRCX);
            break;
        }
        if (n->kind == HK_EXPR_STMT && e->kind == HK_TRY) {
            ntry_call(s, e->child[0]);
            break;
        }
        if (n->kind == HK_EXPR_STMT && e->kind == HK_ERR_VAL) {
            /* An error expression used as a catch-handler terminator
             * is a non-returning panic path in the native backend. */
            nx_b(b, 0x0f);
            nx_b(b, 0x0b);
            break;
        }
        if (n->kind == HK_EXPR_STMT) nexpr(s, e);
        else {
            nlval(s, lv);
            nx_push(b, NRAX);
            nexpr(s, rv);
            if (lv->type && lv->type->kind == HTY_REAL &&
                lv->type->width == 32 &&
                lv->kind != HK_LOCAL && lv->kind != HK_PARAM)
                nstore_convert_mem(s, lv->type, rv->type);
            else
                nstore_convert(s, lv->type, rv->type);
            nx_mov_rr(b, NRCX, NRAX);
            nx_pop(b, NRAX);
            nstore_mem_width(s, NRAX, 0, lv->type, NRCX);
        }
        break;
    }
    case HK_IF: {
        /* an if carrying a value (value arm / interpolated nested
         * conditional) emits through the expression path so both
         * arms leave their result in RAX */
        if (n->flags & HF_EXPR) {
            nexpr(s, n);
            break;
        }
        int lelse = nx_label(b), ldone = nx_label(b);
        nexpr(s, n->child[0]);
        nx_test_rr(b, NRAX, NRAX);
        nx_jcc(b, NCC_E, lelse);
        if (n->child[1]) nstmt(s, n->child[1]);
        nx_jmp(b, ldone);
        nx_def(b, lelse);
        if (n->child[2]) nstmt(s, n->child[2]);
        nx_def(b, ldone);
        break;
    }
    case HK_MATCH: {
        /* value-position matches are also handled here: every arm
         * block leaves its trailing value in RAX (HF_ARMVAL keeps
         * it), so the shared dispatch below produces the result */
        int nc = n->nitems;
        /* folded constant scrutinee: select the matching arm (or the
         * else block) at emit time; no dispatch code is produced */
        if (n->child[0] && n->child[0]->kind == HK_CONST_INT) {
            long v = n->child[0]->u.ival;
            const HNode *pick = NULL;
            for (int i = 0; i < nc && !pick; i++) {
                const HNode *c = n->items[i];
                for (int j = 0; j < c->nitems; j++)
                    if (c->items[j]->kind == HK_CONST_INT &&
                        c->items[j]->u.ival == v) { pick = c; break; }
            }
            if (!pick) pick = n->child[2];
            if (pick) nstmt(s, pick->child[1] ? pick->child[1] : pick);
            break;
        }
        int *lb = malloc((size_t)(nc > 0 ? nc : 1) * sizeof(int));
        for (int i = 0; i < nc; i++) lb[i] = nx_label(b);
        int lend = nx_label(b);
        nexpr(s, n->child[0]);
        nx_push(b, NRAX);
        for (int i = 0; i < nc; i++) {
            const HNode *c = n->items[i];
            for (int j = 0; j < c->nitems; j++) {
                nexpr(s, c->items[j]);
                nx_mov_rr(b, NRCX, NRAX);
                nx_pop(b, NRAX);
                nx_push(b, NRAX);
                nx_cmp_rr(b, NRAX, NRCX);
                nx_jcc(b, NCC_E, lb[i]);
            }
        }
        if (n->child[2]) {
            nstmt(s, n->child[2]);
            nx_jmp(b, lend);   /* else must not fall into the arms */
        }
        for (int i = 0; i < nc; i++) {
            nx_def(b, lb[i]);
            nstmt(s, n->items[i]->child[1]);
            nx_jmp(b, lend);
        }
        nx_def(b, lend);
        /* drop the scrutinee copy; R10 keeps RAX free for a
         * value-position match result */
        nx_add_ri(b, NRSP, 8);
        free(lb);
        break;
    }
    case HK_WHILE: {
        int ltop = nx_label(b), ldone = nx_label(b);
        nlabel_bind(s, ldone, ltop);
        if (s->depth < 16) {
            s->brk[s->depth] = ldone;
            s->cont[s->depth] = ltop;
            if (s->has_def)
                s->brk_mrk[s->depth] = s->cont_mrk[s->depth] =
                    n->child[1]->kind == HK_BLOCK ? s->dmark_base - 8 * (s->blkdepth + 1) : s->cur_mrk;
            s->depth++;
        }
        nx_def(b, ltop);
        nexpr(s, n->child[0]);
        nx_test_rr(b, NRAX, NRAX);
        nx_jcc(b, NCC_E, ldone);
        nstmt(s, n->child[1]);
        nx_jmp(b, ltop);
        nx_def(b, ldone);
        if (s->depth <= 16) s->depth--;
        break;
    }
    case HK_DOWHILE: {
        int ltop = nx_label(b), ldone = nx_label(b);
        nlabel_bind(s, ldone, ltop);
        if (s->depth < 16) {
            s->brk[s->depth] = ldone;
            s->cont[s->depth] = ltop;
            if (s->has_def)
                s->brk_mrk[s->depth] = s->cont_mrk[s->depth] =
                    n->child[0]->kind == HK_BLOCK ? s->dmark_base - 8 * (s->blkdepth + 1) : s->cur_mrk;
            s->depth++;
        }
        nx_def(b, ltop);
        nstmt(s, n->child[0]);
        nexpr(s, n->child[1]);
        nx_test_rr(b, NRAX, NRAX);
        nx_jcc(b, NCC_NE, ltop);
        nx_def(b, ldone);
        if (s->depth <= 16) s->depth--;
        break;
    }
    case HK_FOR: {
        int ltop = nx_label(b), ldone = nx_label(b), lstep = nx_label(b);
        int voff = nslot_off(s, n->u.index);
        int toff = nslot_off(s, s->nl);
        nlabel_bind(s, ldone, lstep);
        if (s->depth < 16) {
            s->brk[s->depth] = ldone;
            s->cont[s->depth] = lstep;
            if (s->has_def)
                s->brk_mrk[s->depth] = s->cont_mrk[s->depth] =
                    n->child[2]->kind == HK_BLOCK ? s->dmark_base - 8 * (s->blkdepth + 1) : s->cur_mrk;
            s->depth++;
        }
        if (n->child[0]) {
            nexpr(s, n->child[0]);
            nx_mov_mr(b, NRBP, voff, NRAX);
        } else {
            nx_mov_ri(b, NRAX, 0);
            nx_mov_mr(b, NRBP, voff, NRAX);
        }
        if (n->child[1]) {
            nexpr(s, n->child[1]);
            nx_mov_mr(b, NRBP, toff, NRAX);
        }
        nx_def(b, ltop);
        if (n->child[1]) {
            nx_mov_rm(b, NRAX, NRBP, voff);
            nx_mov_rm(b, NRCX, NRBP, toff);
            nx_cmp_rr(b, NRAX, NRCX);
            nx_jcc(b, n->flags & HF_INCLUSIVE ? NCC_G : NCC_GE, ldone);
        }
        nstmt(s, n->child[2]);
        nx_def(b, lstep);
        nx_mov_rm(b, NRAX, NRBP, voff);
        nx_inc_r(b, NRAX);
        nx_mov_mr(b, NRBP, voff, NRAX);
        nx_jmp(b, ltop);
        nx_def(b, ldone);
        if (s->depth <= 16) s->depth--;
        break;
    }
    case HK_RETURN: {
        const HNode *v = n->child[0];
        if (!v) {
            nret_success(s);
            break;
        }
        if (v->kind == HK_ERR_VAL) {
            long code = -1;
            if (v->child[0] && v->child[0]->kind == HK_CONST_INT) {
                code = v->child[0]->u.ival;
            } else if (v->child[0] && v->child[0]->kind == HK_CAST &&
                       v->child[0]->child[0] &&
                       (v->child[0]->child[0]->kind == HK_LOCAL ||
                        v->child[0]->child[0]->kind == HK_PARAM)) {
                /* 'error (e as Int32)': the cast is a no-op at machine
                 * level; propagate the slot value. */
                nx_mov_rm(b, NRDX, NRBP, s->loff[v->child[0]->child[0]->u.index]);
                nx_mov_ri(b, NRAX, 0);
                nerr_exit(s);
                break;
            } else if (v->child[0] &&
                       (v->child[0]->kind == HK_LOCAL ||
                        v->child[0]->kind == HK_PARAM)) {
                /* Propagating a caught (or computed) error value:
                 * load the slot into RDX. */
                nx_mov_rm(b, NRDX, NRBP, s->loff[v->child[0]->u.index]);
                nx_mov_ri(b, NRAX, 0);
                nerr_exit(s);
                break;
            } else if (v->child[0] && v->child[0]->kind == HK_GLOBAL_REF) {
                /* A named error code resolves through its constant
                 * global's initializer. */
                for (int i = 0; i < s->ngl; i++)
                    if (strcmp(s->gl[i].name, v->child[0]->name) == 0 &&
                        s->gl[i].node && s->gl[i].node->child[0] &&
                        s->gl[i].node->child[0]->kind == HK_CONST_INT)
                        code = s->gl[i].node->child[0]->u.ival;
            }
            if (code < 0) {
                const HNode *pl = v->child[0];
                if (pl && pl->kind == HK_GLOBAL_REF)
                    for (int i = 0; i < s->ngl; i++)
                        if (strcmp(s->gl[i].name, pl->name) == 0) { }
                nerr(s, v, "error value must be a code literal");
                break;
            }
            nx_mov_ri(b, NRAX, 0);
            nx_mov_ri(b, NRDX, (uint64_t)code);
            nerr_exit(s);
            break;
        }
        if (v->kind == HK_TRY) {
            const HNode *call = v->child[0];
            int lok = nx_label(b);
            nexpr(s, call);
            nx_test_rr(b, NRDX, NRDX);
            nx_jcc(b, NCC_E, lok);
            nx_jmp(b, s->ep);
            nx_def(b, lok);
            nret_success(s);
            break;
        }
        nexpr(s, v);
        nret_success(s);
        break;
    }
    case HK_BREAK:
        if (n->name) {
            /* Search the named label stack inside-out: the nearest
             * declaration wins, matching lexical scoping. */
            int i, found = -1;
            for (i = s->nnamed - 1; i >= 0; i--)
                if (s->named[i].name &&
                    strcmp(s->named[i].name, n->name) == 0) {
                    found = i; break;
                }
            if (found < 0) {
                char what[192];
                snprintf(what, sizeof(what),
                         "break refers to unknown label '%s'", n->name);
                nerr(s, n, what);
            } else if (s->named[found].brk == -1) {
                nerr(s, n, "break label does not mark a loop");
            } else {
                if (s->has_def && s->named[found].mrk != INT_MIN)
                    ndrain_to(s, s->named[found].mrk, 0);
                nx_jmp(b, s->named[found].brk);
            }
        }
        else if (s->depth == 0) nerr(s, n, "break outside a loop");
        else {
            if (s->has_def && s->brk_mrk[s->depth - 1] != INT_MIN)
                ndrain_to(s, s->brk_mrk[s->depth - 1], 0);
            nx_jmp(b, s->brk[s->depth - 1]);
        }
        break;
    case HK_CONTINUE:
        if (n->name) {
            int i, found = -1;
            for (i = s->nnamed - 1; i >= 0; i--)
                if (s->named[i].name &&
                    strcmp(s->named[i].name, n->name) == 0) {
                    found = i; break;
                }
            if (found < 0) {
                char what[192];
                snprintf(what, sizeof(what),
                         "continue refers to unknown label '%s'", n->name);
                nerr(s, n, what);
            } else if (s->named[found].cont == -1) {
                nerr(s, n, "continue label does not mark a loop");
            } else {
                if (s->has_def && s->named[found].mrk != INT_MIN)
                    ndrain_to(s, s->named[found].mrk, 0);
                nx_jmp(b, s->named[found].cont);
            }
        }
        else if (s->depth == 0) nerr(s, n, "continue outside a loop");
        else {
            if (s->has_def && s->cont_mrk[s->depth - 1] != INT_MIN)
                ndrain_to(s, s->cont_mrk[s->depth - 1], 0);
            nx_jmp(b, s->cont[s->depth - 1]);
        }
        break;
    case HK_LABEL: {
        /* A label wraps the loop it names. The entry is pushed with
         * the -1 sentinel; the loop binds it through nlabel_bind so
         * labeled break/continue inside any nesting depth resolve to
         * this loop's exit and step targets. */
        if (s->nnamed >= 16) {
            nerr(s, n, "too many nested loop labels");
            break;
        }
        int top = s->nnamed++;
        s->named[top].name = n->name;
        s->named[top].brk = -1;
        s->named[top].cont = -1;
        /* The labeled loop's body is one block deeper; named break
         * drains the chain down to the body's marker. */
        s->named[top].mrk = s->has_def ? s->dmark_base - 8 * (s->blkdepth + 1) : INT_MIN;
        nstmt(s, n->child[0]);
        if (s->nnamed > top) s->nnamed = top;
        break;
    }
    case HK_INLINE_ASM:
        nasm_stmt(s, n);
        break;
    default:
        nerr(s, n, "this statement has no native form yet");
        break;
    }
}
