# runaway recursion is now catchable

Before: unbounded recursion exhausted the C++ stack and raised SIGSEGV — a process kill
that `try/catch` could not intercept (only a crash report was printed, on an alternate
stack).

After (crash-trace builds — debug, and release under `--keep-crash-trace`): the frame guard
measures the stack space left on the current thread (its bounds read once via
`pthread_getattr_np`) and throws a catchable `StackOverflowException` (a subclass of
`Exception`) just before the real stack would overflow — so a `catch:(Exception)` handles
it like any other error. A frame-count cap (`YEET_MAX_CALL_DEPTH`, default 100000, 0
disables) is a backstop for a thread whose bounds can't be read.

Measuring stack SPACE (not a fixed frame count) is deliberate: a large frame overflows an
8 MiB stack in a few thousand calls, a tiny one takes hundreds of thousands — a single
count can't be both safe for the former and generous for the latter.

* `unbounded_recursion.yeet` — infinite self-recursion; the catch block runs (no SIGSEGV).
* `bounded_recursion.yeet` — depth 5000; completes normally (no false positive).

Covered in the suite by ExceptionTests.testRunawayRecursionIsCatchable /
testBoundedRecursionStillCompletes. Not a catchable error in a plain release build with no
crash-trace instrumentation (no frame guards there) — matching the finding's "debug builds".
