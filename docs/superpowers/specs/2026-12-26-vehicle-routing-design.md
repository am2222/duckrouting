# Vehicle routing functions

Status: approved 2026-12-26. If OR-Tools cannot be made to build on a platform,
that platform ships without these functions.

## Why

duckrouting covers 90 of pgRouting's 93 functions. The three missing ones are
vehicle routing, left out because pgRouting's code is GPL. OR-Tools
(Apache-2.0) removes that obstacle. Once the solver is in the extension, people
also want to plan real delivery days, which pgRouting's three functions are too
narrow for.

## Goals

1. pgRouting's three functions, close enough that existing SQL mostly just
   needs the function renamed.
2. One dispatch function for real plans, sharing the same solver code.

## Non-goals

- Reproducing pgRouting's routes row for row. The solver is different.
- Live re-planning, traffic by time of day, several time windows per stop.
- Other OR-Tools solvers (see "Later").

**Anti-goals:** returning a plan that breaks a rule without saying so;
accepting an option that does nothing; copying anything from pgRouting's GPL
source. Only its documentation, examples and sample data (CC BY-SA) are used.

## Approaches

- **A. pgRouting's inputs and outputs, own solver options.** Honest options,
  but queries passing `max_cycles` or `initial_sol` need editing.
- **B. Match every option.** No edits, but the options would not do what
  pgRouting documents.
- **C. A general dispatch function.** Most useful, but wider.

Chosen: A and C, on one solver core. A is built first because it has published
answers to check the core against.

## Functions

### Stage 1: `duckrouting_pick_deliver`, `duckrouting_pick_deliver_euclidean`

    duckrouting_pick_deliver(orders_sql, vehicles_sql, matrix_sql, [factor, time_limit])
    duckrouting_pick_deliver_euclidean(orders_sql, vehicles_sql, [factor, time_limit])

Columns in brackets are optional.

- Orders: `id, demand, p_open, p_close, [p_service], d_open, d_close, [d_service]`
  plus `p_node_id, d_node_id`, or `p_x, p_y, d_x, d_y` for the Euclidean form.
- Vehicles: `id, capacity, start_open, start_close, [start_service], [end_open],
  [end_close], [end_service]` plus `start_node_id, [end_node_id]`, or
  `start_x, start_y, [end_x, end_y]`. Missing end columns take the start's value.
- Matrix: `start_vid, end_vid, agg_cost`, read by the existing `LoadCostMatrix`.
- `factor` (default 1) multiplies distance to give travel time.

Result: `seq, vehicle_seq, vehicle_id, stop_seq, stop_type, [stop_id], order_id,
cargo, travel_time, arrival_time, wait_time, service_time, departure_time`.
`stop_id` is only in the matrix form, as in pgRouting's published example.
Whole-number columns are `BIGINT`, the rest `DOUBLE`.

`stop_type` is 1 start, 2 pickup, 3 delivery, 6 end, -1 summary. The last row is
the summary: `vehicle_seq` -2; `vehicle_id` and `stop_seq` hold the violation
counts, always 0 here; `stop_id`, `order_id`, `cargo` and `arrival_time` are -1;
the time columns hold totals. `order_id` is -1 at start and end rows.

Vehicles arrive at their start at time 0, wait until `start_open`, then leave.
Unused vehicles produce no rows. The plan uses as few vehicles as it can, then
the least total time (travel + wait + service).

### Stage 2: `duckrouting_vrp_one_depot`

    duckrouting_vrp_one_depot(orders_sql, vehicles_sql, matrix_sql, depot_id, [time_limit])

pgRouting's page for this function says "TBD", so its example and sample data
are the reference.

- Orders: `id, order_unit, open_time, close_time, service_time`. The row whose
  `id` is `depot_id` is the depot; its window is every vehicle's shift.
- Vehicles: `vehicle_id, capacity`. Matrix: `src_id, dest_id, traveltime`.
- The depot's `service_time` is loading time before each vehicle leaves. A
  depot `order_unit` other than 0 is an error. Other extra columns are ignored.

Result: `oid, opos, vid, tarrival, tdepart`. Each vehicle has a depot row
(`oid` -1), one row per order loaded there at the shift's opening time, one row
per delivery, and a closing depot row. The last row is `-1, 0, 0, -1, total`,
where total is the sum of the vehicles' closing times. Times are `DOUBLE`; the
example shows whole numbers. Same objective as stage 1.

### Stage 3: `duckrouting_vrp`

    duckrouting_vrp(orders_sql, vehicles_sql, matrix_sql, [factor, time_limit])

This feature list was proposed and approved without a specific use case behind it.

- Orders: `id, [demand], [p_node_id, p_open, p_close, p_service],
  [d_node_id, d_open, d_close, d_service], [penalty], [vehicle_ids]`
  - Pickup only, delivery only, or both; at least one node must be non-NULL.
    Delivery-only goods are on board from the start; pickup-only goods stay on
    board to the end.
  - `penalty` makes an order optional: it may be left out at that cost. NULL
    means it must be served.
  - `vehicle_ids` (`BIGINT[]`) limits which vehicles may serve it.
