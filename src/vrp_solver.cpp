#include "duckrouting/vrp_solver.hpp"

#include "duckdb/common/exception.hpp"

#include "ortools/constraint_solver/routing.h"
#include "ortools/constraint_solver/routing_index_manager.h"
#include "ortools/constraint_solver/routing_parameters.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <utility>

namespace duckrouting {

namespace {

namespace ort = operations_research;
using duckdb::InvalidInputException;

//! OR-Tools works in whole numbers, so everything is multiplied up first.
//! Rounding is always against the plan -- journeys get longer, windows and
//! vehicles smaller -- so that a plan it accepts also holds in the original
//! numbers. A value this close to a whole number is taken to be one, or 0.1
//! would stop being exact.
constexpr double kSnap = 1e-3;
//! Slack for comparing times that were added up in a different order.
constexpr double kTolerance = 1e-6;
constexpr double kMaxScale = 1e6;
//! Loads are only ever added up, so they can be finer.
constexpr double kMaxLoadScale = 1e9;
//! OR-Tools' scheduler for breaks takes no number above 1e8.
constexpr double kMaxBreakTime = 5e7;
//! When a way of building a first plan gets stuck, OR-Tools goes on to try every
//! plan there is. This many dead ends in, another way is the better bet.
constexpr int64_t kMaxDeadEnds = 2000;
//! How far to look past the first plan that no local change improves.
constexpr int64_t kExtraSteps = 20000;
//! Objectives stay below this, well clear of int64 overflow.
constexpr double kMaxObjective = 1152921504606846976.0; // 2^60

//! Whole numbers are kept within this, so that adding a few cannot overflow and
//! a "no limit" such as the largest BIGINT converts safely.
constexpr double kMaxWhole = 2305843009213693952.0; // 2^61

int64_t ToWhole(double value) {
	return static_cast<int64_t>(std::max(-kMaxWhole, std::min(kMaxWhole, value)));
}

int64_t ScaleUp(double value, double scale) {
	const double scaled = value * scale;
	const double nearest = std::round(scaled);
	return ToWhole(std::fabs(scaled - nearest) < kSnap ? nearest : std::ceil(scaled));
}

int64_t ScaleDown(double value, double scale) {
	const double scaled = value * scale;
	const double nearest = std::round(scaled);
	return ToWhole(std::fabs(scaled - nearest) < kSnap ? nearest : std::floor(scaled));
}

//! The finest scale at which `largest` still fits.
double ChooseScale(double largest, double finest = kMaxScale, double limit = kMaxObjective) {
	for (double scale = finest; scale >= 1; scale /= 10) {
		if (largest * scale < limit) {
			return scale;
		}
	}
	throw InvalidInputException("duckrouting: the numbers in this problem are too large");
}

double Finite(double value) {
	return std::isinf(value) ? 0 : value;
}

//! One pickup or delivery to visit.
struct Visit {
	size_t order;
	bool is_pickup;
	const VrpStop *stop;
	//! Change in load on serving it.
	double load;
};

//! What a search found, in OR-Tools' indexes and scaled times.
struct Found {
	bool valid = false;
	int64_t objective = 0;
	//! Per vehicle, the visits in order.
	std::vector<std::vector<int64_t>> routes;
	//! Required orders left out, when that was allowed.
	std::vector<size_t> missing;
};

class Solver {
public:
	Solver(const VrpProblem &problem_p, const VrpOptions &options_p)
	    : problem(problem_p), options(options_p), began(std::chrono::steady_clock::now()) {
		DropImpossibleOrders();
		if (visits.empty()) {
			return;
		}
		ChooseUnits();
	}

	VrpPlan Solve() {
		VrpPlan plan;
		plan.unassigned = dropped;
		if (visits.empty()) {
			return plan;
		}
		auto found = Search(false);
		if (!found.valid) {
			// Allow orders to be left out, at a price no route can reach. That
			// either gets past whatever the first search was stuck on, or shows
			// which orders are in the way.
			found = Search(true);
			if (!found.valid) {
				throw InvalidInputException("duckrouting: no plan was found%s",
				                            OutOfTime() ? " within the time limit; try a longer one" : "");
			}
			if (!found.missing.empty()) {
				ThrowUnserved(found.missing);
			}
		}
		Describe(found, plan);
		Verify(plan);
		return plan;
	}

private:
	const VrpProblem &problem;
	const VrpOptions &options;
	const std::chrono::steady_clock::time_point began;

	std::vector<Visit> visits;
	//! Optional orders that no vehicle could ever serve.
	std::vector<size_t> dropped;

