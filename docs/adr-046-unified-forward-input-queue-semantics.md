# ADR-046: Unify forward-input queue capacity and overflow semantics

- **Status:** Proposed
- **Date:** 2026-12-28
- **Issue:** [#670](https://github.com/lmflow-ai/lmflow/issues/670)
- **Related decisions:** ADR #11, #19, #20, #30, #36, #41
- **Affected code:** `lmflow/core/src/config.rs`, `lmflow/core/src/dot.rs`, `lmflow/core/src/graph/{admission,backpressure,build,lifecycle,node,scheduler,introspect,dot/mod,dot/snapshot}.rs`, `lmflow/core/src/expand.rs`, `lmflow/core/src/graph.rs`, `lmflow/core/src/graph/poller.rs` (semantic reference), `lmflow/core/src/ffi/graph/diagnostics.rs`, `lmflow/cli/src/{main,ui}.rs`, `lmflow/cli/src/ui_index.html`, `docs/lmflow-config.schema.json`, SDK bindings/docs, examples and `.agents/skills/lmflow/`.
- **Compatibility:** Graph YAML breaking change; Core ABI v6 and Plugin ABI v3 remain unchanged.

## Context

LMFlow currently exposes two independent mechanisms for forward-input queue behavior:

1. `input_policy.type: fixed_size` gives a node's forward input queues a bounded, lossy, drop-oldest behavior.
2. `input_queues` configures bounded, lossless queues. On internal edges when full, producers retain their output staging, release the executor worker, and resume after downstream capacity becomes available.

These mechanisms are mutually exclusive. Consequently, the trigger/grouping policy (`sync`, `immediate`, `sync_set`, `batch`) is coupled to one queue-overflow choice, and users cannot express queue capacity and overflow independently.

The distinction is architectural, not merely syntactic:

- `fixed_size` performs destructive eviction during dispatch.
- `input_queues` reserves capacity and uses cooperative producer backpressure.
- Trigger policies determine readiness, timestamp alignment, and which ports participate in an invocation.
- The graph-wide `max_queued_packets` budget is a separate memory guard enforced at graph inputs.

A consolidation must preserve these separate responsibilities and the concurrency/timestamp invariants already relied upon by the Scheduler.

## Decision (proposed)

### 1. Separate trigger policy from queue policy

Keep `input_policy` exclusively responsible for invocation triggering and grouping:

- `sync`
- `immediate`
- `sync_set`
- `batch`

Remove `fixed_size` from `input_policy`. Its capacity and drop-oldest behavior move into the common forward-input queue configuration.

Make `input_queues` the only configuration surface for forward-input queue capacity and overflow behavior.

### 2. Configuration shape

Use a node default and per-port overrides:

```yaml
input_policy:
  type: sync

input_queues:
  packets: 4
  overflow: block
  ports:
    video: { packets: 2, overflow: drop_oldest }
    preview: { packets: 1, overflow: latest }
    control: { packets: 0, overflow: block }
```

Supported overflow values:

| Value | Full-queue behavior |
|---|---|
| `block` | Cooperative, lossless backpressure on internal producer-to-consumer edges; retain staging and release the worker. |
| `drop_oldest` | Evict oldest queued packets as needed, then accept arrivals. |
| `drop_newest` | Preserve queued packets; reject arrivals that do not fit. |
| `latest` | Capacity-one latest-value queue; replace its queued packet on arrival when full. Effective capacity must equal 1. |

#### Effective-value resolution and validation

Resolve `{ packets, overflow }` independently for every ordinary forward input after graph expansion and edge classification. A per-port field overrides only that field; omitted fields inherit the corresponding node default. Validate final effective pairs, not the node-default pair in isolation.

| Effective packets | Effective overflow | Result |
|---:|---|---|
| `0` (unbounded) | `block` | Valid on internal edges; no per-port bound at graph ingress. |
| positive | `block` | Valid only when the producer is an internal graph edge; invalid on a direct graph-input edge. |
| `0` | lossy | Invalid. |
| positive | `drop_oldest` / `drop_newest` | Valid. |
| `1` | `latest` | Valid. |
| other positive value | `latest` | Invalid. |

- Node default `packets: 4, overflow: drop_oldest` plus port `control: { packets: 0 }` resolves to `{0, drop_oldest}` and is rejected. To make that port unbounded, explicitly set `overflow: block` too.
- `overflow: latest` does not implicitly default `packets` to `1`. Under independent field-level inheritance, omitting `packets` inherits the node default; preflight rejects any `latest` port whose resolved effective `packets` is not `1`.
- Node default `packets: 0, overflow: drop_oldest` with every ordinary port overriding `packets` to a positive value is valid if every final effective pair is valid. Defaults are fallbacks, not independently instantiated queues.
- A node with no ordinary forward inputs (source or special-input-only node) rejects any non-default `input_queues` setting; otherwise the setting has no runtime effect.
- `packets: 0` means unbounded; default overflow is `block`.
- Any explicit per-port entry targeting `back_edges` or `sticky_inputs` is invalid, including overflow-only entries and explicit `packets: 0`. Node defaults never alter special-register behavior.
- Inline `block` stages reject finite capacity, per-port entries, and non-default overflow. Subgraph instance nodes reject non-default `input_queues`; configure their expanded inner nodes instead.
- Unknown port names remain preflight errors.

#### Graph-input boundary: choose option B

`GraphInner::send/try_send` enforce the graph-wide `max_queued_packets` watermark and then dispatch; they do not call `reserve_internal_capacity`. Therefore bounded `{ packets: N, overflow: block }` on a consumer port whose incoming edge is a graph input must be rejected during GraphPlan preflight. Do not silently accept an unenforced per-port capacity.

Use `max_queued_packets` for bounded graph ingress, or a finite lossy policy for a per-port bound at that boundary. An unbounded `block` setting is valid and adds no per-port limit. This deliberately does not add blocking admission to `Graph::send` or `try_send`: existing `send` may wait only on the global watermark, `try_send` returns `WouldBlock` for that watermark, and neither waits for a per-consumer `block` reservation. Since bounded `block` destinations are rejected, graph-input fan-out requires no new mixed reservation transaction or `wait_done`/deadlock semantics.

This rejection is an intentional breaking change in addition to removing `fixed_size`:

- Multi-input nodes that join an internal edge with a direct graph input cannot rely on a bounded node-level `block` default alone; they must explicitly override the graph-input port to `{ packets: 0, overflow: block }` (or a valid lossy policy).
- **Subgraph composability trade-off:** a subgraph whose boundary input port declares a bounded `block` queue is valid when instantiated downstream of an internal node, but fails preflight if instantiated directly on a top-level graph input (because subgraph instance nodes reject `input_queues` overrides). Reusable subgraphs intended for both direct graph ingress and internal composition should leave boundary input ports unbounded (`packets: 0`), apply a finite lossy policy at that boundary, or split ingress vs internal variants.

For `fixed_size` migration, replace `input_policy: { type: fixed_size, capacity: N }` with `input_policy: { type: sync }` (or omit it) plus `input_queues: { packets: N, overflow: drop_oldest }`. No legacy parser, migration, fallback, or deprecation path. `input_policy.capacity` remains the Batch tuple count only.

### 3. Deterministic overflow semantics

Overflow is applied in packet arrival order at each consumer input port.

- `drop_oldest`: evict the oldest queued packet for each arrival that finds the queue full, then enqueue the arrival. An oversized dispatch retains the newest `capacity` packets.
- `drop_newest`: enqueue arrivals while capacity remains; reject later arrivals that do not fit. A dispatch may be partially accepted.
- `latest`: effective capacity is exactly 1. Replace the queued packet with the arriving packet when full. This matches `PollerOverflow::Latest`, which rejects capacities other than 1. For multi-packet dispatches only the final arrival remains. Use `drop_oldest` for a multi-packet sliding window.
- `block`: preserve all-or-nothing reservation for producer flushes on internal edges.

At capacity 1, `latest` and `drop_oldest` retain the same packet but remain distinct policy values and drop causes for intent, diagnostics, and Poller API consistency. Only packets still queued are eligible for eviction; claimed packets cannot be retracted. Lossy per-packet semantics do not promise atomic delivery across recipients.

### 4. Capacity accounting and cooperative backpressure

Preserve the existing cooperative mechanism for bounded `block` queues on internal edges:

1. Reserve the complete pending flush against each affected `block` destination.
2. Account for queued plus reserved packets.
3. If any reservation fails, roll back this flush's reservations, retain producer staging, and mark the producer blocked.
4. Return the worker; never park an executor worker waiting for capacity.
5. A downstream dequeue releases capacity and wakes/re-schedules the producer.
6. Cancellation, graph error, forced close, and shutdown release reservations and retained staging.

For lossy policies, capacity bounds queued backlog only. Producer staging is not consumer queue depth; claimed packets are no longer backlog. Lossy ports do not reserve slots or consume, evict, or invalidate another producer's reservations.

#### Reservation preflight and mixed-policy fan-out

Replace the current node-policy-wide reservation branch with a per-consumer-port decision:

- Internal `block` ports participate in producer-flush-wide all-or-nothing reservation preflight.
- Lossy ports bypass reservations and apply their policy during dispatch.
- If any internal `block` reservation fails, the entire producer flush is deferred, including lossy destinations in the same fan-out. Once reservations succeed, lossy destinations are processed independently.
- Partial fan-out commit across a blocked `block` destination is out of scope; it requires per-recipient staging/commit state.
- A fan-out containing only lossy destinations has no reservation gate.
- Graph-input direct edges follow §2: bounded `block` is rejected; lossy dispatch is valid and the global watermark remains the ingress admission guard.

Test mixed internal fan-out, rollback across multiple `block` destinations, and graph-input bounded-`block` rejection/lossy acceptance.

### 5. Trigger-policy composition

Queue overflow must not change trigger semantics:

- `sync` continues to align driving forward inputs by timestamp.
- `immediate` continues to trigger independently for each driving input.
- `sync_set` continues to require a complete partition of driving inputs and aligns only within the selected set.
- `batch` continues to collect aligned tuples and deliver the existing per-port item counts.

The overflow policy is resolved per input port and applies independently of which trigger policy is selected. Tests must cover every valid trigger/overflow combination, including multiple input ports with different effective queue policies.

### 6. Timestamp and alignment rules

- An enqueue accepted under the queue lock advances the input bound to `last_dispatched_timestamp.next_allowed_in_stream()`, even if overflow drops every packet.
- Cancellation/error rejection under the queue lock does not advance the bound or count an overflow drop.
- Never rewind the bound or derive it from the newest packet still queued.
- `sync`, `sync_set`, and `batch` preserve exact timestamp alignment. A later timestamp never substitutes for a missing earlier timestamp; dropped timestamps are absent packets, not tombstones.
- Existing `sync_align`, `pop_if_timestamp`, `sync_set`, and `batch_readiness` rules remain authoritative.

Test asymmetric per-port policies and prove T+1 is never consumed as a substitute for missing T.

### 7. Batch constraints

Preserve ADR #41: capacity counts aligned tuples, per-port item counts may differ, and existing partial-batch flush on timeout/stream close remains.

For every overflow policy, preserve the single-driving-input hard preflight error when finite effective capacity is smaller than `batch.size`. For multiple driving inputs, preserve `batch_queue_capacity_below_batch_size` as a diagnostic warning for finite capacities below batch size. Update both messages to describe effective input-queue capacity and batch accumulation, not only a "lossless queue".

#### Batch timeout invalidation after lossy eviction

The old mutual exclusion between Batch and `fixed_size` meant a partial aligned prefix could not be destructively removed before claim, so `batch_readiness` could not drop from `WaitForMore` back to zero aligned rounds (`NotReady`). The unified model must handle that transition without starving `max_wait_ms`:

- Do **not** unconditionally clear or reset `batch_wait` on every `drop_oldest` or `latest` eviction. If a surviving aligned partial batch still exists (`rounds >= 1`), preserving the active deadline guarantees that continuous high-rate evictions cannot indefinitely postpone `max_wait_ms` (deadline starvation/livelock).
- Whenever `batch_readiness` returns `ReadinessOutcome::NotReady` (zero aligned rounds)—both during `schedule_node -> try_claim` (including right after destructive dispatch) and during `wake_batch_on_worker -> try_claim`—clear any armed or expired `batch_wait` under `node.sched`, advance `batch_wake_gen`, and cancel the pending delayed wake generation on the executor. A stale timer callback must not revive an expired wait after aligned rounds drop to zero.
- Once cleared on `NotReady`, the next `WaitForMore` that observes a valid aligned partial batch arms a fresh full `max_wait_ms` deadline.
- `drop_newest` does not mutate the queued prefix and never resets an active deadline.
- Preserve stream-close partial flush.

Adversarial tests: (1) Zero-round invalidation: Batch size 4, `max_wait_ms=50`; A has timestamp 10 and B's bound is 11, so one aligned round arms the timer. Before expiry, A loses timestamp 10 to `drop_oldest/latest`, leaving `[20, 30]`, while B's bound remains 11; readiness drops to zero rounds (`NotReady`) and clears the timer/generation. When B later advances enough for one aligned round, it must receive a fresh full timeout, never an immediate flush from a stale `expired=true`. (2) Non-starvation under sustained eviction: Batch size 4, `max_wait_ms=50`; A (`packets: 4, overflow: drop_oldest`) receives frames every 10ms while B keeps aligned rounds between 1 and 3. Continuous evictions on A must not reset the deadline; `max_wait_ms` must still fire and flush the surviving partial batch.

### 8. Special inputs remain separate

Do not apply generic `input_queues` overflow configuration to:

- `back_edges`: capacity-one latest-value feedback registers, consumed once, excluded from normal readiness, termination, and timestamp alignment.
- `sticky_inputs`: capacity-one latest-value caches, not consumed on read, not independently triggering, and not blocking node close.

These remain separate input mechanisms with their existing lifecycle and overwrite semantics. Preflight must reject explicit per-port queue overrides targeting these special ports rather than silently ignoring them.

For the unified configuration, any explicit per-port entry targeting a back-edge or sticky input is invalid, including an entry that specifies only `overflow`, explicitly sets `packets: 0`, or otherwise leaves the effective capacity unchanged. Node-level defaults apply only to ordinary forward inputs; they must not change special-register behavior. This prevents a syntactically accepted override from appearing effective when the runtime intentionally bypasses the generic queue path.

### 9. Observability

- Maintain internal per-input-port counters for `drop_oldest`, `drop_newest`, and `latest`, stored with input queue stats and reset by `InputPort::reset` during `Graph::reset()`.
- Preserve the existing edge-level aggregate dropped count, including fan-out recipient drops.
- Rate-limit logs independently by `(consumer node, input port, cause)`: log the first drop and then power-of-two per-key totals. Include the edge aggregate in each emitted warning so one port/cause cannot suppress another's first warning.
- Cooperative `block` is backpressure, not a drop. Feedback-register and sticky overwrite/retirement causes remain distinct.
- Populate DOT input-port pressure `dropped` from per-port counters instead of hard-coded zero.
- Keep `LMFlowInputQueueStats` C ABI layout/functions unchanged. Its existing `packet_capacity` field now reports the finite capacity for lossy ports (previously the `fixed_size` path reported 0); `reserved_packets`, `blocked`, `block_events`, and blocked durations remain zero for lossy ports. Document/test this observable change, including CLI queue-watermark rendering.
- Do not add C ABI fields for per-cause counters; keep those internal/Rust diagnostics.

### 10. Graph-wide memory protection

Keep `max_queued_packets` as an independent graph-wide in-flight packet budget applied at graph inputs.

Per-port overflow policies do not replace, weaken, or bypass the global budget. `max_queue_size` remains a soft warning watermark, not a hard queue limit. Byte-depth metrics remain diagnostic unless separately designed and reviewed.

### 11. Concurrency, locking, and payload destruction

- Preserve pop-at-claim (ADR #30): readiness and pop remain atomic under the node scheduler lock; claimed packets are not queue backlog.
- Destructive `drop_oldest/latest` dispatch takes `node.sched` before the queue lock (ADR #36).
- `drop_newest` may use only the queue lock because it never mutates the existing prefix. This relies on `front_ts_or_bound` and `batch_snapshot` taking queue then bound, and on one active dispatcher per edge: graph input via `enter_ingress`, internal edge via producer `NodeSched::flushing`. Thus advancing bound after releasing queue cannot reorder another same-edge dispatch. If either serialization invariant changes, `drop_newest` must also take `node.sched` before queue.
- For non-final fan-out recipients, do not clone a packet that `drop_newest` will reject. For the final owned recipient, move rejected packets into deferred disposal rather than dropping them inside the queue critical section.
- All evicted/rejected payloads are destroyed after both queue and scheduler locks are released, and before `schedule_consumers(edge)`. Preserve the existing ownership/CoW boundary before downstream `make_mutable`.
- Roll back reservations exactly once on cancellation, shutdown, failed dispatch, or partial preflight failure.
- Zero-round `batch_readiness::NotReady` cleanup clears stale `batch_wait` state and advances `batch_wake_gen` under `node.sched` (cancelling the delayed wake generation outside locks) without resetting active deadlines when surviving aligned rounds remain, as specified in §7.

### 12. Configuration compatibility

This is an intentional graph-YAML breaking change:

- Remove `input_policy.type: fixed_size`.
- Remove the `fixed_size`-specific `input_policy.capacity` meaning.
- Reject bounded `{ packets: N, overflow: block }` on ports directly fed by a graph input (including mixed internal/graph-input join nodes relying on a bounded node default and subgraphs instantiated directly on graph inputs); existing configs in that shape must explicitly override the graph-input port to `{ packets: 0, overflow: block }` or a valid lossy policy.
- Do not retain a legacy parser, compatibility fallback, automatic migration, or deprecation period.
- Old `fixed_size` configurations must fail validation with an actionable error identifying the removed field/value and the new configuration location.
- Update the JSON schema, Rust config types and preflight validation, Studio, SDK documentation, examples, fixtures, generated references, and conformance tests (including existing `input_queues` tests and examples affected by the graph-input bounded-`block` rule) in the same change.

Core ABI v6 and Plugin ABI v3 remain unchanged.

## Historical decisions and relationship

| Decision | Existing constraint | Treatment in this proposal |
|---|---|---|
| ADR #11 | Original policy: only graph inputs are throttled; internal-edge hard blocking risks diamond-DAG deadlock. | Refined by the already-existing cooperative `input_queues` mechanism. The new `block` policy must preserve cooperative staging and worker release; direct worker blocking remains prohibited. |
| ADR #19 | Input trigger and lossy `fixed_size` queue behavior share one node-level pluggable policy. | Superseded: trigger/grouping and queue overflow become independent configuration dimensions. |
| ADR #20 | Graph-wide `max_queued_packets` is the independent in-flight memory guard. | Preserved unchanged; per-input overflow does not replace it. |
| ADR #30 | Inputs are popped at claim; claimed packets are outside queued backlog. | Preserved unchanged. |
| ADR #36 | `try_claim` and destructive dispatch synchronize using `node.sched → queue`. | Preserved for every new eviction path. |
| ADR #41 | Multi-input batch capacity counts aligned tuples. | Preserved unchanged; overflow must not bypass timestamp alignment. |

This proposal does not rewrite accepted historical decisions. Once this ADR is accepted, update the status/relationship of ADR #19 in the canonical design record and link this ADR as its replacement. ADR #11 should be annotated as refined by the cooperative bounded-input-queue mechanism, not treated as permission to block executor workers.

## Alternatives considered

### A. Keep `fixed_size` as a separate input policy

Rejected. It preserves the current mutual exclusion and prevents users from composing trigger semantics with queue semantics.

### B. Add overflow fields to `input_policy`

Rejected. This keeps queue capacity/overflow coupled to invocation triggering and continues to overload one configuration object with independent concerns.

### C. Make all internal queues lossless and rely only on `max_queued_packets`

Rejected. A global graph-input budget is not a per-port real-time freshness policy. Camera/video workloads still need a deliberate lossy policy to bound stale input backlog and prefer recent frames.

### D. Implement `block` by waiting inside dispatch

Rejected. A worker blocked on a downstream queue can participate in a diamond-DAG wait cycle and consume executor capacity needed to make progress. The existing cooperative staging mechanism is the required implementation.

### E. Enforce bounded `block` on direct graph-input edges inside `send/try_send`

Rejected for this ADR. It would introduce a second admission protocol into host ingress, with blocking `send`, `WouldBlock` behavior for `try_send`, fan-out reservation/commit rules, and new lifecycle questions around input close, cancellation, reset admission leases, and `wait_done`. It also needs careful proof that a blocked ingress send cannot participate in a host/executor wait cycle. The smaller, explicit contract is to reject this unsupported configuration at GraphPlan preflight and retain `max_queued_packets` as the graph-ingress bound.

Trade-off accepted by choosing option B: reusable subgraphs with bounded `block` boundary inputs cannot be instantiated directly on a top-level graph input without changing their boundary queue policy, and mixed internal/graph-input join nodes must explicitly override graph-input ports to unbounded or lossy. This is not a claim that option A is impossible—`GraphInner::send` already has a global-watermark wait/pump/cancellation loop—but extending it to per-port reservations is a separate design change requiring its own ADR and API/lifecycle review.

## Consequences

### Positive

- Trigger semantics and queue behavior become independently configurable.
- A single forward-input queue model supports lossless backpressure and explicit lossy freshness policies.
- Per-port policy differences become expressible without creating additional trigger-policy variants.
- The configuration surface becomes easier to validate, document, expose in Studio, and use consistently across SDKs.

### Costs and risks

- This is a graph-YAML breaking change requiring coordinated updates across all configuration surfaces.
- Scheduler dispatch gains multiple destructive overflow paths and per-cause observability requirements.
- Timestamp alignment and batch behavior become more subtle under lossy per-port policies.
- Lock ordering, reservation rollback, and payload destructor placement require focused concurrency regression coverage.

## Acceptance criteria

- [ ] Architecture review accepts the configuration shape and inheritance rules.
- [ ] The final ADR specifies exact overflow behavior for single- and multi-packet dispatches.
- [ ] `input_policy` contains only trigger/grouping policies.
- [ ] `input_queues` is the sole forward-input queue capacity/overflow configuration surface.
- [ ] Node defaults and per-port field-level overrides resolve deterministically, including the complete effective-value truth table.
- [ ] `block` remains cooperative and lossless without occupying executor workers.
- [ ] `drop_oldest`, `drop_newest`, and capacity-one `latest` have deterministic, tested behavior.
- [ ] Drop counters and diagnostics distinguish each lossy cause per input port.
- [ ] Tests cover overflow with `sync`, `immediate`, `sync_set`, and `batch` wherever valid.
- [ ] Tests cover graph-input bounded-`block` rejection, timestamp gaps/bounds, stream close, cancellation, shutdown, reservation rollback, Batch stale-wait invalidation on zero-round `NotReady`, and Batch `max_wait_ms` non-starvation under sustained lossy eviction.
- [ ] Tests preserve pop-at-claim, lock ordering, deferred rejected-payload destruction, per-key drop warning throttling, Graph::reset counter reset, DOT input-port drop counters, Batch aligned-tuple accounting, and special-input semantics.
- [ ] Graph-input direct edges reject bounded `block` configuration; graph `send/try_send` continue using only the global `max_queued_packets` admission boundary.
- [ ] Schema, Rust config/preflight, Studio, SDK docs, examples, fixtures, and conformance tests agree.
- [ ] Old `fixed_size` YAML fails clearly; no legacy compatibility or migration path remains.
- [ ] Core ABI v6 and Plugin ABI v3 remain unchanged.

## Implementation sequence

1. Accept this ADR and close the remaining acceptance checklist.
2. Update Rust config/preflight and JSON Schema: effective-pair validation, graph-input bounded-`block` rejection, zero-forward-input settings, block-stage and subgraph-instance misuse.
3. Implement per-port reservation and lossy queue algorithms; preserve deferred payload destruction and zero-round Batch wait cleanup (without resetting active deadlines on surviving partial batches).
4. Add tests for every overflow/trigger combination, graph-input boundaries, Batch timeout invalidation and non-starvation, timestamp alignment, cancellation, shutdown, and concurrency.
5. Update DOT diagnostics, CLI queue-watermark rendering, SDK/docs/examples/fixtures, and agent skills.
6. Run full Rust, C/C++, Python, Studio WASM, and release compatibility suites; bump Studio's Core Git pin after Core merges.
7. Update the canonical ADR index and mark ADR #19 superseded only after this ADR is accepted and implementation is merged.

## Adversarial scenario matrix (proposed conformance tests)

The following cases make the proposed rules executable. Timestamps are strictly increasing per producer edge. Queue contents are shown oldest to newest; the bound is the first timestamp that may still arrive.

### 1. Oversized lossy dispatch

With capacity 3 and an initially empty queue, dispatch `[10, 20, 30, 40, 50]`:

| Policy | Final queue | Dropped |
|---|---|---:|
| `drop_oldest` | `[30, 40, 50]` | 2 |
| `drop_newest` | `[10, 20, 30]` | 2 |

With `latest`, capacity is exactly 1. Dispatching `[10, 20, 30, 40, 50]` leaves `[50]` and drops 4. A `latest` capacity of 3 is invalid at preflight; a multi-packet sliding window must use `drop_oldest`.

For every accepted dispatch, the input bound advances to `last_timestamp.next_allowed_in_stream()`, even if all packets were discarded.

### 2. Mixed per-port policies under `sync`

Assume two ports, capacity 2, after independently accepted dispatches:

- Port A (`drop_newest`): queue `[10, 20]`, bound `41`.
- Port B (`drop_oldest`): queue `[20, 40]`, bound `41`.

The required `sync` claim sequence is:

| Invocation timestamp | Port A | Port B |
|---:|---|---|
| 10 | packet 10 | absent |
| 20 | packet 20 | packet 20 |
| 40 | absent | packet 40 |

This is intentionally not positional zipping. A later packet on one port is never substituted for a missing timestamp on another port. The same timestamp rule applies independently inside each `sync_set` group.

### 3. Batch alignment with asymmetric timestamp gaps

With `batch.size = 3`, port A has `[10, 20, 30]` and port B has `[10, 30]`. The aligned batch contains three rounds:

| Tuple timestamp | Port A | Port B |
|---:|---|---|
| 10 | packet 10 | packet 10 |
| 20 | packet 20 | absent |
| 30 | packet 30 | packet 30 |

The `BatchPlan` therefore takes 3 packets from A and 2 from B, and sets `last_ts = 30`. It must not pair B's packet 30 with A's packet 20.

### 4. Claim racing with lossy eviction and drop-newest ownership

Use a barrier-controlled test to race `try_claim` against `drop_oldest/latest` dispatch on the same consumer. Destructive dispatch and claim serialize under `consumer sched -> queue`; exactly one order wins. A packet already popped by claim cannot be evicted.

For `drop_newest`, the queue lock decides admission/rejection without mutating the existing prefix. A non-final fan-out recipient must not clone a rejected packet. The final owned recipient must move rejected packets to deferred disposal. Prove a foreign payload destructor can re-enter graph APIs and that it runs only after both locks are released and before downstream consumers are scheduled.

### 5. Cancellation and close

- If cancellation/error is observed by `enqueue_impl` under the queue lock, the dispatch is rejected: queue contents and input bound remain unchanged, and no overflow drop is recorded.
- If enqueue succeeds and cancellation happens afterwards, the accepted dispatch retains its queue/drop accounting and advances the bound through its last timestamp.
- A close/terminal transition must preserve the existing `done()` bound semantics and must not be overwritten by a later accepted send to a closed/retired special input.

### 6. Reservation rollback and capacity

Race two producer flush reservations against one bounded `block` queue, then force one flush to roll back. The invariant is `queued + reserved <= capacity` at every observable reservation point; rollback releases exactly its own reservation and publishes the capacity generation so a waiter can retry. Lossy policies never evict reservations or producer staging.

### 7. Batch wait invalidation and non-starvation under lossy eviction

1. **Zero-round invalidation:** Configure Batch size 4 with `max_wait_ms=50`. A has timestamp 10 and B's bound is 11, so one aligned partial round arms a timer. Before expiry, A's `drop_oldest/latest` eviction removes timestamp 10 and leaves `[20, 30]`, while B remains at bound 11. Readiness drops to zero aligned rounds (`batch_readiness::NotReady`), which must clear the armed/expired wait and invalidate/cancel its wake generation. When B later advances enough to form one aligned round, the new partial batch gets a fresh full timeout; it must not flush immediately from a stale expired flag.
2. **Non-starvation under sustained eviction:** Configure Batch size 4 with `max_wait_ms=50`, Port A with `packets: 4, overflow: drop_oldest` receiving frames every 10ms, and Port B keeping aligned rounds between 1 and 3. Continuous evictions on A must not reset the active `batch_wait` deadline; `max_wait_ms` must still expire on time and flush the surviving partial batch.
3. **Prefix-preserving `drop_newest`:** Verify that `drop_newest` rejecting an arrival never resets an active `batch_wait` deadline.

## Implementation readiness map

The design is sufficiently specified to begin implementation once the ADR is accepted. The following file-level map is the execution contract; implementation must not broaden the ABI or alter unrelated scheduler behavior.

### Core configuration and preflight

- `lmflow/core/src/config.rs` (`GraphConfig` + `GraphPlan`)
  - Add a snake-case `OverflowPolicy` enum with `Block` default; add node-default and optional per-port overflow fields.
  - Perform all effective `{ packets, overflow }` resolution and validation once in `GraphPlan` (which already resolves `edges[edge].graph_input`, producers, and consumers for both `lmflow check-config` / `preflight_*` and runtime build, preserving single-source parity).
  - Reject lossy+unbounded, `latest` capacity other than 1 (including omitted `packets` inheriting a non-1 default), bounded `block` on direct graph-input edges, non-default queue settings on nodes with no ordinary forward inputs, unknown ports, any special-input per-port entry, non-default queue settings on inline block stages, and non-default queue settings on subgraph instances.
  - Remove `fixed_size` from accepted `input_policy.type`; retain `input_policy.capacity` for Batch only.
  - Preserve single-input Batch hard error and multi-input diagnostic warning; update both messages to refer to effective queue capacity, not only lossless queues.
- `lmflow/core/src/expand.rs`: reject non-default `input_queues` on subgraph instance nodes, including non-default overflow.
- `docs/lmflow-config.schema.json`: remove `fixed_size`; add overflow to node/per-port schema; enforce `latest` capacity 1 where locally expressible; constrain `blockInputQueues` to `packets: 0`, no per-port entries, and `overflow: block`. Rust `GraphPlan` preflight is authoritative for inherited effective pairs, zero-forward-input nodes, and graph-input edge topology.
- `lmflow/core/src/graph/build.rs`: consume the effective `(capacity, overflow)` already validated by `GraphPlan` when constructing `InputPort` (do not duplicate graph-input validation in `build.rs`).
- `lmflow/core/src/graph/admission.rs` / `scheduler.rs`: preserve current `send/try_send` ingress admission; no new per-port block waiting. Tests verify global watermark behavior and lossy dispatch at graph ingress.

### Runtime and scheduler

- `lmflow/core/src/graph/node.rs`: store effective policy per ordinary input; implement block/drop_oldest/drop_newest/latest. Return evicted and rejected payloads for deferred disposal. Update bytes/global accounting only for actual queue insertions/removals.
- `lmflow/core/src/graph/backpressure.rs`: reserve only block ports; preserve producer-flush-wide rollback. Add internal per-port/per-cause counters and reset them with input queue stats.
- `lmflow/core/src/graph/scheduler.rs`: dispatch by effective per-port policy; preserve lock ordering and bound advancement. Rate-limit logs per (consumer, port, cause), include edge aggregate. Clear stale `batch_wait` and cancel its wake generation when `batch_readiness` returns `NotReady` (without resetting active deadlines on evictions that leave surviving aligned rounds). Release all deferred payloads before `schedule_consumers(edge)`.
- `lmflow/core/src/graph/lifecycle.rs`: ensure `Graph::reset()` resets per-port/per-cause drop and rate-limit counters.
- `lmflow/core/src/dot.rs`, `lmflow/core/src/graph/dot/mod.rs`, `lmflow/core/src/graph/dot/snapshot.rs`: update static DOT queue labels for overflow policy, remove `InputPolicy::FixedSize` match arm, and populate input-port `DotPressureCounters.dropped` from per-port totals.
- `lmflow/core/src/graph.rs`, `lmflow/core/src/ffi/graph/diagnostics.rs`, Python/Web bindings: keep C ABI layout/functions unchanged; document lossy `packet_capacity` reporting finite capacity while reservation/block fields remain zero.
- `lmflow/cli/src/{main,ui}.rs`, `lmflow/cli/src/ui_index.html`: verify queue-watermark rendering with the new lossy packet capacity.

### Tests and compatibility surfaces

- Configuration: `lmflow/core/tests/config_preflight.rs`, schema parity tests, and graph-input admission tests. Cover the full effective-value truth table, no-forward-input nodes, inline block stages, subgraph instances, special inputs, and graph-input direct bounded-`block` rejection.
- Queue behavior: unit tests around `InputPort::enqueue_impl`; integration tests for all four policies with `sync`, `immediate`, `sync_set`, and valid Batch combinations; mixed fan-out; timestamps/bounds; reservations; close/cancellation.
- Ownership/concurrency: extend `lmflow/core/tests/payload_destructor_reentry.rs` for rejected `drop_newest`; assert rejected packets are not cloned for non-final recipients, destructed outside both locks, and disposed before downstream scheduling.
- Batch: add both Scenario #7 timelines—zero-round `NotReady` stale-`batch_wait` cleanup with fresh deadline, and sustained-eviction `max_wait_ms` non-starvation—plus `drop_newest` prefix-preserving behavior.
- Observability: test per-key warning throttling, edge aggregate, DOT port drops, Graph::reset counter reset, and C ABI packet_capacity semantics.
- Migrate existing non-`fixed_size` configs/tests affected by rejecting bounded `block` on direct graph inputs:
  - `lmflow/core/tests/internal_backpressure.rs` (6 mixed internal + graph-input join tests: `wait_done_reports_open_inputs_before_backpressure_stall`, `reset_clears_input_queue_backpressure_stats`, `cancel_releases_blocked_staging`, `close_output_resumes_after_downstream_dequeue`, `impossible_alignment_reports_backpressure_stall`, `forced_termination_discards_end_run_output_in_every_close_path`)
  - `lmflow/core/tests/config_preflight.rs` (`graph_plan_warns_for_multi_input_batch_capacity_below_batch_size`)
  - `lmflow/core/tests/subgraph.rs` (boundary port remapping test instantiating `Sub` directly on top-level graph input `outer`)
  - `lmflow/examples/python/production_route_async/production_route_async.py` (`detector` fed directly by graph input `frames` with `input_queues: { packets: 8 }`)
- Migrate current `fixed_size` config docs/examples: RTSP, voice assistant, Python real-time pipeline, Android/iOS/HarmonyOS CameraX, RTSP plugin examples, C/C++ guide, Core README, English/Chinese README, header comments, Python dropped-count docs, and agent skill references. Preserve historical changelog/qualification evidence.
- Studio uses Core's real parser through `studio-wasm`; after Core merges, bump `lmflow-ai/studio/crates/studio-wasm/Cargo.toml` from Core revision `4e6522b2cd4a216949a69ca52e2a0b028cc77054`, rebuild WASM, and run Studio validation/build tests. The YAML playground has no separate queue-policy schema.

### Non-goals and release boundary

- No C ABI or Plugin ABI change; Core ABI v6 and Plugin ABI v3 remain unchanged.
- No legacy `fixed_size` parser, migration, fallback, or deprecation window.
- No partial fan-out commit across a blocked `block` destination.
- No byte-based queue capacity, global-watermark redesign, or change to back-edge/sticky semantics.
- Do not mark ADR #19 superseded or close Issue #670 until the ADR is accepted and implementation is merged.

## Maintainer sign-off

The implementation contract now resolves the previously raised acceptance blockers:

- Graph-input direct bounded `block`: rejected during GraphPlan preflight (option B); use `max_queued_packets` for bounded ingress or a lossy per-port policy.
- Effective inheritance: validate every final ordinary forward port. Explicit `packets: 0` inherits the node overflow unless the port explicitly overrides it; lossy + unbounded is invalid. Node defaults may be lossy with `packets: 0` only when every actual forward port overrides to a valid finite capacity. Non-default queue settings on a node with no ordinary forward inputs are rejected.
- `latest`: capacity exactly 1, aligned with `PollerOverflow::Latest`.
- Batch: preserve the single-input hard error and multi-input warning for all policies; clear stale Batch wait state on zero-round `NotReady` while preserving active deadlines whenever surviving aligned rounds remain (preventing `max_wait_ms` starvation under sustained lossy eviction).
- `drop_newest`: defer rejected owned packets, avoid cloning rejected packets for non-final fan-out recipients, release deferred payloads before scheduling consumers, and preserve the documented edge-serialization assumption.
- Observability: per-port/per-cause counters and warning throttles, reset semantics, DOT counters, and the existing C ABI `packet_capacity` semantic change are specified.

These decisions close the engineering questions; maintainer acceptance is still required before Runtime implementation. No Runtime, schema, examples, Studio, or ABI code has been changed in this ADR-only review.