- Vehicles: `id, start_node_id, [end_node_id], [capacity], [start_open],
  [end_close], [max_duration], [fixed_cost], [break_open, break_close,
  break_duration]`
  - Each vehicle has its own start and end, so several depots need nothing extra.
  - A NULL `end_node_id`, or no such column, means the route ends at its last
    stop. This differs from stage 1, where it means "return to start".
  - One break per vehicle; it starts between `break_open` and `break_close`. The
    driver neither drives nor serves during it. It may fall before the route
    starts or after it ends, so a route over by 11:00 needs no noon break. Then
    it has no row and does not count towards `max_duration`; inside the route it
    has a row and does count.
  - A break may interrupt a drive. Its row then has a NULL `node_id` and the
    `travel_time` driven so far; the next stop's row has the rest.
- Matrix: `start_vid, end_vid, agg_cost, [travel_time]`. `agg_cost` is what is
  minimised. `travel_time` drives the clock and defaults to `agg_cost * factor`;
  `factor` never applies to a given `travel_time`.
- Missing or NULL limits mean no limit. Missing demand and service are 0.

The plan minimises `agg_cost` + `fixed_cost` of used vehicles + `penalty` of
orders left out. Time only limits the plan; it is not part of the cost. Once the
routes are chosen, each vehicle finishes as early as it can, then leaves as late
as that finish allows, so it does not leave early only to wait.

Result: `seq, vehicle_id, stop_seq, stop_type, node_id, order_id, cargo, cost,
travel_time, arrival_time, wait_time, service_time, departure_time`.
`stop_type` is text: `start`, `pickup`, `delivery`, `break`, `end`,
`unassigned`. Orders left out come last as `unassigned`, with NULL vehicle and
times and `cost` holding the penalty. Values that do not apply are NULL. There
is no summary row. `fixed_cost` is the `cost` of the vehicle's `start` row, so
`sum(cost)` is exactly what the plan minimised.

## Shared behaviour

- **Repeatable by default.** Without `time_limit` the search does a fixed number
  of steps. It uses no clock and no random seed.
- **`time_limit`** (seconds, above 0) keeps searching for a better plan until
  then, so results can vary between machines.
- **Cancelling** a query stops the solver.
- **No plan found** is an error. A second pass that allows orders to be left out
  either finds a full plan, which is returned, or names orders that did not
  fit. The message says "no plan was found", not "none exists", unless one order
  alone breaks a limit (such as demand above every capacity).
- **Bad input** is an error naming the row: duplicate ids, NULL in a required
  column, negative or non-finite numbers, a window closing before it opens, an
  unknown node or vehicle id. Coordinates may be negative.
- **A pair missing from the matrix** is unreachable, never free. A node to
  itself is 0. Duplicate pairs take the cheapest.
- **No orders** gives no vehicle rows; stages 1 and 2 still return the summary.

## Structure

- `src/vrp_solver.cpp` and `src/include/duckrouting/vrp_solver.hpp`: plain
  structs in, routes out. The only file that includes OR-Tools headers.
- `src/vrp.cpp`: reads the queries, checks input, fills the structs and shapes
  the rows. Follows `src/tsp.cpp`.

OR-Tools works in whole numbers. Times and amounts are scaled up (by up to
1,000,000, less if the numbers would overflow). Travel, service and demand round
up; closing times and capacity round down. A returned plan is therefore valid in
the original numbers; one that fits by less than about a millionth per stop may
be missed. With breaks the unit is coarser, because OR-Tools' break scheduler
takes no number above 1e8. Before rounding, values within floating-point noise of a whole number
snap to it, so 0.1 stays exact. Reported times are recomputed from the original
numbers.

## Checking it

- A reusable SQL check on every result: each order once, pickup before delivery
  on the same vehicle, capacity, windows, and times that add up.
- pgRouting's examples, which are small enough to solve exactly. The default
  search must reach the best answer (within 0.001) on all three: 2 vehicles and
  34 (matrix), 2 and 30.4787 (Euclidean), 2 and 368.75 (one depot, where
  pgRouting's own answer is 3 vehicles and 460). If it does not, strengthen the
  default search rather than loosen the test.
- `lc101` run by hand, not committed: pgRouting gets 854.54, best known 828.94.
- Small stage 3 cases with answers known by hand, one per feature.
- Every error above, cancelling, and the same result twice.
- Existing CI on every platform.

## Also in this work

- Remove `duckrouting_ortools_selftest` in stage 1.
- Ship licence notices for OR-Tools and its dependencies.
- Add `docs/functions/vehicle-routing.md`, and update the README and the
  function catalog, which say these functions are left out by choice.

## Later, each with its own design

- Better `duckrouting_tsp` tours. Today's are only guaranteed to be within twice
  the best.
- Assignment: match drivers to jobs at the lowest total cost.
- Facility location: choose which depots to open.