	//! Times are counted from here, which keeps clock times such as Unix
	//! timestamps from using up the available range.
	double origin = 0;
	double time_scale = 1;
	double cost_scale = 1;
	double load_scale = 1;
	int64_t horizon = 0;
	int64_t max_load = 0;
	int64_t vehicle_cost = 0;
	int64_t missing_cost = 0;
	//! The most a penalty or fixed cost counts for, scaled.
	double max_extra = 0;
	//! Scaled copies of the matrices.
	std::vector<int64_t> time_matrix;
	std::vector<int64_t> cost_matrix;

	bool ByTime() const {
		return problem.objective == VrpObjective::FewestVehiclesThenTime;
	}

	bool Mandatory(size_t order) const {
		return !problem.orders[order].optional;
	}

	double Remaining() const {
		const std::chrono::duration<double> spent = std::chrono::steady_clock::now() - began;
		return options.time_limit - spent.count();
	}

	bool OutOfTime() const {
		return options.has_time_limit && Remaining() <= 0;
	}

	bool Allowed(const VrpOrder &order, size_t vehicle) const {
		return order.any_vehicle ||
		       std::find(order.vehicles.begin(), order.vehicles.end(), vehicle) != order.vehicles.end();
	}

	//! Sets aside the orders that fail on their own, whatever the routes. A
	//! required one is an error that can say what is wrong with it.
	void DropImpossibleOrders() {
		if (problem.vehicles.empty()) {
			for (size_t i = 0; i < problem.orders.size(); i++) {
				if (Mandatory(i)) {
					throw InvalidInputException("duckrouting: there are orders to serve but no vehicles");
				}
				dropped.push_back(i);
			}
			return;
		}
		for (size_t i = 0; i < problem.orders.size(); i++) {
			auto &order = problem.orders[i];
			double capacity = -1;
			double earliest = kNoLimit;
			for (size_t v = 0; v < problem.vehicles.size(); v++) {
				if (Allowed(order, v)) {
					capacity = std::max(capacity, problem.vehicles[v].capacity);
					earliest = std::min(earliest, problem.vehicles[v].start.open);
				}
			}
			const char *reason = nullptr;
			if (order.demand > capacity) {
				reason = "needs more capacity than any vehicle it may use has";
			} else if ((order.has_pickup && order.pickup.close < earliest) ||
			           (order.has_delivery && order.delivery.close < earliest)) {
				reason = "closes before any vehicle it may use starts";
			}
			if (reason) {
				if (Mandatory(i)) {
					throw InvalidInputException("duckrouting: order %lld %s", static_cast<long long>(order.id), reason);
				}
				dropped.push_back(i);
				continue;
			}
			if (order.has_pickup) {
				visits.push_back(Visit {i, true, &order.pickup, order.demand});
			}
			if (order.has_delivery) {
				visits.push_back(Visit {i, false, &order.delivery, -order.demand});
			}
		}
	}

	void ChooseUnits() {
		const double vehicles = static_cast<double>(problem.vehicles.size());
		const double visit_count = static_cast<double>(visits.size());

		origin = kNoLimit;
		for (auto &vehicle : problem.vehicles) {
			origin = std::min(origin, vehicle.start.open);
			if (vehicle.has_break) {
				origin = std::min(origin, vehicle.rest.open);
			}
		}

		// No sensible schedule runs past the last opening time plus all the
		// work there is, nor past the last closing time.
		double latest_open = 0;
		double work = 0;
		double load = 0;
		double latest_close = 0;
		bool has_breaks = false;
		for (auto &visit : visits) {
			latest_open = std::max(latest_open, visit.stop->open - origin);
			work += visit.stop->service;
			load += std::fabs(visit.load);
		}
		for (auto &vehicle : problem.vehicles) {
			latest_open = std::max({latest_open, vehicle.start.open - origin, vehicle.end.open - origin});
			latest_close = std::max(latest_close, vehicle.end.close - origin);
			work += vehicle.start.service;
			if (vehicle.has_break) {
				latest_open = std::max(latest_open, vehicle.rest.open - origin);
				work += vehicle.rest.duration;
				has_breaks = true;
			}
		}
		double longest = 0;
		double dearest = 0;
		for (size_t i = 0; i < problem.travel_time.size(); i++) {
			longest = std::max(longest, Finite(problem.travel_time[i]));
			dearest = std::max(dearest, Finite(problem.cost[i]));
		}
		double last = latest_open + work + (visit_count + 1) * longest;
		last = std::max(latest_open, std::min(last, latest_close));

		// The largest objective each kind of plan can reach.
		const double one_vehicle = vehicles * last + 1;
		if (ByTime()) {
			const double whole_plan = vehicles * (one_vehicle + last);
			time_scale = ChooseScale((visit_count + 1) * (whole_plan + 1));
			cost_scale = time_scale;
		} else {
			ChooseCostUnits(dearest);
			time_scale = ChooseScale((visit_count + 2) * (last + 1));
		}
		if (has_breaks) {
			time_scale = std::min(time_scale, ChooseScale(last + 1, kMaxScale, kMaxBreakTime));
		}
		load_scale = ChooseScale(load + 1, kMaxLoadScale);

		// Rounding up can stretch each step by one unit.
		horizon = ScaleUp(last, time_scale) + 2 * static_cast<int64_t>(visits.size()) + 4;
		max_load = ScaleUp(load, load_scale) + 2 * static_cast<int64_t>(visits.size());
		if (ByTime()) {
			vehicle_cost = static_cast<int64_t>(problem.vehicles.size()) * horizon + 1;
			missing_cost = static_cast<int64_t>(problem.vehicles.size()) * (vehicle_cost + horizon) + 1;
		}

		time_matrix.reserve(problem.travel_time.size());
		cost_matrix.reserve(problem.cost.size());
		const int64_t unreachable_cost = ScaleUp(dearest, cost_scale) + 1;
		for (size_t i = 0; i < problem.travel_time.size(); i++) {
			const bool unreachable = std::isinf(problem.travel_time[i]) || std::isinf(problem.cost[i]);
			time_matrix.push_back(unreachable ? horizon + 1
			                                  : std::min(horizon + 1, ScaleUp(problem.travel_time[i], time_scale)));
			cost_matrix.push_back(unreachable ? unreachable_cost
			                                  : static_cast<int64_t>(std::llround(problem.cost[i] * cost_scale)));
		}
	}

