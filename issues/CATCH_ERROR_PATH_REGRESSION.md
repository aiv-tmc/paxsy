# Catch handler error-path contract

Area: HIR lowering / native backend error-return ABI.

## Behavioural contract

```paxsy
func fail(): Int! {
    return error 5;
}

func main(): Void {
    let value: Int = fail() catch |code| { code; };
    // value is 5 and the process exits normally.
}
```

With a fallback value and a call inside the handler:

```paxsy
func fail(): Int! { return error 5; }
func main(): Void {
    let value: Int = fail() catch |code| {
        std::inout::println("error={code}");
        7;
    };
    std::inout::println("value={value}");
}
```

The handler receives the error code in its binding, prints `error=5`, the
expression evaluates to `7`, and the program prints `value=7` and exits
normally.

## Implementation invariants

1. HIR lowering records the catch parameter's allocated local-slot index in
   `HK_CATCH.u.index`; the native selector stores the error code at that
   exact stack-frame offset.
2. The catch binding is typed as `Int64` before the handler body is typed,
   so direct use as a value and string interpolation behave identically.
3. After binding, the native selector clears `RDX` before emitting the
   handler body, so a non-zero code never leaks through the return channel.

## Verification

`tests/test_language.py` covers the fallback and bound error-code cases.
Every positive case is built and run with optimisation enabled and with
`PAXSY_NO_OPT=1`, checking stdout and exit status.
