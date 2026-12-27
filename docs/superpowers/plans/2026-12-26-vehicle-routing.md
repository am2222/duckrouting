# Vehicle Routing Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add `duckrouting_pick_deliver`, `duckrouting_pick_deliver_euclidean`, `duckrouting_vrp_one_depot` and `duckrouting_vrp`.

**Architecture:** One solver file takes plain structs and returns routes; it alone includes OR-Tools. An input file reads and checks the SQL queries. A third file defines the four table functions, which only translate between the two.

**Tech Stack:** C++17, DuckDB 2.0.0, OR-Tools 9.15 routing library, DuckDB sqllogictest.

**Spec:** `docs/superpowers/specs/2026-12-26-vehicle-routing-design.md`. Read it first; column lists, result columns and error rules are there and not repeated here.

## Global Constraints

- **Do not commit, push or stage.** The user commits. Each task ends with its changes in the working tree.
- Never open pgRouting's source or SQL files (GPL). Its docs, docqueries results and sample data are fine.
- Only `src/vrp_solver.cpp` includes OR-Tools headers.
- Errors start with `duckrouting: `. Bad columns throw `BinderException`, bad values `InvalidInputException`.
- Named options go through `AddNamedParameter`; every function is registered through `Documented(...)` with an entry in `src/function_docs.cpp`.
- Without `time_limit`, no clock and no random seed.
- Format C++ with clang-format 11.0.1 through stdin with `--assume-filename=$S/spike/duckdb/src/<file>`; the repo's `.clang-format` link is broken in this worktree.

**Build and test** (`S=/private/tmp/claude-501/s/018081521942/scratchpad`, run from the repo root):

    bash $S/pr.sh
    $S/pr-build/test/unittest --test-dir "$PWD" "test/sql/<file>.test"

Full suite: the same with `"test/sql/*"`.

## Review Focus

1. Clock values as Unix timestamps (about 1.8e9) must not overflow or lose whole seconds. Task 1.
2. Decimal demands that add up exactly to the capacity (ten of 0.1 into 1.0) must fit. Task 1.
3. Two orders at the same node, or an order at the depot's node, must work with zero travel. Task 1.
4. A one-way matrix must be driven in the right direction, not made symmetric as `duckrouting_tsp` does. Task 1.
5. NULL in an optional column must act like a missing column, not like an error or 0. Task 3.

## Files

| File | Purpose |
| --- | --- |
| `src/include/duckrouting/vrp_solver.hpp`, `src/vrp_solver.cpp` | problem and plan structs, `SolveVrp` |
| `src/include/duckrouting/vrp_input.hpp`, `src/vrp_input.cpp` | read and check queries, build the problem |
| `src/vrp.cpp` | the four table functions |
| `test/sql/vrp_pick_deliver.test`, `vrp_one_depot.test`, `vrp.test` | tests |
| `docs/functions/vehicle-routing.md`, `THIRD_PARTY_NOTICES.md` | docs and licences |

---

### Task 1: Solver core and `duckrouting_pick_deliver`

**Files:** create the six source files' first versions and `test/sql/vrp_pick_deliver.test`; modify `CMakeLists.txt`, `src/duckrouting_extension.cpp`, `src/include/duckrouting/graph_functions.hpp`, `src/function_docs.cpp`, `test/sql/duckrouting.test`; delete `src/ortools_selftest.cpp`, `test/sql/ortools.test`.

**Interfaces (produces):**