	//! Costs are scaled to keep the difference between two legs, even next to a
	//! penalty or fixed cost so large that it only means "never". Those are cut
	//! off where they already outweigh any amount of driving.
	void ChooseCostUnits(double dearest) {
		const double parts = static_cast<double>(visits.size() + problem.vehicles.size() + 1);
		double extras = 0;
		for (auto &order : problem.orders) {
			extras += order.optional ? order.penalty : 0;
		}
		for (auto &vehicle : problem.vehicles) {
			extras += vehicle.fixed_cost;
		}
		const double driving = parts * (dearest + 1);
		double needed = ChooseScale(parts * parts * 8 * driving);
		while (needed > 1 && dearest * needed > 1e7) {
			needed /= 10;
		}
		const double all = parts * (driving + extras + 1);
		if (all * needed < kMaxObjective) {
			cost_scale = ChooseScale(all);
			max_extra = kMaxObjective;
			missing_cost = ScaleUp(driving + extras + 1, cost_scale);
			return;
		}
		cost_scale = needed;
		max_extra = kMaxObjective / (8 * parts * parts);
		missing_cost = ToWhole(driving * cost_scale + parts * max_extra + 1);
	}

	//! A penalty or fixed cost in scaled units.
	int64_t ExtraCost(double cost) const {
		return ToWhole(std::round(std::min(max_extra, cost * cost_scale)));
	}

	//! A window in scaled time. One narrower than a unit stays usable.
	std::pair<int64_t, int64_t> Window(double open, double close) const {
		const int64_t first = ScaleUp(std::max(0.0, open - origin), time_scale);
		if (std::isinf(close)) {
			return {first, horizon};
		}
		return {first, std::max(first, std::min(horizon, ScaleDown(std::max(0.0, close - origin), time_scale)))};
	}

	//! Tries several ways of building a first plan, improves each until no
	//! local change helps, and keeps the best. Then looks further afield from
	//! there: for the rest of the time limit, or without one for a fixed number
	//! of steps, which unlike a fixed time gives the same plan on any machine.
	Found Search(bool may_miss) {
		const ort::FirstSolutionStrategy::Value strategies[] = {
		    ort::FirstSolutionStrategy::PARALLEL_CHEAPEST_INSERTION, ort::FirstSolutionStrategy::PATH_CHEAPEST_ARC,
		    ort::FirstSolutionStrategy::LOCAL_CHEAPEST_INSERTION, ort::FirstSolutionStrategy::SAVINGS};
		Found best;
		for (auto strategy : strategies) {
			// Leave most of a short limit for improving what there is.
			if (options.has_time_limit && best.valid && Remaining() < options.time_limit * 0.75) {
				break;
			}
			if (Budget(may_miss, false) <= 0 && options.has_time_limit) {
				break;
			}
			auto found = Run(may_miss, strategy, nullptr);
			if (found.valid && (!best.valid || found.objective < best.objective)) {
				best = std::move(found);
			}
		}
		if (best.valid && !OutOfTime()) {
			auto found = Run(may_miss, strategies[0], &best);
			if (found.valid && found.objective < best.objective) {
				best = std::move(found);
			}
		}
		return best;
	}

