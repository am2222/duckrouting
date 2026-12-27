# Vehicle routing

Who goes where, in which order, and when: routes for a fleet that respect
capacities and opening times. The solver is
[OR-Tools](https://developers.google.com/optimization/routing).

| You have | Use |
| --- | --- |
| Goods to pick up in one place and deliver to another | [`duckrouting_pick_deliver`](#duckrouting-pick-deliver) |
| The same, with coordinates and no road network | [`duckrouting_pick_deliver_euclidean`](#duckrouting-pick-deliver-euclidean) |
| Everything leaving one depot | [`duckrouting_vrp_one_depot`](#duckrouting-vrp-one-depot) |
| Optional orders, breaks, several depots, costs per vehicle | [`duckrouting_vrp`](#duckrouting-vrp) |

The first three follow pgRouting. `duckrouting_vrp` has no pgRouting equivalent.

::: warning A good plan, not a proven best one
These problems are too hard to solve exactly beyond a few dozen stops. Without a
time limit the search does a fixed amount of work and gives the same plan every
time. A `time_limit` in seconds keeps looking until then, which can find a better
plan, but the result may differ between machines.

Around 100 stops usually take under a second. 1,000 stops can take a minute or
more, so set a `time_limit` there. Interrupting the query stops the search.
:::

A plan that breaks a limit is never returned. If none is found, the query fails
and names orders that did not fit. That does not prove there is none: try a
longer `time_limit`, or more vehicles.

## Travel times from a road network

The matrix is what [`duckrouting_dijkstra_cost_matrix`](/functions/dijkstra)
returns, for every place a vehicle or an order uses. Save it as a table first,
because the queries passed to a table function must be plain strings:

```sql
CREATE TABLE matrix AS SELECT * FROM duckrouting_dijkstra_cost_matrix(
  'SELECT id, source, target, cost, reverse_cost FROM edges', [3, 7, 10, 11, 12, 15, 16]);
```

A pair missing from the matrix cannot be driven. One-way costs are respected.

A plan that would arrive at the very instant a place closes can be missed when
the times are not whole numbers: each step is rounded up by at most a millionth,
or for vehicles with a break by about a ten-millionth of the length of the plan.

All times are numbers counted from the same moment, such as minutes since
midnight, in the same unit as the travel times.

## duckrouting_pick_deliver

```sql
TABLE duckrouting_pick_deliver (orders_sql VARCHAR, vehicles_sql VARCHAR, matrix_sql VARCHAR,
                                factor => 1, time_limit => DOUBLE)
```

Uses as few vehicles as it can, then the least total time spent travelling,
waiting and serving. `factor` multiplies the matrix to give travel times.

**Orders:** `id`, `demand`, `p_node_id`, `p_open`, `p_close`, `d_node_id`,
`d_open`, `d_close`, and optionally `p_service`, `d_service` (default 0).

**Vehicles:** `id`, `capacity`, `start_node_id`, `start_open`, `start_close`, and
optionally `start_service`, `end_node_id`, `end_open`, `end_close`,
`end_service`, which default to the start's values.

**Matrix:** `start_vid`, `end_vid`, `agg_cost`.

```sql
CREATE TABLE orders AS SELECT * FROM (VALUES
  (1, 10, 10, 2, 10, 3,  3, 6, 15, 3),
  (2, 20, 16, 4, 15, 2, 15, 6, 20, 3),
  (3, 30,  7, 2, 10, 3, 12, 3, 20, 3))
  t(id, demand, p_node_id, p_open, p_close, p_service, d_node_id, d_open, d_close, d_service);
CREATE TABLE vehicles AS SELECT * FROM (VALUES (1, 50, 11, 0, 50), (2, 50, 11, 0, 50))
  t(id, capacity, start_node_id, start_open, start_close);

SELECT vehicle_id, stop_type, stop_id, order_id, cargo, arrival_time, wait_time, departure_time
FROM duckrouting_pick_deliver('FROM orders', 'FROM vehicles', 'FROM matrix');
-- → vehicle_id  stop_type  stop_id  order_id  cargo  arrival_time  wait_time  departure_time
-- →          1          1       11        -1    0.0           0.0        0.0             0.0
-- →          1          2        7         3   30.0           1.0        1.0             5.0
-- →          1          3       12         3    0.0           7.0        0.0            10.0
-- →          1          2       16         2   20.0          12.0        0.0            14.0
-- →          1          3       15         2    0.0          15.0        0.0            18.0
-- →          1          6       11        -1    0.0          20.0        0.0            20.0
-- →          2          1       11        -1    0.0           0.0        0.0             0.0
-- →          2          2       10         1   10.0           3.0        0.0             6.0
-- →          2          3        3         1    0.0           9.0        0.0            12.0
-- →          2          6       11        -1    0.0          14.0        0.0            14.0
-- →          0         -1       -1        -1   -1.0          -1.0        1.0            34.0
```

`stop_type` is 1 for the start, 2 a pickup, 3 a delivery, 6 the end and -1 the
summary. The result also has `seq`, `vehicle_seq`, `stop_seq`, `travel_time` and
`service_time`. `cargo` is what is on board when leaving.

The last row is the summary, with `vehicle_seq` -2 and totals in the time
columns. pgRouting counts broken limits in its `vehicle_id` and `stop_seq`; here
they are always 0.

### Differences from pgRouting

- `max_cycles` and `initial_sol` tune pgRouting's own algorithm and are not
  accepted. Use `time_limit`.
- pgRouting can return a plan that breaks a limit. Here that is an error.
- Routes can differ where several are equally good.

## duckrouting_pick_deliver_euclidean

```sql
TABLE duckrouting_pick_deliver_euclidean (orders_sql VARCHAR, vehicles_sql VARCHAR,
                                          factor => 1, time_limit => DOUBLE)
```

The same with straight-line distances. Orders have `p_x`, `p_y`, `d_x`, `d_y`
instead of node ids; vehicles have `start_x`, `start_y` and optionally `end_x`,
`end_y`. The result has no `stop_id`.

```sql
SELECT vehicle_id, stop_type, order_id, arrival_time, departure_time
FROM duckrouting_pick_deliver_euclidean(
  'SELECT 1 AS id, 5 AS demand, 0 AS p_x, 3 AS p_y, 0 AS p_open, 20 AS p_close,
                                4 AS d_x, 3 AS d_y, 0 AS d_open, 20 AS d_close',
  'SELECT 1 AS id, 10 AS capacity, 0 AS start_x, 0 AS start_y, 0 AS start_open, 20 AS start_close');
-- → vehicle_id  stop_type  order_id  arrival_time  departure_time
-- →          1          1        -1           0.0             0.0
-- →          1          2         1           3.0             3.0
-- →          1          3         1           7.0             7.0
-- →          1          6        -1          12.0            12.0
-- →          0         -1        -1          -1.0            12.0
```

## duckrouting_vrp_one_depot

```sql
TABLE duckrouting_vrp_one_depot (orders_sql VARCHAR, vehicles_sql VARCHAR, matrix_sql VARCHAR,
                                 depot_id BIGINT, time_limit => DOUBLE)
```

**Orders:** `id`, `order_unit`, `open_time`, `close_time`, `service_time`. The row
whose `id` is `depot_id` is the depot. Its opening times are every vehicle's
shift, its `service_time` is loading time before leaving, and its `order_unit`
must be 0.

**Vehicles:** `vehicle_id`, `capacity`. **Matrix:** `src_id`, `dest_id`,
`traveltime`.

```sql
SELECT * FROM duckrouting_vrp_one_depot(
  'SELECT * FROM (VALUES (1, 0, 0, 99, 0), (2, 5, 0, 99, 1)) t(id, order_unit, open_time, close_time, service_time)',
  'SELECT 1 AS vehicle_id, 10 AS capacity',
  'SELECT * FROM (VALUES (1, 2, 4.0), (2, 1, 4.0)) t(src_id, dest_id, traveltime)', 1);
-- → oid  opos  vid  tarrival  tdepart
-- →  -1     1    1       0.0      0.0   leaves the depot
-- →   2     2    1       0.0      0.0   order 2 is loaded
-- →   2     3    1       4.0      5.0   order 2 is delivered
-- →  -1     4    1       9.0      9.0   back at the depot
-- →  -1     0    0      -1.0      9.0   total time
```

`oid` is -1 at the depot. As in pgRouting, each order is listed twice: when it is
loaded and when it is delivered.

## duckrouting_vrp

```sql
TABLE duckrouting_vrp (orders_sql VARCHAR, vehicles_sql VARCHAR, matrix_sql VARCHAR,
                       factor => 1, time_limit => DOUBLE)
```

Finds the cheapest plan: the `agg_cost` driven, plus the `fixed_cost` of each
vehicle used, plus the `penalty` of each order left out. Time limits what is
possible but is not itself a cost.

Only `id`, one node per order and `start_node_id` are required. Leaving out a
column, or a `NULL` in it, means no limit, or 0 for `demand` and service times.

| Orders | |
| --- | --- |
| `id` | |
| `demand` | units on board |
| `p_node_id`, `p_open`, `p_close`, `p_service` | the pickup. Without a delivery, goods stay on board to the end |
| `d_node_id`, `d_open`, `d_close`, `d_service` | the delivery. Without a pickup, goods are on board from the start |
| `penalty` | the order may be left out at this cost. `NULL` means it must be served |
| `vehicle_ids` | a `BIGINT[]` of the vehicles that may serve it |

| Vehicles | |
| --- | --- |
| `id`, `start_node_id` | each vehicle has its own start, so several depots need nothing more |
| `end_node_id` | `NULL` means **the route ends at its last stop** |
| `capacity` | |
| `start_open`, `end_close` | the shift. Vehicles leave as late as they can without finishing later |
| `max_duration` | from leaving to finishing |
| `fixed_cost` | paid if the vehicle is used |
| `break_open`, `break_close`, `break_duration` | one break, starting between the first two. It may interrupt a drive. A route that ends before the break, or starts after it, has none |

**Matrix:** `start_vid`, `end_vid`, `agg_cost`, and optionally `travel_time` for
when the cost to minimise is not the time it takes. Without it, travel time is
`agg_cost * factor`.

Four jobs, one van. Order 4 may be skipped for a penalty of 1, which is cheaper
than the detour:

```sql
CREATE TABLE jobs AS SELECT * FROM (VALUES
  (1, 2, NULL,  7, NULL), (2, 3, NULL, 16, NULL), (3, 1, 15, 12, NULL), (4, 1, NULL, 3, 1.0))
  t(id, demand, p_node_id, d_node_id, penalty);
CREATE TABLE vans AS SELECT 1 AS id, 11 AS start_node_id, 11 AS end_node_id, 5 AS capacity,
  10 AS fixed_cost, 3 AS break_open, 5 AS break_close, 1 AS break_duration;

SELECT vehicle_id, stop_type, node_id, order_id, cargo, cost, arrival_time, departure_time
FROM duckrouting_vrp('FROM jobs', 'FROM vans', 'FROM matrix');
-- → vehicle_id  stop_type   node_id  order_id  cargo  cost  arrival_time  departure_time
-- →          1  start            11      NULL    5.0  10.0           0.0             0.0
-- →          1  delivery          7         1    3.0   1.0           1.0             1.0
-- →          1  break          NULL      NULL    3.0   0.0           3.0             4.0
-- →          1  pickup           15         3    4.0   3.0           5.0             5.0
-- →          1  delivery         16         2    1.0   1.0           6.0             6.0
-- →          1  delivery         12         3    0.0   2.0           8.0             8.0
-- →          1  end              11      NULL    0.0   3.0          11.0            11.0
-- →       NULL  unassigned     NULL         4   NULL   1.0          NULL            NULL
```

`sum(cost)` is what was minimised: `fixed_cost` is on the `start` row and
each penalty on its `unassigned` row. The result also has `seq`, `stop_seq`,
`travel_time`, `wait_time` and `service_time`. The `travel_time` of a break is
how far into the drive it falls; the next row has the rest.