```cpp
enum class StopKind { Start, Pickup, Delivery, Break, End };
enum class VrpObjective { FewestVehiclesThenTime, Cost };

struct VrpStop { size_t node; double open = 0; double close = INFINITY; double service = 0; };
struct VrpBreak { double open; double close; double duration; };
struct VrpOrder {
	int64_t id;
	double demand = 0;
	bool has_pickup = false, has_delivery = false;
	VrpStop pickup, delivery;
	bool optional = false;
	double penalty = 0;
	bool any_vehicle = true;
	std::vector<size_t> vehicles; // indexes, used when !any_vehicle
};
struct VrpVehicle {
	int64_t id;
	double capacity = INFINITY;
	VrpStop start, end;
	bool open_ended = false;
	double max_duration = INFINITY;
	double fixed_cost = 0;
	bool has_break = false;
	VrpBreak rest;
};
struct VrpProblem {
	size_t node_count;
	std::vector<double> cost, travel_time; // row-major; INFINITY is unreachable
	std::vector<VrpOrder> orders;
	std::vector<VrpVehicle> vehicles;
	VrpObjective objective;
	bool leave_at_open; // stages 1 and 2: never leave later than start.open
};
struct VrpOptions { double time_limit = 0; /* 0: none */ std::function<bool()> interrupted; };
struct VrpPlanStop {
	StopKind kind;
	bool has_order, has_node;
	size_t order, node;
	double cost, cargo, travel_time, arrival_time, wait_time, service_time, departure_time;
};
struct VrpRoute { size_t vehicle; std::vector<VrpPlanStop> stops; };
struct VrpPlan { std::vector<VrpRoute> routes; std::vector<size_t> unassigned; };

VrpPlan SolveVrp(const VrpProblem &problem, const VrpOptions &options);

// vrp_input.hpp
struct VrpColumn { const char *name; duckdb::LogicalType type; bool required; };
//! One vector per row, in the order of `columns`; absent optional columns are NULL.
//! NULL in a required column is an error naming `what` ("orders") and the row number.
std::vector<duckdb::vector<duckdb::Value>> LoadVrpRows(duckdb::ClientContext &, const std::string &sql,
                                                       const char *what, const std::vector<VrpColumn> &columns);
VrpProblem LoadPickDeliver(duckdb::ClientContext &, const std::string &orders_sql, const std::string &vehicles_sql,
                           const std::string &matrix_sql, double factor, std::vector<int64_t> &node_ids);
```

- [ ] **Step 1: Write `test/sql/vrp_pick_deliver.test`.** Data: `edges` as in `tsp.test`, and pgRouting's example:

```sql
CREATE TABLE vehicles AS SELECT * FROM (VALUES (1,50,11,0,50),(2,50,11,0,50))
  t(id,capacity,start_node_id,start_open,start_close);
CREATE TABLE orders AS SELECT * FROM (VALUES
  (1,10,10,2,10,3,3,6,15,3),(2,20,16,4,15,2,15,6,20,3),(3,30,7,2,10,3,12,3,20,3))
  t(id,demand,p_node_id,p_open,p_close,p_service,d_node_id,d_open,d_close,d_service);
CREATE TABLE matrix AS SELECT * FROM duckrouting_dijkstra_cost_matrix(
  'SELECT id, source, target, cost, reverse_cost FROM edges', [3,7,10,11,12,15,16]);
```

Assertions, on a stored `plan` table:

  - Summary row: `vehicle_seq` -2, `vehicle_id` 0, `stop_seq` 0, `stop_type` -1, `departure_time` 34; two distinct `vehicle_id` elsewhere.
  - Rule check, zero rows returned by each: orders not appearing exactly once as type 2 and once as type 3; delivery at a `seq` not after its pickup or on another vehicle; `cargo` above capacity; `arrival_time + wait_time` outside the window; `departure_time <> arrival_time + wait_time + service_time`; `arrival_time <> previous departure_time + travel_time` (all within 1e-6).
  - `factor => 0.5` halves the travel total of an otherwise unconstrained order.
  - Review Focus 1 to 4, each its own small table: windows near 1.8e9 with exact expected arrivals; ten 0.1 demands picked up together before any delivery opens, capacity 1.0; pickup and depot at one node; A to B costing 1 and B to A costing 9, expecting 1.
  - Running the example twice gives identical tables (`EXCEPT` both ways is empty).
  - No orders: one row, the summary, `departure_time` 0.
  - Errors, one `statement error` each: duplicate order id; duplicate vehicle id; NULL demand; negative demand; NaN in the matrix; `p_close < p_open`; order node missing from the matrix; demand above every capacity (message names the order); impossible window (message has `no plan was found` and the order id); a missing matrix pair that is needed; `time_limit => 0`; `max_cycles => 10`; missing `demand` column.

- [ ] **Step 2: Run it.** Expected: fails, `duckrouting_pick_deliver does not exist`.

