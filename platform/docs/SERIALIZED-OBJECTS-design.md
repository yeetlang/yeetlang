# Yeet — Serialized Objects: home lanes, mailboxes, and what may cross a lane

Design reference for the lane machinery Yeet's concurrency model is built on: lanes, created-on
homing, per-object mailboxes, and the generated trampoline. This is the layer
[`HOMELANE-design.md`](HOMELANE-design.md) builds on; for the **rule on top** of it — every object
homed with no keyword, and cross-lane calls that wait for their result — see that document, which
governs where the two meet. (Section numbers are kept stable because the sources cite them.)

> **What Homelane changed on top of this machinery.** This design's first cut marked classes
> `serialized` and made a cross-lane send one-way (`void` only), with reads and non-void sends
> rejected and answers routed back through publish/subscribe. Homelane kept the lanes, mailboxes,
> homing and trampolines described here and replaced that rule: there is no keyword (every object is
> homed, the crossing set inferred), and a cross-lane call — void or not — is queued to the object's
> lane and **waited for**. Where the keyword / one-way-send model below differs from Homelane,
> Homelane governs; what follows is the machinery both share.

## 1. The decision, in one paragraph

An object has a **home lane** and, on first cross-lane use, a **mailbox**. A call on it from its own
lane runs inline; a call from any other lane is handled on its home lane, one at a time, in order.
Values are copied across lanes; the objects that may be captured into a cross-lane closure are
constrained (§3.4). The platform already did this twice by hand — `_ui_post` for widgets and
`SerialQueue` for subscriptions — with a coverage gap in the first; this machinery makes it a
property the compiler generates and checks, so safety is by construction, not by audit.

## 2. The problem it solves

The safety story — "messages are text, so nothing mutable is shared across the async boundary" — is
true of the payload and false of the capture: `with:<tally>` on a `subscribeAsync:` copies a
`shared_ptr`, and the pool thread and the home thread then share one object with no lock. Banning
object captures would cost the language most of its usefulness on a background lane. The UI module
showed the practical answer — the object marshals to its home thread — and this generalises it.

## 3. The model

### 3.1 Lanes

A lane is a thread with a mailbox and a wake (`rt::Lane`). Lane 0 is `main`; `loop` lanes are the
EventLoop reactors; the `background` pool threads are **not** lanes. A home lane is a lane **id**,
never "main" by name, so `loop` and `main` are distinct for the static rule even when they are one
runtime thread; the trampoline's `is_current()` compare then makes a same-thread call inline at no
cost.

### 3.2 Homed classes

A class whose instances can cross a lane is given a home-lane word and a mailbox, and every public
method reaches it through a generated trampoline; its state is touched on its home lane. In the
shipped model there is no keyword — the compiler infers which classes cross (HOMELANE §5.1) and
gives only those the machinery; a class that never crosses compiles byte-for-byte as before. (The
first design marked these `serialized class X`; the keyword was removed before 1.0.)

### 3.3 Sends

A call on a homed object from its own lane runs inline (one thread-id compare). A call from another
lane is queued to the object's home lane and — in the shipped model — **waited for**, returning the
value or the exception (HOMELANE §3.4); the first design allowed only `void` cross-lane sends and
routed answers through publish/subscribe. Arguments are evaluated on the caller and carried by copy
(values) or by reference (objects, which stay home).

### 3.4 Captures

A closure that runs within the call captures locals by reference and may hold any object; one that
runs later on the same lane captures by copy and may hold any object (single-threaded, so sharing is
safe); one that runs on **another** lane carries values by copy and objects by reference (the object
stays home). Values share nothing when copied; a collection of objects is a value holding
references, held to the same rule; an untyped collection is rejected across a lane. `self as x` on a
cross-lane closure makes the enclosing class a crossing one. (Homelane adds the native-edge taxonomy
— `handle` moves, `service` any-lane, `data` actor, `record` immutable — and the `weak`/`copy`
qualifiers; HOMELANE §3.3–§3.5.)

### 3.5 What `self` means inside a method

Nothing special: `self` is the object, and the method runs on the home lane. A body never needs to
know whether its call was inline or queued — that is the whole point.

## 4. Semantics (normative)

- **S1 — Home lane.** An object's home is the lane that ran its construction; it never changes
  (except a handle move / registration, HOMELANE §3.5).
- **S2 — Exclusivity.** A homed object's fields are read and written only on its home lane; the
  compiler enforces this for Yeet code, the trampolines for sends.
- **S3 — Cross-lane sends are FIFO per object.** The home lane delivers an object's queued work in
  order; no ordering is promised across two objects.
- **S4 — Cross-lane calls are handled on the home lane.** In the shipped model every such call
  waits for its result (HOMELANE §3.4); the first design rejected non-void cross-lane calls and
  reads (that rule is superseded).
- **S5 — Arguments only.** Queued work captures its arguments by copy (values) or by reference to
  objects; it evaluates nothing against the target's state on the caller's lane.