	//! Seconds the next run may take. A first search that finds nothing leaves
	//! half the time limit for finding out which orders are in the way.
	double Budget(bool may_miss, bool improving) const {
		return Remaining() - (may_miss || improving ? 0 : options.time_limit / 2);
	}

	Found Run(bool may_miss, ort::FirstSolutionStrategy::Value strategy, const Found *improve) {
		const size_t visit_count = visits.size();
		const size_t vehicle_count = problem.vehicles.size();

		// Every visit, start and end is a node of its own, so that several can
		// share one place.
		std::vector<ort::RoutingIndexManager::NodeIndex> starts;
		std::vector<ort::RoutingIndexManager::NodeIndex> ends;
		for (size_t v = 0; v < vehicle_count; v++) {
			starts.emplace_back(static_cast<int>(visit_count + v));
			ends.emplace_back(static_cast<int>(visit_count + vehicle_count + v));
		}
		ort::RoutingIndexManager manager(static_cast<int>(visit_count + 2 * vehicle_count),
		                                 static_cast<int>(vehicle_count), starts, ends);
		ort::RoutingModel model(manager);

		auto to_index = [&](size_t visit) {
			return manager.NodeToIndex(ort::RoutingIndexManager::NodeIndex(static_cast<int>(visit)));
		};
		// Looks up a leg. Going straight from start to end is what an unused
		// vehicle does, and costs nothing even when there is no way through.
		auto leg = [&](const std::vector<int64_t> &matrix, int64_t from_index, int64_t to_node_index) -> int64_t {
			const size_t from = static_cast<size_t>(manager.IndexToNode(from_index).value());
			const size_t to = static_cast<size_t>(manager.IndexToNode(to_node_index).value());
			if (to >= visit_count) {
				if (from >= visit_count || to < visit_count + vehicle_count ||
				    problem.vehicles[to - visit_count - vehicle_count].open_ended) {
					return 0;
				}
			}
			if (from >= visit_count + vehicle_count) {
				return 0;
			}
			const size_t a =
			    from < visit_count ? visits[from].stop->node : problem.vehicles[from - visit_count].start.node;
			const size_t b =
			    to < visit_count ? visits[to].stop->node : problem.vehicles[to - visit_count - vehicle_count].end.node;
			return matrix[a * problem.node_count + b];
		};
		auto service = [&](int64_t index) -> int64_t {
			const size_t node = static_cast<size_t>(manager.IndexToNode(index).value());
			if (node < visit_count) {
				return ScaleUp(visits[node].stop->service, time_scale);
			}
			return node < visit_count + vehicle_count
			           ? ScaleUp(problem.vehicles[node - visit_count].start.service, time_scale)
			           : 0;
		};
		auto is_end = [&](int64_t index) {
			return static_cast<size_t>(manager.IndexToNode(index).value()) >= visit_count + vehicle_count;
		};
		auto is_start = [&](int64_t index) {
			const size_t node = static_cast<size_t>(manager.IndexToNode(index).value());
			return node >= visit_count && node < visit_count + vehicle_count;
		};

		// --- cost ---
		const int arc_cost = model.RegisterTransitCallback([&](int64_t from, int64_t to) -> int64_t {
			return ByTime() ? std::min(leg(time_matrix, from, to), horizon) : leg(cost_matrix, from, to);
		});
		model.SetArcCostEvaluatorOfAllVehicles(arc_cost);
		for (size_t v = 0; v < vehicle_count; v++) {
			auto &vehicle = problem.vehicles[v];
			model.SetFixedCostOfVehicle(ByTime() ? vehicle_cost : ExtraCost(vehicle.fixed_cost), static_cast<int>(v));
		}

		// --- time ---
		const int transit = model.RegisterTransitCallback([&](int64_t from, int64_t to) -> int64_t {
			return is_start(from) && is_end(to) ? 0 : service(from) + leg(time_matrix, from, to);
		});
		model.AddDimension(transit, horizon, horizon, false, "time");
		auto *time = model.GetMutableDimension("time");
		for (size_t i = 0; i < visit_count; i++) {
			const auto window = Window(visits[i].stop->open, visits[i].stop->close);
			time->CumulVar(to_index(i))->SetRange(window.first, window.second);
		}
		std::vector<int64_t> visit_times;
		for (int64_t index = 0; index < model.Size(); index++) {
			visit_times.push_back(service(index));
		}
		for (size_t v = 0; v < vehicle_count; v++) {
			auto &vehicle = problem.vehicles[v];
			const int id = static_cast<int>(v);
			auto start = Window(vehicle.start.open, vehicle.start.close);
			if (problem.leave_at_open) {
				start.second = start.first;
			}
			const auto end = Window(vehicle.end.open, vehicle.end.close);
			time->CumulVar(model.Start(id))->SetRange(start.first, start.second);
			time->CumulVar(model.End(id))->SetRange(end.first, end.second);
			// A break is only scheduled properly when the span is limited too.
			// Otherwise OR-Tools looks for a time that suits it by trying one
			// after another, and there are a million to every unit.
			if (!std::isinf(vehicle.max_duration) || vehicle.has_break) {
				const double longest = std::min(vehicle.max_duration, static_cast<double>(horizon) / time_scale);
				time->SetSpanUpperBoundForVehicle(std::min(horizon, ScaleDown(longest, time_scale)), id);
			}
			if (vehicle.has_break) {
				const auto rest = Window(vehicle.rest.open, vehicle.rest.close);
				auto *interval = model.solver()->MakeFixedDurationIntervalVar(
				    rest.first, rest.second, ScaleUp(vehicle.rest.duration, time_scale), false, "break");
				time->SetBreakIntervalsOfVehicle({interval}, id, visit_times);
			}
		}
		if (ByTime()) {
			// Travel is the arc cost and service does not depend on the plan,
			// so waiting is what is left of the total time.
			time->SetSlackCostCoefficientForAllVehicles(1);
		}

		// --- load ---
		bool preloaded = false;
		bool kept = false;
		std::vector<int64_t> capacities;
		for (auto &vehicle : problem.vehicles) {
			// Each demand was rounded up on its own. Give that back, or thirds
			// would not add up to one.
			capacities.push_back(
			    std::min(max_load, ScaleDown(vehicle.capacity, load_scale) + static_cast<int64_t>(visits.size())));
		}
		for (auto &visit : visits) {
			preloaded = preloaded || !problem.orders[visit.order].has_pickup;
			kept = kept || !problem.orders[visit.order].has_delivery;
		}
		const int load = model.RegisterUnaryTransitCallback([&](int64_t index) -> int64_t {
			const size_t node = static_cast<size_t>(manager.IndexToNode(index).value());
			if (node >= visit_count) {
				return 0;
			}
			const int64_t amount = ScaleUp(std::fabs(visits[node].load), load_scale);
			return visits[node].is_pickup ? amount : -amount;
		});
		model.AddDimensionWithVehicleCapacity(load, 0, capacities, !preloaded, "load");
		if (preloaded && kept) {
			// Load alone would let goods picked up for one order be handed over
			// as another's. So count what was loaded at the start separately:
			// it is used up by the end, and is all there is on board at first.
			const int unload = model.RegisterUnaryTransitCallback([&](int64_t index) -> int64_t {
				const size_t node = static_cast<size_t>(manager.IndexToNode(index).value());
				if (node >= visit_count || problem.orders[visits[node].order].has_pickup) {
					return 0;
				}
				return -ScaleUp(std::fabs(visits[node].load), load_scale);
			});
			model.AddDimensionWithVehicleCapacity(unload, 0, capacities, false, "preload");
			for (size_t v = 0; v < vehicle_count; v++) {
				const int id = static_cast<int>(v);
				auto &preload = model.GetDimensionOrDie("preload");
				preload.CumulVar(model.End(id))->SetValue(0);
				model.solver()->AddConstraint(model.solver()->MakeEquality(
				    model.GetDimensionOrDie("load").CumulVar(model.Start(id)), preload.CumulVar(model.Start(id))));
			}
		}

		// --- orders ---
		auto *solver = model.solver();
		for (size_t i = 0; i < visit_count; i++) {
			const size_t order_index = visits[i].order;
			auto &order = problem.orders[order_index];
			const bool paired = order.has_pickup && order.has_delivery;
			if (paired && !visits[i].is_pickup) {
				continue; // dealt with alongside its pickup, just before it
			}
			std::vector<int64_t> stops {to_index(i)};
			if (paired) {
				stops.push_back(to_index(i + 1));
				model.AddPickupAndDelivery(stops[0], stops[1]);
				solver->AddConstraint(solver->MakeEquality(model.VehicleVar(stops[0]), model.VehicleVar(stops[1])));
			}
			if (order.optional || may_miss) {
				const int64_t penalty = order.optional ? ExtraCost(order.penalty) : missing_cost;
				model.AddDisjunction({stops[0]}, penalty);
				if (paired) {
					model.AddDisjunction({stops[1]}, 0);
					solver->AddConstraint(solver->MakeEquality(model.ActiveVar(stops[0]), model.ActiveVar(stops[1])));
				}
			}
			if (!order.any_vehicle) {
				std::vector<int> allowed;
				for (size_t v : order.vehicles) {
					allowed.push_back(static_cast<int>(v));
				}
				for (int64_t stop : stops) {
					model.SetAllowedVehiclesForIndex(allowed, stop);
				}
			}
		}

		// --- search ---
		int64_t steps = 0;
		bool any_plan = false;
		const bool counted = improve && !options.has_time_limit;
		model.AddSearchMonitor(solver->MakeCustomLimit([&]() {
			return (counted && ++steps > kExtraSteps) || (!any_plan && solver->failures() > kMaxDeadEnds) ||
			       (options.interrupted && options.interrupted());
		}));
		model.AddAtSolutionCallback([&]() { any_plan = true; });
		auto parameters = ort::DefaultRoutingSearchParameters();
		parameters.set_first_solution_strategy(strategy);
		parameters.set_local_search_metaheuristic(improve ? ort::LocalSearchMetaheuristic::GUIDED_LOCAL_SEARCH
		                                                  : ort::LocalSearchMetaheuristic::GREEDY_DESCENT);
		if (options.has_time_limit) {
			const double seconds = std::max(0.001, Budget(may_miss, improve != nullptr));
			parameters.mutable_time_limit()->set_seconds(static_cast<int64_t>(seconds));
			parameters.mutable_time_limit()->set_nanos(
			    static_cast<int32_t>((seconds - std::floor(seconds)) * 999999999.0));
		} else if (improve) {
			// Never reached: the step count ends the search long before. Without
			// it OR-Tools prints a warning about searching forever.
			parameters.mutable_time_limit()->set_seconds(365 * 24 * 3600);
		}

		const ort::Assignment *solution = nullptr;
		if (improve) {
			model.CloseModelWithParameters(parameters);
			const auto *initial = model.ReadAssignmentFromRoutes(improve->routes, true);
			if (initial) {
				solution = model.SolveFromAssignmentWithParameters(initial, parameters);
			}
		} else {
			solution = model.SolveWithParameters(parameters);
		}
		if (options.interrupted && options.interrupted()) {
			throw duckdb::InterruptException();
		}

		Found found;
		if (!solution) {
			return found;
		}
		found.valid = true;
		found.objective = solution->ObjectiveValue();
		std::vector<bool> served(problem.orders.size(), false);
		for (size_t v = 0; v < vehicle_count; v++) {
			const int id = static_cast<int>(v);
			std::vector<int64_t> route;
			for (int64_t index = solution->Value(model.NextVar(model.Start(id))); !model.IsEnd(index);
			     index = solution->Value(model.NextVar(index))) {
				route.push_back(index);
				served[visits[static_cast<size_t>(manager.IndexToNode(index).value())].order] = true;
			}
			found.routes.push_back(std::move(route));
		}
		for (size_t i = 0; i < visit_count; i++) {
			const size_t order = visits[i].order;
			if (!served[order] && Mandatory(order) && (found.missing.empty() || found.missing.back() != order)) {
				found.missing.push_back(order);
			}
		}
		return found;
	}