- [ ] **Step 3: Implement `SolveVrp`.** Decisions:
  - Every stop and every vehicle start and end is its own OR-Tools node mapped to a matrix node. Open ends have zero travel and cost to them.
  - Time dimension: cumul is when service starts; transit is service at the origin plus travel. Load dimension: pickups add, deliveries subtract, start is free so delivery-only goods fit. Report `cargo` from recomputed sums.
  - Horizon: largest finite time in the input, plus all service, breaks, and (stops + 1) times the largest finite travel time. Unreachable pairs take horizon + 1.
  - Scale: the largest power of ten up to 1,000,000 that keeps the total objective below 2^60. If even 1 does not fit, throw `duckrouting: the numbers in this problem are too large`.
  - Rounding as the spec says; snap when within 1e-3 of a whole number after scaling.
  - `FewestVehiclesThenTime`: fixed cost per vehicle of (vehicles x horizon + 1), plus the span of each used route. `Cost`: arc cost plus `fixed_cost`. Penalties use disjunctions; for a pair, put it on the pickup, 0 on the delivery, and force both active or neither.
  - Search without `time_limit`: solve with each of `PATH_CHEAPEST_ARC`, `PARALLEL_CHEAPEST_INSERTION`, `LOCAL_CHEAPEST_INSERTION` and `SAVINGS`, `GREEDY_DESCENT` after each, keep the best, first wins ties. With it: guided local search from the best of those, for the time left.
  - Interrupts: a custom limit calling `options.interrupted`; throw `duckdb::InterruptException` afterwards.
  - Finalizer: minimise each end, then maximise each start (skip when `leave_at_open`, where the start is fixed).
  - If nothing is found: first check each order alone for demand and reachability; then solve again with every required order optional at a penalty above any route cost. A full plan is returned; otherwise throw, listing up to five order ids.
  - Recompute reported times in the original doubles by walking each route from its start.

- [ ] **Step 4: Implement the input and table function**, following `TspBind`, `TspInit` and `TspScan`. Matrix from `LoadCostMatrix`; keep only nodes that are used; smallest duplicate wins; diagonal 0. Stage 1 vehicles arrive at 0 and wait for `start_open`.

- [ ] **Step 5: Register and swap out the self-test.** Declare `duckdb::TableFunctionSet GetPickDeliverFunction();` in `graph_functions.hpp`. Remove every trace of the self-test. Add the function to the list in `duckrouting.test`.

- [ ] **Step 6: Build; run the new test, then the full suite.** Expected: all pass, only the two `spatial` tests skipped. If the 34 is missed, strengthen the search, not the test.

---

### Task 2: `duckrouting_pick_deliver_euclidean`

**Files:** modify `src/vrp_input.*`, `src/vrp.cpp`, registration, docs entry, `duckrouting.test`, `vrp_pick_deliver.test`.

**Interfaces:** consumes `LoadVrpRows`, `SolveVrp`. Produces `VrpProblem LoadPickDeliverEuclidean(duckdb::ClientContext &, const std::string &orders_sql, const std::string &vehicles_sql, double factor)` and `GetPickDeliverEuclideanFunction()`.

- [ ] **Step 1: Add tests.** pgRouting's example: vehicles 1 and 2 at (3,2), capacity 50, open 0 to 50; orders `(1,10,3,1,2,10,3,1,2,6,15,3),(2,20,4,2,4,15,2,4,1,6,20,3),(3,30,2,2,2,10,3,3,3,3,20,3)` as `(id,demand,p_x,p_y,p_open,p_close,p_service,d_x,d_y,d_open,d_close,d_service)`. Expect 2 vehicles and `abs(departure_time - 30.4787086646) < 0.001` on the summary row; the same rule check; no `stop_id` column; negative coordinates accepted; a vehicle with its own `end_x, end_y` finishes there.
- [ ] **Step 2: Run.** Expected: function does not exist.
- [ ] **Step 3: Implement.** Each distinct (x, y) is a node.
- [ ] **Step 4: Run the file, then the full suite.** Expected: pass.
- [ ] **Step 5: Run `lc101` by hand** from pgRouting's sample data, kept in the scratchpad. Report the total beside 854.54 and 828.94, and the run time. Worse than 854.54 means the default search needs work before going on.

---

### Task 3: `duckrouting_vrp_one_depot`

**Files:** the same source files; create `test/sql/vrp_one_depot.test`.

**Interfaces:** produces `VrpProblem LoadOneDepot(duckdb::ClientContext &, const std::string &orders_sql, const std::string &vehicles_sql, const std::string &matrix_sql, int64_t depot_id)` and `GetVrpOneDepotFunction()`. Orders are delivery-only. Read the matrix through `LoadCostMatrix` by wrapping it: `SELECT src_id AS start_vid, dest_id AS end_vid, traveltime AS agg_cost FROM (...)`.

- [ ] **Step 1: Write the test** with the 11 rows, 3 vehicles and straight-line matrix from pgRouting's `solomon_100_rc101.data.pg`, crediting it (CC BY-SA 3.0) in a comment. Assertions:
  - 2 distinct vehicles above 0; last row `-1, 0, 0, -1` and `abs(tdepart - 368.7494) < 0.001`.
  - Every order has exactly two rows, the loading one at the shift's opening time; `opos` counts from 1 per vehicle; every delivery starts inside its window; load per vehicle at most 200.
  - Depot `service_time` 5 with no tight windows moves the first arrival by 5.
  - Errors: depot id not in the orders; depot `order_unit` 10.
  - Review Focus 5, in `vrp_pick_deliver.test`: NULL `p_service` equals leaving the column out, and NULL `end_close` equals `start_close`.