- **S6 — No synchronous cross-lane re-entry of user callbacks.** A method that invokes user
  callbacks runs them on the home lane as part of delivery, never on the caller's lane.
- **S7 — Mailbox lifetime.** The mailbox is owned by the object; queued work holds the target weakly
  and its arguments strongly, so work whose target died is a message to null
  (`NullReferenceException` reported on the home lane's drain), never a use-after-free.
- **S8 — Values are never homed.** `Int`, `String`, collections of values, value types: copied
  across lanes, no marking, no cost.
- **S9 — Native reference types are classified** in their manifests — `handle` / `service` / `data`
  / `record` (HOMELANE §6) — and an unmarked one is a hard error.

## 5. What the compiler does

Everything the rule needs is static: which lane a closure runs on (`closure_args.<i>.lane`); the
static type of each capture and whether it is a value or a reference (an unknown type on a
cross-lane slot is rejected, not let through); and, at each cross-lane capture site, that what
crosses obeys §3.4. The receiver pass mirrors the check so the oracle stays symmetric.
`codegen_messages.py` emits the cross-lane call site; `receivers.py` runs the capture check.

## 6. What the compiler emits

The compiler generates, per public method of a homed class, a **trampoline** in front of the body:
`if (_lane->is_current()) { _<sel>_impl(); return; }` — a direct call on the home lane — otherwise
the call is queued to the home lane and, in the shipped model, waited for (the body moves to
`_<sel>_impl`; arguments captured by copy; HOMELANE §3.4/§5.4). The mailbox is a per-instance serial
queue drained by the home lane's pump (`Lane::drain`), allocated on first cross-lane use; a `Lane`
holds its objects' mailboxes weakly. Cost: one thread-id compare on the fast path (what `_ui_post`
pays today). This is `_ui_post` generated instead of hand-written — there is no way to write a
public method of a homed class that bypasses the trampoline, which closed the coverage gap the
hand-written funnel had.

## 7. The registry types

UI widgets, `MutableString`, `DataTree`, `Bitmap`, `RichText` and the like are `data` actors
(home-laned; `UIQueue` is the main lane's mailbox). Handles — `Socket`, `File`, the Database and
Hardware types — are `handle` (lane-bound; they move at a capture). Row/result/descriptor types are
`record` (immutable, read anywhere). `Subscription`, `ControlBusPacket` and the geometry types are
values. `Do` blocks are in-frame unless stored into a homed object or handed to a lane-labelled
slot. (The full taxonomy and per-type classification are in HOMELANE §6.)

## 8. Relationship to closures-as-objects

A closure on a cross-lane slot is already an object (its captures are fields); §3.4 is a rule about
what those fields may hold. Its `self` (the Subscription, or the `Invocation`/widget per the
owner table) is a value or a same-lane object and needs no special handling. `with:<self as app>`
across lanes holds a strong (or `weak`) reference through which sends queue to the home lane.

## 9. Migration

The `serialized` keyword and the one-way-send model were removed before 1.0; declarations lose the
word and plain classes captured into `subscribeAsync:` compile with the shipped semantics. No
external users, so it was a free flag day before 1.0.

## 10. Decisions

Lanes are plural (a lane is what a Broker or Coordinator owns; the main lane is the first). The bus
carries text — that is the worker/app interface; this machinery governs what a closure may
*capture*, not what a message *is*. Home is created-on. The superseded decisions (the `serialized`
keyword, cross-lane sends restricted to `void`, request/response-is-pub/sub) were replaced by
Homelane (every object homed; a cross-lane call waits; the shared-value lever is a Broker cell or the
Store).

## 11. Two owner proposals, recorded for after Step C

Both were taken up later, and both slot in without touching the machinery above.

### 11.1 A broker-hosted data exchange

A values-only store owned by a Broker, read and written through blocking, serialized operations —
the one sanctioned synchronous cross-lane read, safe because values cannot escape the critical
section. Built as the Broker's coordination cells (`BrokerCounter`/`BrokerFlag`/`BrokerStatus`) and
the process-wide `Yeet.Foundation.Store`; see [`BROKER-design.md`](BROKER-design.md).

### 11.2 A blocking `subscribe:`

A synchronous "wait here for a message" receive. Declined as a non-goal: it is the async/await shape
the platform rejects, and ordinary synchronous code already blocks. (A lane *does* keep serving
calls while it waits on a blocking primitive the runtime can multiplex — HOMELANE §6.4 — but that is
not a parked-receive ergonomic.)

## 12. Acceptance

A plain class captured into `subscribeAsync:` and called from the pool is TSAN-clean, FIFO per
object, handled on the home lane; a capture that violates §3.4 is a compile error naming the fix;
`MutableString` mutated from the pool and read on the home lane is correct and TSAN-clean; the UI
thread-safety suite passes against the generated trampolines with no hand-written setter path. The
`serialized`-keyword acceptance that this section first described is subsumed by the Homelane gate
(`test_homelane`, the TSan suites).
