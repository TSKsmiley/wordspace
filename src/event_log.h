// Timestamped log of what the user did (said, looked at, pointed at, pressed,
// grabbed), plus events that behaviors log. Claude reads it with get_events.
#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <deque>
#include <string>
#include <vector>

namespace wordspace {

class EventLog {
public:
	// p_t: seconds since the app started.
	uint64_t add(const std::string &p_type, nlohmann::json p_data, double p_t) {
		Event e{ next_id++, p_t, p_type, std::move(p_data) };
		events.push_back(std::move(e));
		while (events.size() > max_events) {
			events.pop_front();
		}
		return next_id - 1;
	}

	// Newest last. since_id: only events after it. last_seconds: only that recent (0 = any).
	nlohmann::json query(uint64_t p_since_id, double p_last_seconds, const std::vector<std::string> &p_types,
			size_t p_limit, double p_now) const {
		nlohmann::json out = nlohmann::json::array();
		for (auto it = events.rbegin(); it != events.rend() && out.size() < p_limit; ++it) {
			if (it->id <= p_since_id) {
				break;
			}
			if (p_last_seconds > 0.0 && p_now - it->t > p_last_seconds) {
				break;
			}
			if (!p_types.empty() && std::find(p_types.begin(), p_types.end(), it->type) == p_types.end()) {
				continue;
			}
			nlohmann::json e = { { "id", it->id }, { "type", it->type },
				{ "t", std::round(it->t * 100.0) / 100.0 }, { "ago_s", std::round((p_now - it->t) * 10.0) / 10.0 } };
			if (it->data.is_object()) {
				e.update(it->data);
			} else if (!it->data.is_null()) {
				e["data"] = it->data;
			}
			out.push_back(std::move(e));
		}
		std::reverse(out.begin(), out.end());
		return out;
	}

	uint64_t last_id() const { return next_id - 1; }

private:
	struct Event {
		uint64_t id;
		double t;
		std::string type;
		nlohmann::json data;
	};
	std::deque<Event> events;
	uint64_t next_id = 1;
	size_t max_events = 2000;
};

} // namespace wordspace