	//! Visits come first and are never a start or an end, so OR-Tools numbers
	//! them the way we did.
	static size_t VisitAt(int64_t index) {
		return static_cast<size_t>(index);
	}

	//! When a vehicle leaves, and where on its route the break falls: before the
	//! stop at this position, or 0 when it is outside the route.
	struct Schedule {
		bool valid = false;
		double start = 0;
		double end = 0;
		size_t break_position = 0;
	};

	//! Times in a schedule count from `origin`, because adding up small steps far
	//! from zero loses precision.
	double Since(double time) const {
		return time - origin;
	}

	//! The schedule of a route that finishes earliest, and of those the one that
	//! leaves latest. Tries the break in every place it could go.
	Schedule BestSchedule(size_t v, const std::vector<int64_t> &route) const {
		auto &vehicle = problem.vehicles[v];
		Schedule best;
		auto consider = [&](double earliest, double latest_end, size_t position) {
			const auto schedule = TrySchedule(v, route, earliest, latest_end, position);
			if (schedule.valid &&
			    (!best.valid || schedule.end < best.end - kTolerance ||
			     (schedule.end < best.end + kTolerance && schedule.start > best.start + kTolerance))) {
				best = schedule;
			}
		};
		const double opens = Since(vehicle.start.open);
		const double closes = Since(vehicle.end.close);
		if (!vehicle.has_break) {
			consider(opens, closes, 0);
			return best;
		}
		consider(opens, std::min(closes, Since(vehicle.rest.close)), 0);
		consider(std::max(opens, Since(vehicle.rest.open) + vehicle.rest.duration), closes, 0);
		for (size_t position = 1; position <= route.size() + 1; position++) {
			consider(opens, closes, position);
		}
		return best;
	}

