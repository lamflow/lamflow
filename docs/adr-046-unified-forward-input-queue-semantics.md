# ADR-046: Unify forward-input queue capacity and overflow semantics

- **Status:** Proposed
- **Date:** 2026-12-28
- **Issue:** [#670](https://github.com/lmflow-ai/lmflow/issues/670)
- **Related decisions:** ADR #11, #19, #20, #30, #36, #41
- **Affected code:** `lmflow/core/src/config.rs`, `lmflow/core/src/graph/node.rs`, `lmflow/core/src/graph/scheduler.rs`, `docs/lmflow-config.schema.json`
- **Compatibility:** Graph YAML breaking change; Core ABI v6 and Plugin ABI v3 remain unchanged.

## Context

LMFlow currently exposes two independent mechanisms for forward-input queue behavior:

1. `input_policy.type: fixed_size` gives a node's forward input queues a bounded, lossy, drop-oldest behavior.
2. `input_queues` configures bounded, lossless queues. When full, producers retain their output staging, release the executor worker, and resume after downstream capacity becomes available.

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

Use a node default and per-port overrides. The following shape is proposed for review; exact naming can change during ADR review, but the inheritance semantics below should remain explicit.

```yaml
input_policy:
  type: sync

input_queues:
  packets: 4
  overflow: block
  ports:
    video:
      packets: 2
      overflow: latest
    audio:
      packets: 16
      overflow: drop_oldest
```

Supported overflow values:

| Value | Full-queue behavior |
|---|---|
| `block` | Cooperative, lossless backpressure. Preserve producer staging and release the worker; never wait while occupying an executor worker. |
| `drop_oldest` | Evict the oldest queued packet(s) as needed, then accept the arriving packet(s). |
| `drop_newest` | Preserve existing queued packets; reject arriving packet(s) that do not fit. |
| `latest` | When an arrival finds the queue full, clear the entire queued backlog and enqueue that arrival; later arrivals may refill capacity until the next overflow. |

Configuration rules:

- `packets: 0` means unbounded, preserving the existing `input_queues` meaning.
- The default overflow is `block`. An unbounded effective capacity is valid only with `block`; lossy overflow on an unbounded queue is rejected during preflight.
- A per-port `packets` or `overflow` field independently overrides the corresponding node default.
- Omitted per-port fields inherit the node default; an explicit per-port `packets: 0` overrides a bounded node default to unbounded.
- The effective configuration is resolved once during graph preflight and is immutable for the run.
- Lossy overflow requires an observable bounded queue at the affected port; invalid combinations must fail preflight with the node and port named.
- If an effective port capacity is unbounded (`packets: 0`) and its effective overflow is lossy, preflight rejects the configuration. A lossy policy without a finite queue bound has no meaningful overflow event and must not silently behave as unbounded buffering.
- The effective pair is resolved for every ordinary forward input port after port declarations, back-edges, and sticky inputs are known.

The in-repository source migration is mechanical and intentionally breaking at runtime. Replace `input_policy: { type: fixed_size, capacity: N }` with `input_policy: { type: sync }` (or omit it for the default) plus `input_queues: { packets: N, overflow: drop_oldest }`. Do not add a parser that accepts the old shape. Per-port real-time policies should move the relevant `packets` and `overflow` values into `input_queues.ports.<port>`. Any explicit per-port queue entry targeting a back-edge or sticky input is rejected, regardless of whether it changes the inherited value.
- `input_policy.capacity` remains the Batch tuple count; it is not renamed as part of this change. The removed `fixed_size` policy no longer consumes that field.
- Inline `block` stages are not independent runtime queue boundaries. Preserve their existing restricted configuration: no per-port queue entries or finite queue capacity, and overflow must remain `block`.

### 3. Deterministic overflow semantics

Overflow is applied in packet arrival order at the consumer input port.

- `drop_oldest`: for each arriving packet, evict the oldest queued packet until one slot is available, then enqueue the arrival. If a single dispatch contains more packets than capacity, the queue retains the newest `capacity` packets from that dispatch.
- `drop_newest`: enqueue arrivals while capacity remains; reject each subsequent arrival that does not fit. A multi-packet dispatch is processed in order and may be partially accepted. It is not an all-or-nothing transaction.
- `latest`: when an arriving packet finds the queue full, clear the entire queued backlog and enqueue that arriving packet. Later packets in the same producer flush are processed normally and may refill the queue until the next overflow. Capacity may be greater than one; see the adversarial sequence below.
- `block`: preserve the existing all-or-nothing reservation of a producer flush across its affected consumers. If capacity cannot be reserved, retain staging and resume cooperatively when capacity is released.

For lossy policies, packets already removed from the queue by Scheduler claim are no longer queued backlog and are never eligible for eviction. The Scheduler must not attempt to retract packets already claimed by an invocation.

The per-packet rules above intentionally make lossy multi-packet dispatch behavior deterministic. They do not promise atomic delivery of an entire output batch for lossy policies.

### 4. Capacity accounting and cooperative backpressure

Preserve the existing cooperative mechanism for `block`:

1. A producer attempts to reserve the complete pending flush against downstream input capacity.
2. Capacity checks account for both queued packets and already reserved packets.
3. If any required reservation cannot be acquired, roll back the reservations acquired for that flush, retain producer staging, and mark the producer blocked.
4. Return the worker to the executor; do not block or park the worker waiting for downstream consumption.
5. A downstream dequeue releases capacity and wakes/re-schedules the blocked producer.
6. Cancellation, graph error, forced close, and shutdown must release reservations and retained staging through the existing cleanup paths.

The capacity is a forward-input queue admission limit, not a promise that every packet retained elsewhere in the graph is included in that port's queue length. Keep queued, reserved, and producer-staging diagnostics distinct.

For lossy policies, destructive eviction and enqueue happen at dispatch. Reservation behavior must not accidentally turn a lossy policy into a blocking one.

#### Reservation preflight and mixed-policy fan-out

The current `reserve_internal_capacity` path is node-policy based: it skips reservations for an entire `fixed_size` node, while ordinary `input_queues` ports reserve capacity before dispatch. The unified model must replace that node-wide branch with a per-consumer-port decision based on the resolved effective overflow policy:

- `block` ports participate in the existing all-or-nothing reservation preflight. The existing `count > capacity` rejection applies only to these ports.
- Lossy ports do not reserve slots and must not cause producer blocking. Their per-packet acceptance/eviction/rejection occurs in dispatch.
- A failed reservation for any `block` destination defers the producer flush before dispatch. In a mixed fan-out, this also delays delivery to lossy destinations; once all `block` reservations succeed, each lossy destination is processed independently in dispatch order.
- This is deliberate preservation of the existing producer-flush commit boundary, not a claim that lossy destinations can make progress independently of a blocked lossless destination. Supporting partial fan-out commit (delivering to lossy destinations while retaining the same flush for blocked `block` destinations) would require per-recipient staging/commit state and is out of scope for this ADR unless separately designed.
- A fan-out containing only lossy destinations has no reservation gate; each consumer may retain or drop a different subset according to its own policy.
- Tests must cover mixed fan-out with one full `block` destination and one lossy destination, proving the lossy destination receives nothing before the block reservation commits, then receives exactly one dispatch when the flush is released. Also cover multiple `block` destinations to prove reservation rollback remains all-or-nothing.


### 5. Trigger-policy composition

Queue overflow must not change trigger semantics:

- `sync` continues to align driving forward inputs by timestamp.
- `immediate` continues to trigger independently for each driving input.
- `sync_set` continues to require a complete partition of driving inputs and aligns only within the selected set.
- `batch` continues to collect aligned tuples and deliver the existing per-port item counts.

The overflow policy is resolved per input port and applies independently of which trigger policy is selected. Tests must cover every valid trigger/overflow combination, including multiple input ports with different effective queue policies.

### 6. Timestamp and alignment rules

Keep the existing timestamp-bound contract:

- After a dispatch from an edge, advance that input port's bound to the next allowed timestamp after the last timestamp in the dispatch, including when one or more packets from that dispatch were dropped.
- Do not rewind or derive the bound from the newest packet still present in the queue.
- Queue eviction must preserve arrival order among retained packets.
- `sync` and `sync_set` continue to use timestamp alignment; they must never pair packets solely by queue position.
- `batch` continues to construct its aligned-tuple plan from timestamp prefixes. Lossy overflow may reduce the available tuples, but must not create cross-port pairing that the timestamp alignment algorithm would otherwise reject.

Add explicit tests for gaps created by each lossy policy, including asymmetric per-port policies and timestamp-bound advancement.

### 7. Batch constraints

Preserve ADR #41:

- Batch capacity counts aligned tuples, not independent per-port packet counts.
- Each tuple is formed by the existing timestamp alignment algorithm; per-port item counts may differ.
- Preserve partial-batch flush on the existing timeout and stream-close conditions.
- Preserve the current preflight rejection for a single driving input whose effective bounded queue capacity is smaller than the batch size, unless a separately reviewed change proves the combination safe.
- Define and test how lossy overflow interacts with partial batches and timeout/close flushes before implementation is considered complete.

### 8. Special inputs remain separate

Do not apply generic `input_queues` overflow configuration to:

- `back_edges`: capacity-one latest-value feedback registers, consumed once, excluded from normal readiness, termination, and timestamp alignment.
- `sticky_inputs`: capacity-one latest-value caches, not consumed on read, not independently triggering, and not blocking node close.

These remain separate input mechanisms with their existing lifecycle and overwrite semantics. Preflight must reject explicit per-port queue overrides targeting these special ports rather than silently ignoring them.

For the unified configuration, any explicit per-port entry targeting a back-edge or sticky input is invalid, including an entry that specifies only `overflow`, explicitly sets `packets: 0`, or otherwise leaves the effective capacity unchanged. Node-level defaults apply only to ordinary forward inputs; they must not change special-register behavior. This prevents a syntactically accepted override from appearing effective when the runtime intentionally bypasses the generic queue path.

### 9. Observability

All lossy behavior must remain visible and attributable:

- Maintain internal drop counters per consumer input port and overflow cause: `drop_oldest`, `drop_newest`, and `latest`. Do not collapse the three causes back into the current generic `FixedSize` cause. Counters live with the per-input queue statistics and reset with the graph; they must be updated exactly once for each discarded packet.
- Preserve the existing edge-level aggregate dropped count exposed by current APIs; for fan-out, it continues to aggregate drop events across consumer recipients. The per-port/per-cause counters are additional runtime diagnostics, not a redefinition of that aggregate.
- Rate-limited logs/diagnostics identify the consumer node, input port, configured capacity, overflow policy, per-port cause increment, and aggregate edge count.
- Cooperative `block` events are backpressure, not drops, and must not increment drop counters. Feedback-register and sticky overwrite/retirement accounting retain their current distinct semantics.
- Do not add or change C ABI functions as part of this configuration refactor. If per-port counters cannot be exposed through existing diagnostics without a C ABI change, keep them internal and expose them through Rust diagnostics/graph dump only; the existing C ABI aggregate remains unchanged.

### 10. Graph-wide memory protection

Keep `max_queued_packets` as an independent graph-wide in-flight packet budget applied at graph inputs.

Per-port overflow policies do not replace, weaken, or bypass the global budget. `max_queue_size` remains a soft warning watermark, not a hard queue limit. Byte-depth metrics remain diagnostic unless separately designed and reviewed.

### 11. Concurrency, locking, and payload destruction

Preserve these invariants:

- Pop-at-claim (ADR #30): readiness determination and input pop remain atomic under the node scheduler lock; claimed packets are not queue backlog.
- Lock ordering (ADR #36): any destructive dispatch that can evict from an input queue acquires `node.sched` before the queue lock.
- Non-destructive append paths must not introduce a reverse lock order.
- Evicted/rejected packet payloads are destroyed only after releasing both the queue lock and scheduler lock; foreign destructors may re-enter host code or acquire the GIL.
- Capacity reservations are rolled back exactly once on cancellation, shutdown, failed dispatch, or partial preflight failure.

### 12. Configuration compatibility

This is an intentional graph-YAML breaking change:

- Remove `input_policy.type: fixed_size`.
- Remove the `fixed_size`-specific `input_policy.capacity` meaning.
- Do not retain a legacy parser, compatibility fallback, automatic migration, or deprecation period.
- Old `fixed_size` configurations must fail validation with an actionable error identifying the removed field/value and the new configuration location.
- Update the JSON schema, Rust config types and preflight validation, Studio, SDK documentation, examples, fixtures, generated references, and conformance tests in the same change.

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
- [ ] Node defaults and per-port field-level overrides resolve deterministically.
- [ ] `block` remains cooperative and lossless without occupying executor workers.
- [ ] `drop_oldest`, `drop_newest`, and `latest` have deterministic, tested behavior.
- [ ] Drop counters and diagnostics distinguish each lossy cause per input port.
- [ ] Tests cover overflow with `sync`, `immediate`, `sync_set`, and `batch` wherever valid.
- [ ] Tests cover timestamp gaps/bounds, stream close, cancellation, shutdown, and reservation rollback.
- [ ] Tests preserve pop-at-claim, lock ordering, batch aligned-tuple accounting, and special-input semantics.
- [ ] Global `max_queued_packets` behavior remains independent and unchanged.
- [ ] Schema, Rust config/preflight, Studio, SDK docs, examples, fixtures, and conformance tests agree.
- [ ] Old `fixed_size` YAML fails clearly; no legacy compatibility or migration path remains.
- [ ] Core ABI v6 and Plugin ABI v3 remain unchanged.

## Implementation sequence

1. Complete this ADR review and resolve all comments before implementation.
2. Update the Rust configuration model and preflight validation; remove `fixed_size` parsing.
3. Implement the unified per-port overflow dispatcher while preserving cooperative reservation for `block`.
4. Add deterministic unit and integration tests for queue semantics, timestamp alignment, batch behavior, cancellation, shutdown, and concurrency.
5. Update JSON schema, Studio, SDK documentation, examples, fixtures, and configuration conformance tests together.
6. Run the full Rust, C/C++, Python, Studio, and release compatibility suites.
7. Update the canonical ADR index/design record and mark ADR #19 superseded only when this proposal is accepted.

## Scheduler-grounded implementation contract

The current implementation provides concrete compatibility constraints for the resolved design decisions above. The following sections record the Scheduler-grounded rationale and executable invariants for those decisions; they do not reopen the decisions.

### A. Lossy dispatch is per-port and packet-ordered, not globally atomic

For each consumer input port, process the producer batch in its original arrival order. Apply that port's configured overflow rule to each packet before considering the next packet. Once the producer flush passes reservation preflight for every `block` destination, lossy destinations may have different outcomes at different consumers. A blocked `block` destination still defers the entire producer flush, including delivery to lossy destinations; partial fan-out commit is out of scope.

This preserves the current `fixed_size` behavior, where each packet is appended in order and the oldest queued packet is evicted whenever capacity is reached. For a batch larger than capacity, `drop_oldest` retains the final `capacity` packets, while `drop_newest` retains the earliest packets that fit. `latest` clears the queue whenever an arrival finds it full, then processes subsequent arrivals normally; those later packets may refill the queue. `block` remains distinct: its existing producer flush reservation is all-or-nothing across affected consumers.

The implementation must continue to move evicted/rejected payload destruction outside scheduler and queue locks. For `drop_newest`, the rejected incoming packet itself must be retained in the deferred-disposal collection until after lock release; merely counting the drop and letting the local packet value fall out of scope while the queue lock is held is not sufficient.

### B. Advance the input bound for the full dispatched timestamp range

For a non-cancelled, non-error dispatch accepted by the consumer enqueue path, advance that input port's bound to `last_dispatched_timestamp.next_allowed_in_stream()`, regardless of whether the overflow policy retained every packet, some packets, or none. The bound describes what timestamp may arrive in the future; it is not a statement that every earlier packet remains queued.

If enqueue is rejected because the graph is cancelled or has failed, do not advance the consumer input bound. Preserve the existing special-register close/retirement semantics and stream-close transition to `done()`.

### C. Preserve exact timestamp alignment; missing packets are absent, never positionally substituted

No new positional zip rule is needed. The existing `sync_align` selects the minimum queued timestamp and uses empty-port bounds to prove that no earlier packet can still arrive. Claim then uses `pop_if_timestamp(ts)`; a port with a later timestamp contributes no packet for this invocation. `sync_set` applies the same rule independently per group, and `batch_readiness` repeatedly applies the same alignment rule to construct aligned tuples.

Therefore, asymmetric drops create timestamp gaps, not permission to pair adjacent queue entries. Tests must cover both queue orders and mixed per-port policies, proving that a port holding timestamp T+1 is never consumed as a substitute for a missing timestamp T.

### D. Capacity counts queued backlog, with reservations added only for cooperative block

For lossy policies, capacity bounds packets currently queued at the input port. Eviction may remove only queued packets. Producer staging is not part of that consumer queue, and packets already claimed by the Scheduler are no longer backlog and cannot be evicted (ADR #30).

For `block`, preserve the current stronger accounting: `queued + reserved + incoming` must fit before the producer flush is committed. Reservations represent slots promised to a producer flush but not yet enqueued. Rollback releases reservations and publishes the capacity generation. No lossy policy may consume, evict, or invalidate another producer's reservations.

This policy-dependent accounting must be explicit in configuration documentation and diagnostics rather than presented as one ambiguous queue-depth number.

## Resolved design decisions

The four Scheduler-level questions below have been resolved into the proposed implementation contract. They are no longer open implementation questions; the conformance tests in the next section are the acceptance evidence.

### 1. Multi-packet enqueue and dispatch atomicity

Lossy policies are applied independently to each arriving packet in original order at each consumer input port. A producer flush is not atomic with respect to lossy acceptance: a port may accept a prefix, evict older queued packets, clear its backlog, or reject a suffix according to its own policy.

The producer flush admission boundary remains atomic for every `block` destination. If any required `block` reservation fails, no consumer in that flush (including lossy consumers in a mixed fan-out) receives the flush. Once all required `block` reservations succeed, each lossy consumer applies its own packet-ordered policy. Partial fan-out delivery across a blocked `block` destination is explicitly out of scope.

Any packet evicted from a queue or rejected by `drop_newest` must be moved into a deferred-disposal collection. Its destructor must run only after both the consumer scheduler lock and input queue lock are released. This applies to cloned packets and packets transferred from producer staging; a rejected owned packet must not be implicitly dropped inside the queue critical section.

### 2. Timestamp-bound advancement after drops

For a non-cancelled, non-error dispatch accepted by the consumer enqueue path, advance that input port's bound to `last_dispatched_timestamp.next_allowed_in_stream()`, regardless of whether the overflow policy retained every packet, some packets, or none. The bound describes what timestamp may arrive in the future; it does not assert that every earlier packet remains queued.

If enqueue is rejected because cancellation or graph error is observed under the queue lock, do not advance the consumer input bound and do not count an overflow drop. Preserve special-register close/retirement semantics and stream-close transition to `done()`. Empty dispatches do not advance a bound.

### 3. Timestamp alignment under mixed per-port policies

Preserve exact timestamp alignment. `sync` selects the minimum queued timestamp and uses empty-port bounds to prove that no earlier packet can still arrive; claim uses `pop_if_timestamp(ts)`. A later packet is never substituted for a missing timestamp. `sync_set` applies the same rule independently to each group. `batch` repeatedly applies the same alignment rule to build aligned tuples; per-port item counts may differ.

A dropped timestamp is an absent packet, not a tombstone and not permission to positionally zip queues. Existing bound advancement is the proof that an absent earlier timestamp cannot arrive later. No new stale-packet pruning algorithm is introduced by this ADR; the current readiness/claim rules remain authoritative and must be covered by regression tests.

### 4. Capacity accounting, reservations, and pop-at-claim

For lossy policies, capacity bounds packets currently queued at the input port. Only queued packets are eligible for eviction. Producer staging, reserved slots, and packets already removed by Scheduler claim are not lossy queue backlog and cannot be evicted.

For `block`, preserve the current stronger accounting: `queued + reserved + incoming <= capacity` before the producer flush is committed. Reservation rollback releases exactly its own slots and publishes the capacity generation. Lossy policies never reserve, consume, evict, or invalidate another producer's reservations.

A successful claim immediately frees a queue slot under the existing pop-at-claim contract. Queue capacity is not a bound on the number of packets already claimed into active invocations, nor on producer-side staging. The graph-wide `max_queued_packets` remains a separate global guard.

## Adversarial scenario matrix (proposed conformance tests)

The following cases make the proposed rules executable. Timestamps are strictly increasing per producer edge. Queue contents are shown oldest to newest; the bound is the first timestamp that may still arrive.

### 1. Oversized lossy dispatch

With capacity 3 and an initially empty queue, dispatch `[10, 20, 30, 40, 50]` in one producer flush:

| Policy | Final queue | Dropped packets | Bound after accepted dispatch |
|---|---|---:|---:|
| `drop_oldest` | `[30, 40, 50]` | 2 | 51 |
| `drop_newest` | `[10, 20, 30]` | 2 | 51 |
| `latest` | `[40, 50]` | 3 | 51 |

For `latest`, the arrival `40` finds the queue full, clears `[10, 20, 30]`, and is enqueued. `50` then fits, so the final queue is `[40, 50]`. A later arrival `60` fills the third slot; arrival `70` would overflow again, clear `[40, 50, 60]`, and leave `[70]`. Thus `latest` means clear the current backlog on each overflow event, not unconditionally retain only the final packet of an entire producer flush. Every packet removed by such a clear contributes to the drop count.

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

### 4. Claim racing with lossy eviction

Use a barrier-controlled test to race `try_claim` against `drop_oldest` and `latest` dispatch on the same consumer. Destructive dispatch and claim must serialize under `consumer sched -> queue`; exactly one order wins. A packet already popped by claim is not in the queue and cannot be evicted. For `drop_newest`, the queue lock alone must atomically decide whether an arrival fits or is rejected; rejection must not mutate the existing prefix.

### 5. Cancellation and close

- If cancellation/error is observed by `enqueue_impl` under the queue lock, the dispatch is rejected: queue contents and input bound remain unchanged, and no overflow drop is recorded.
- If enqueue succeeds and cancellation happens afterwards, the accepted dispatch retains its queue/drop accounting and advances the bound through its last timestamp.
- A close/terminal transition must preserve the existing `done()` bound semantics and must not be overwritten by a later accepted send to a closed/retired special input.

### 6. Reservation rollback and capacity

Race two producer flush reservations against one bounded `block` queue, then force one flush to roll back. The invariant is `queued + reserved <= capacity` at every observable reservation point; rollback releases exactly its own reservation and publishes the capacity generation so a waiter can retry. Lossy policies never evict reservations or producer staging.

## Additional resolved configuration decisions

### `latest` capacity semantics

Keep capacities greater than one valid. `latest` is intentionally distinct from `drop_oldest`: when a new packet arrives to a full queue, it clears the entire queued backlog and enqueues that packet; subsequent packets in the same producer flush may fill the now-empty queue until it fills again. Requiring capacity 1 would make `latest` behaviorally identical to `drop_oldest` at that port and erase the distinction this policy is intended to provide.

### Batch capacity validation

Preserve the existing preflight behavior for the new overflow policies: for a single forward driving input, a finite effective queue capacity smaller than `batch.size` remains a hard preflight error. For multiple driving inputs, retain the existing diagnostic warning when a finite port capacity is below batch size, because a statically valid aligned batch can contain fewer packets on a particular port when timestamps are absent there. This avoids introducing a policy-dependent loophole in the current Batch queue-stall guard.

### Field-level inheritance

Adopt independent inheritance for `packets` and `overflow`: an omitted per-port field inherits only that field from the node default; an explicit per-port `packets: 0` means unbounded even when the node default is bounded. Resolve the effective pair once during graph preflight and keep it immutable for the run.

## Implementation readiness map

The design is sufficiently specified to begin implementation once the ADR is accepted. The following file-level map is the execution contract; implementation must not broaden the ABI or alter unrelated scheduler behavior.

### Core configuration and preflight

- `lmflow/core/src/config.rs`
  - Add a snake-case `OverflowPolicy` enum with `Block` as the default.
  - Add node-default `input_queues.overflow` and optional per-port `overflow`; keep `packets` inheritance independent.
  - Resolve an immutable effective `{ capacity, overflow }` for each ordinary forward input.
  - Reject lossy policy with effective unbounded capacity, unknown port names, every explicit generic per-port entry on back-edge/sticky ports, and non-default queue settings on inline `block` stages.
  - Remove `fixed_size` from accepted `input_policy.type` values. Keep `input_policy.capacity` only for Batch.
  - Preserve the single-forward-input Batch hard build rejection and multi-forward-input diagnostic warning.
- `docs/lmflow-config.schema.json`
  - Remove `fixed_size` from the input-policy enum and its node `oneOf` branch.
  - Add `overflow` enum/default surface to `inputQueues` and per-port limits, including nullable/inherited per-port fields.
  - Keep `blockInputQueues` constrained to unbounded capacity, no per-port entries, and `overflow: block`.
  - Update schema/config parity tests and add enum/inheritance/invalid-combination schema cases.

### Runtime and scheduler

- `lmflow/core/src/graph/node.rs`
  - Store the resolved overflow policy on each ordinary forward `InputPort`; keep back-edge/sticky paths special.
  - Replace the single `lossy_cap` behavior with explicit `block`, `drop_oldest`, `drop_newest`, and `latest` enqueue handling.
  - Return both evicted queued packets and rejected incoming packets for deferred disposal. Update byte/global accounting only for packets that actually entered or left the queue.
- `lmflow/core/src/graph/backpressure.rs`
  - Make reservation admission consult the destination port's effective policy. Reserve only `block` ports; lossy ports bypass reservations and the `count > capacity` hard error.
  - Preserve producer-flush-wide reservation rollback and the existing worker-yield/wakeup path.
  - Add internal per-port counters for each lossy cause; reset them with the existing input queue statistics. Do not add these fields to `LMFlowInputQueueStats`.
- `lmflow/core/src/graph/scheduler.rs`
  - Select destructive queue behavior per destination port, serialize it with claim using `consumer sched -> queue`, and preserve fan-out order.
  - Advance bounds only for enqueue paths accepted under the queue lock, including accepted dispatches where all arrivals were dropped; do not advance on cancellation/error rejection.
  - Preserve the edge-level aggregate `dropped_count` and rate-limited diagnostics; report node/port/policy/cause.
- `lmflow/core/src/graph.rs`, FFI diagnostics, Python and Web bindings
  - Keep the existing public edge aggregate and all C ABI structs/functions unchanged. Per-port cause counters remain internal unless a later ABI ADR explicitly changes this constraint.

### Tests and compatibility surfaces

- Configuration: `lmflow/core/tests/config_preflight.rs`, `lmflow/core/src/config.rs` schema tests, and `lmflow/core/tests/internal_backpressure.rs`.
- Queue behavior: unit tests around `InputPort::enqueue_impl` plus integration coverage for all four policies, oversized batches, per-port inheritance, mixed fan-out, Batch, `sync`, `immediate`, and `sync_set`. Explicitly prove that a `drop_newest` rejected payload destructor can re-enter graph APIs without deadlocking.
- Concurrency/lifecycle: extend `lmflow/core/tests/payload_destructor_reentry.rs` for rejected `drop_newest` payloads; extend cancellation, close, reservation rollback, pop-at-claim and soak/stress coverage.
- Update current configuration examples and docs that teach `fixed_size`: RTSP, voice assistant, Python real-time pipeline, Android CameraX, iOS AVFoundation, HarmonyOS CameraX, RTSP plugin examples, C/C++ guide, Core README, English/Chinese README, design doc, header comments, Python `dropped_count` docstring, and agent skill references.
- Preserve historical release records and benchmark reports as historical evidence; do not rewrite old changelog/qualification claims merely to erase the old name.
- LMFlow Studio uses the real Core parser through `studio-wasm`, but pins Core by Git revision in `lmflow-ai/studio/crates/studio-wasm/Cargo.toml`. Studio currently pins Core revision `4e6522b2cd4a216949a69ca52e2a0b028cc77054`. After Core merges, bump that exact Git dependency revision to the merged Core commit, rebuild WASM, and run Studio validation/build tests. The YAML playground has no separate queue-policy schema to maintain; Core `GraphConfig::from_yaml` remains the source of truth.

### Non-goals and release boundary

- No C ABI or Plugin ABI change; Core ABI v6 and Plugin ABI v3 remain unchanged.
- No legacy `fixed_size` parser, migration, fallback, or deprecation window.
- No partial fan-out commit across a blocked `block` destination.
- No byte-based queue capacity, global-watermark redesign, or change to back-edge/sticky semantics.
- Do not mark ADR #19 superseded or close Issue #670 until the ADR is accepted and implementation is merged.

## Maintainer sign-off

The following choices are specified as the implementation contract and are not open engineering questions:

- `latest` clears the entire queue only when an arrival finds it full; subsequent arrivals may refill the configured capacity.
- The existing single-forward-input Batch hard preflight rejection and multi-forward-input diagnostic warning remain unchanged for every overflow policy.
- `packets` and `overflow` inherit independently from node defaults to per-port overrides.
- A lossy effective policy requires a finite effective packet capacity.
- `block` reservation admission remains producer-flush-wide; lossy fan-out is independently applied only after that admission succeeds.

Maintainer review may still request changes before ADR acceptance. No implementation should begin from an older copy of this document; this ADR and its conformance matrix are the source of truth.
