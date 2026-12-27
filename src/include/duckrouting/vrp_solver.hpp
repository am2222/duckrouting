#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <vector>

namespace duckrouting {

constexpr double kNoLimit = std::numeric_limits<double>::infinity();

enum class StopKind { Start, Pickup, Delivery, Break, End };

//! What makes one plan better than another.
enum class VrpObjective {
	//! As few vehicles as possible, then the least travel, waiting and service
	//! time. This is how pgRouting ranks plans.
	FewestVehiclesThenTime,
	//! The least travel cost, plus the fixed cost of each vehicle used and the
	//! penalty of each order left out.
	Cost
};

//! A place to be, and when. `node` indexes the matrices of a VrpProblem.
//! The window is about when service starts, not when it ends.
struct VrpStop {
	size_t node = 0;
	double open = 0;
	double close = kNoLimit;
	double service = 0;
};

//! A rest that starts between `open` and `close`.
struct VrpBreak {
	double open = 0;
	double close = kNoLimit;
	double duration = 0;
};

//! Goods to move. With only a delivery they are on board from the start of the
//! route; with only a pickup they stay on board to its end.
struct VrpOrder {
	int64_t id = 0;
	double demand = 0;
	bool has_pickup = false;
	bool has_delivery = false;
	VrpStop pickup;
	VrpStop delivery;
	//! An optional order may be left out at the cost of its penalty.
	bool optional = false;
	double penalty = 0;
	//! Indexes of the vehicles that may serve it, unless any may.
	bool any_vehicle = true;
	std::vector<size_t> vehicles;
};

struct VrpVehicle {
	int64_t id = 0;
	double capacity = kNoLimit;
	VrpStop start;
	VrpStop end;
	//! The route ends at its last stop, and `end.node` is not used.
	bool open_ended = false;
	double max_duration = kNoLimit;
	double fixed_cost = 0;
	bool has_break = false;
	VrpBreak rest;
};

struct VrpProblem {
	size_t node_count = 0;
	//! Row-major, node_count by node_count. Infinity means unreachable.
	std::vector<double> cost;
	std::vector<double> travel_time;
	std::vector<VrpOrder> orders;
	std::vector<VrpVehicle> vehicles;
	VrpObjective objective = VrpObjective::Cost;
	//! Vehicles are at their start from time 0 and leave the moment it opens,
	//! as pgRouting's do, rather than leaving later to avoid waiting.
	bool leave_at_open = false;
};

struct VrpOptions {
	//! Seconds to keep looking for a better plan. Without a limit the search
	//! stops at the first plan no single local change improves, which makes the
	//! result repeatable.
	bool has_time_limit = false;
	double time_limit = 0;
	//! Polled during the search; returning true abandons it.
	std::function<bool()> interrupted;
};

struct VrpPlanStop {
	StopKind kind = StopKind::Start;
	bool has_order = false;
	bool has_node = false;
	size_t order = 0;
	size_t node = 0;
	double cost = 0;
	//! On leaving the stop.
	double cargo = 0;
	double travel_time = 0;
	double arrival_time = 0;
	double wait_time = 0;
	double service_time = 0;
	double departure_time = 0;
};

struct VrpRoute {
	size_t vehicle = 0;
	std::vector<VrpPlanStop> stops;
};

struct VrpPlan {
	//! Only the vehicles that are used, in the order they were given.
	std::vector<VrpRoute> routes;
	//! Indexes of the optional orders that were left out.
	std::vector<size_t> unassigned;
};

//! Plans routes with OR-Tools. Throws InvalidInputException when no plan that
//! obeys every limit was found, and InterruptException when interrupted.
VrpPlan SolveVrp(const VrpProblem &problem, const VrpOptions &options);

} // namespace duckrouting