	double TravelTo(size_t v, const std::vector<int64_t> &route, size_t position) const {
		auto &vehicle = problem.vehicles[v];
		const size_t from = position == 1 ? vehicle.start.node : visits[VisitAt(route[position - 2])].stop->node;
		if (position <= route.size()) {
			return problem.travel_time[from * problem.node_count + visits[VisitAt(route[position - 1])].stop->node];
		}
		return vehicle.open_ended ? 0 : problem.travel_time[from * problem.node_count + vehicle.end.node];
	}

	Schedule TrySchedule(size_t v, const std::vector<int64_t> &route, double earliest, double latest_end,
	                     size_t break_position) const {
		auto &vehicle = problem.vehicles[v];
		auto place = [&](size_t position) -> const VrpStop & {
			return position == 0              ? vehicle.start
			       : position <= route.size() ? *visits[VisitAt(route[position - 1])].stop
			                                  : vehicle.end;
		};
		Schedule schedule;
		if (earliest > Since(vehicle.start.close) + kTolerance) {
			return schedule;
		}
		// Forwards, everything as early as possible.
		const size_t last = route.size() + 1;
		double begins = earliest;
		for (size_t position = 1; position <= last; position++) {
			const double leaves = begins + place(position - 1).service;
			double arrives = leaves + TravelTo(v, route, position);
			if (position == break_position) {
				const double rests = std::max(leaves, Since(vehicle.rest.open));
				if (rests > Since(vehicle.rest.close) + kTolerance) {
					return schedule;
				}
				arrives = std::max(arrives, rests) + vehicle.rest.duration;
			}
			begins = std::max(arrives, Since(place(position).open));
			if (begins > (position == last ? latest_end : Since(place(position).close)) + kTolerance) {
				return schedule;
			}
		}
		schedule.end = begins;
		// Backwards from there, everything as late as possible.
		for (size_t position = last; position >= 1; position--) {
			double leaves = begins - TravelTo(v, route, position);
			if (position == break_position) {
				const double rests = std::min(Since(vehicle.rest.close), begins - vehicle.rest.duration);
				leaves = std::min(leaves - vehicle.rest.duration, rests);
			}
			begins = std::min(leaves - place(position - 1).service, Since(place(position - 1).close));
		}
		schedule.start = problem.leave_at_open ? Since(vehicle.start.open) : std::max(earliest, begins);
		schedule.break_position = break_position;
		schedule.valid = schedule.end - schedule.start <= vehicle.max_duration + kTolerance;
		return schedule;
	}