- [ ] **Step 2: Run.** Expected: function does not exist.
- [ ] **Step 3: Implement.** Loading rows follow delivery order.
- [ ] **Step 4: Run the file, then the full suite.** Expected: pass.

---

### Task 4: `duckrouting_vrp`

**Files:** the same source files; create `test/sql/vrp.test`.

**Interfaces:** produces `VrpProblem LoadDispatch(duckdb::ClientContext &, const std::string &orders_sql, const std::string &vehicles_sql, const std::string &matrix_sql, double factor, std::vector<int64_t> &node_ids)` and `GetVrpFunction()`.

- [ ] **Step 1: Write the test.** Nodes are points on a line, cost is the distance, depot at 0 unless said. Each case checks `sum(cost)` and what is listed:

| Case | Setup | Expect |
| --- | --- | --- |
| delivery only | stops at 1, 2, 3 | cost 6; cargo starts at 3, ends at 0 |
| pickup only | same | cost 6; cargo ends at 3 |
| skip | stop at 10, penalty 5 | cost 5; one `unassigned` row with NULL vehicle and times |
| do not skip | stop at 10, penalty 50 | cost 20 |
| skipped pair | pickup 10, delivery 11, penalty 5 | one `unassigned` row |
| vehicle limit | two vehicles, `vehicle_ids` [2] | served by 2 |
| two depots | starts at 0 and 100, stops at 1 and 99 | cost 4 |
| open end | no `end_node_id`, stops 1 to 3 | cost 3; `end` row at node 3 |
| max duration | two vehicles, stops 5 and -5, limit 10 | two routes |
| fixed cost | the same without the limit, `fixed_cost` 100 | one route, cost 120, `start` row cost 100 |
| own travel time | `travel_time` twice the cost, `factor` 9 | cost 6, travel 12 |
| break mid-drive | stop at 10, break opens 5, closes 5, lasts 3 | `break` row, NULL node, travel 5; next row travel 5, arrival 13 |
| break after route | stop at 1, break opens 50 | no `break` row |
| late start | stop at 5 opens at 20 | start departs at 15, wait 0 |

  Errors: both nodes NULL; unknown id in `vehicle_ids`; negative penalty; only some of the three break columns present.
- [ ] **Step 2: Run.** Expected: function does not exist.
- [ ] **Step 3: Implement.** Breaks use `SetBreakIntervalsOfVehicle` with service as the visit time, on used vehicles. `max_duration` is a span limit. NULL break values mean that vehicle has no break; some NULL and some not is an error.
- [ ] **Step 4: Run the file, then the full suite.** Expected: pass.

---

### Task 5: Cancelling, docs, licences

**Files:** create `docs/functions/vehicle-routing.md`, `THIRD_PARTY_NOTICES.md`; modify `docs/.vitepress/config.mts`, `README.md:79-92`, `docs/pgrouting-function-catalog.md:39-61,137-138`.

- [ ] **Step 1: Check cancelling** with a scratchpad Python script on stock DuckDB 2.0.0: 200 orders, `time_limit => 60`, `interrupt()` after 1 s. Expected: the query raises within 1 s and the connection then answers `SELECT 1`. Repeat without `time_limit` on enough orders to run past 1 s.
- [ ] **Step 2: Write the docs page** in the style of `docs/functions/tsp.md`: signatures, columns, one runnable example each with real output, building the matrix from a road network, differences from pgRouting, and that results can vary with `time_limit`. Link it in the sidebar and README table.
- [ ] **Step 3: Rewrite the "left out by choice" text** in the README and catalog, and fill the three catalog rows.
- [ ] **Step 4: Write the notices** from the `copyright` files vcpkg installs for or-tools, abseil, protobuf, re2, bzip2, zlib and Boost. Link it from the README.
- [ ] **Step 5: Final run:** full suite, clang-format and cmake-format checks, `npm run` docs build. Expected: all clean. Report anything not tested on Linux, Windows or WebAssembly.

---

## If a platform cannot build OR-Tools

Only if CI shows it after a real attempt at a fix: restrict `or-tools` in `vcpkg.json` with a `platform` expression, define `DUCKROUTING_VRP` in CMake when `find_package(ortools)` succeeds, guard the three source files and registrations with it, and state the gap in the docs. Ask the user before doing this.
