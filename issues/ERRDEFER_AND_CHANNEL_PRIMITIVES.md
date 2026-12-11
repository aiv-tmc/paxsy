# Channel Primitives and Inliner: Resolution Record

Status: **resolved in 1.0.4.** This note records the design boundary as it
stood in 1.0.3 and the work that closed it.

## 1.0.3 boundary

The language contract documents the full channel API (send `ch <- v`,
receive `<- ch`, `close ch;`, `select`, `async`, `await`). In the 1.0.3
toolchain `select` was a design-level form: the lexer, parser, sema and
the HIR `lower_select` front existed, but no backend lowering or runtime
support implemented the multi-way wait, and programs using `select` did
not compile end to end.

The experimental same-module inlining pass (`PAXSY_INLINE=1`, level >= 2)
shipped disabled by default: callees whose body is an empty/`pass`
statement form triggered a latent out-of-bounds access inside the SSA
rename bookkeeping in `opt_cfg.c`.

## 1.0.4 resolution

- `select` is implemented end to end. The parser stops the send-arm
  channel operand below the send operator; sema binds each receive-arm
  name in an arm-private scope (two arms may reuse the name and it does
  not leak); tyinfer seeds the arm binding with the channel's element
  type; the native backend lowers `HK_SELECT` to a poll loop over the new
  non-blocking runtime primitives `px_chan_try_recv` / `px_chan_try_send`
  and parks on the global channel-generation word via
  `px_chan_gen` / `px_chan_wait` (every state-changing channel operation
  bumps and wakes the word, so a change between the scan and the park is
  never missed). The C backend's existing `cselect` shim continues to
  cover `--emit-c`.
- The inliner is enabled by default. Three defects were fixed:
  the eligibility gate in `iexpand` treated the `-1` "ineligible" result
  as truthy and expanded empty/`pass` bodies (the SSA rename crash);
  `ssa_scan_max_slot` now counts `HK_CATCH` bindings and `HK_SELECT` arm
  bindings, so the rename arrays are sized for every frame slot; and
  `icln` remaps `HK_FOR`, `HK_CATCH` and select-arm slots into the
  caller's fresh slot space instead of colliding with caller slots.
  `PAXSY_NO_INLINE=1` restores the pre-inliner behaviour for bisecting.

`errdefer` was already fully implemented in 1.0.3 (error-only cleanup in
LIFO order together with `defer`; `std::file` verified end to end) and is
unchanged.

## Verification

`tests/test_language.py` covers: receive arm, send arm, first-ready-arm
ordering, the else/default arm, arm-name reuse and non-leakage, a blocked
select released by a `routine` send, and inlining in statement/let/return
positions including callee loop-slot remapping and `pass`-body callees.
Every positive case runs with the optimisation pipeline and with
`PAXSY_NO_OPT=1`.