	//! Drives each route again in the original numbers, doing everything as
	//! early as the departure allows.
	void Describe(const Found &found, VrpPlan &plan) const {
		std::vector<bool> served(problem.orders.size(), false);
		for (size_t v = 0; v < problem.vehicles.size(); v++) {
			auto &route = found.routes[v];
			if (route.empty()) {
				continue;
			}
			auto &vehicle = problem.vehicles[v];
			const auto schedule = BestSchedule(v, route);
			if (!schedule.valid) {
				throw InvalidInputException(
				    "duckrouting: the solver returned a route that cannot be driven in time; please report this");
			}

			double cargo = 0;
			for (int64_t index : route) {
				auto &visit = visits[VisitAt(index)];
				served[visit.order] = true;
				cargo += problem.orders[visit.order].has_pickup ? 0 : problem.orders[visit.order].demand;
			}

			VrpRoute result;
			result.vehicle = v;
			VrpPlanStop start;
			start.kind = StopKind::Start;
			start.has_node = true;
			start.node = vehicle.start.node;
			start.cost = vehicle.fixed_cost;
			start.cargo = cargo;
			if (problem.leave_at_open) {
				start.wait_time = vehicle.start.open;
			} else {
				start.arrival_time = origin + schedule.start;
			}
			start.service_time = vehicle.start.service;
			start.departure_time = start.arrival_time + start.wait_time + start.service_time;
			result.stops.push_back(start);

			double now = start.departure_time;
			size_t node = vehicle.start.node;
			for (size_t i = 1; i <= route.size() + 1; i++) {
				const bool last = i > route.size();
				const Visit *visit = last ? nullptr : &visits[VisitAt(route[i - 1])];
				const VrpStop &place = last ? vehicle.end : *visit->stop;
				const bool stays = last && vehicle.open_ended;
				const size_t to = stays ? node : place.node;
				double travel = stays ? 0 : problem.travel_time[node * problem.node_count + to];

				if (i == schedule.break_position) {
					VrpPlanStop rest;
					rest.kind = StopKind::Break;
					rest.cargo = cargo;
					const double begins = std::max(now, vehicle.rest.open);
					rest.travel_time = std::min(travel, begins - now);
					rest.arrival_time = now + rest.travel_time;
					rest.wait_time = begins - rest.arrival_time;
					rest.service_time = vehicle.rest.duration;
					rest.departure_time = begins + rest.service_time;
					result.stops.push_back(rest);
					travel -= rest.travel_time;
					now = rest.departure_time;
				}

				VrpPlanStop stop;
				stop.kind = last ? StopKind::End : visit->is_pickup ? StopKind::Pickup : StopKind::Delivery;
				stop.has_node = true;
				stop.node = to;
				if (visit) {
					stop.has_order = true;
					stop.order = visit->order;
					cargo += visit->load;
					// Leave no trace of decimals that do not add up exactly.
					cargo = std::fabs(cargo) < 1e-9 ? 0 : cargo;
				}
				stop.cargo = cargo;
				stop.cost = stays ? 0 : problem.cost[node * problem.node_count + to];
				stop.travel_time = travel;
				stop.arrival_time = now + travel;
				stop.wait_time = std::max(0.0, place.open - stop.arrival_time);
				stop.service_time = place.service;
				stop.departure_time = stop.arrival_time + stop.wait_time + stop.service_time;
				result.stops.push_back(stop);
				now = stop.departure_time;
				node = to;
			}
			plan.routes.push_back(std::move(result));
		}
		for (size_t i = 0; i < visits.size(); i++) {
			const size_t order = visits[i].order;
			if (!served[order] && (i == 0 || visits[i - 1].order != order)) {
				plan.unassigned.push_back(order);
			}
		}
		std::sort(plan.unassigned.begin(), plan.unassigned.end());
	}

	//! Checks the finished plan against the original limits, independently of
	//! the solver. A plan that breaks one must never be returned as a good one.
	void Verify(const VrpPlan &plan) const {
		auto check = [](bool holds, const char *what) {
			if (!holds) {
				throw InvalidInputException(
				    "duckrouting: the solver returned a plan that breaks a %s limit; please report this", what);
			}
		};
		auto within = [](double value, double limit) {
			return value <= limit + 1e-5 + std::fabs(limit) * 1e-12;
		};
		std::vector<int> picked(problem.orders.size(), 0);
		std::vector<int> delivered(problem.orders.size(), 0);
		for (auto &route : plan.routes) {
			auto &vehicle = problem.vehicles[route.vehicle];
			for (auto &stop : route.stops) {
				check(within(stop.cargo, vehicle.capacity) && stop.cargo >= -1e-5, "capacity");
				const double begins = stop.arrival_time + stop.wait_time;
				if (stop.kind == StopKind::End) {
					check(within(begins, vehicle.end.close), "closing time");
				} else if (stop.kind == StopKind::Break) {
					check(within(begins, vehicle.rest.close), "break");
				} else if (stop.has_order) {
					auto &order = problem.orders[stop.order];
					check(Allowed(order, route.vehicle), "vehicle");
					if (stop.kind == StopKind::Pickup) {
						check(within(begins, order.pickup.close), "closing time");
						picked[stop.order]++;
					} else {
						check(within(begins, order.delivery.close), "closing time");
						check(!order.has_pickup || picked[stop.order] == 1, "pickup order");
						delivered[stop.order]++;
					}
				}
			}
			for (auto &stop : route.stops) {
				if (stop.kind == StopKind::Pickup && problem.orders[stop.order].has_delivery) {
					check(delivered[stop.order] == 1, "delivery");
				}
			}
			check(within(route.stops.back().departure_time - route.stops.front().arrival_time -
			                 route.stops.front().wait_time,
			             vehicle.max_duration),
			      "duration");
		}
		for (size_t i = 0; i < problem.orders.size(); i++) {
			auto &order = problem.orders[i];
			const bool left_out =
			    order.optional && std::binary_search(plan.unassigned.begin(), plan.unassigned.end(), i);
			check(picked[i] == (order.has_pickup && !left_out ? 1 : 0) &&
			          delivered[i] == (order.has_delivery && !left_out ? 1 : 0),
			      "delivery");
		}
	}

	[[noreturn]] void ThrowUnserved(const std::vector<size_t> &missing) const {
		std::string ids;
		for (size_t i = 0; i < missing.size() && i < 5; i++) {
			ids += (i ? ", " : "") + std::to_string(problem.orders[missing[i]].id);
		}
		if (missing.size() > 5) {
			ids += " and " + std::to_string(missing.size() - 5) + " more";
		}
		throw InvalidInputException("duckrouting: no plan was found that serves every order; these did not fit: %s",
		                            ids);
	}
};

} // namespace

VrpPlan SolveVrp(const VrpProblem &problem, const VrpOptions &options) {
	return Solver(problem, options).Solve();
}

} // namespace duckrouting
