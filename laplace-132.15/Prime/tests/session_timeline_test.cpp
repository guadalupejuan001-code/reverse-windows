#include "session_timeline.hpp"

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {
using reverse_windows::SessionTimeline;
void require(bool condition, const std::string& message) {
  if (!condition) throw std::runtime_error(message);
}
}

int main() {
  try {
    SessionTimeline timeline;
    constexpr std::uint64_t second = 1'000'000'000ULL, start = 77 * second;
    require(timeline.due(start), "an empty timeline must take its first point");
    SessionTimeline::Point point{};
    point[SessionTimeline::Steps] = 10;
    timeline.add(start, point);
    require(!timeline.due(start + 299 * second) && timeline.due(start + 300 * second), "five-minute spacing");
    // A session of 2,000 intervals: the store halves its detail and keeps both ends.
    for (std::uint64_t i = 1; i <= 2000; ++i) {
      const auto now = start + i * 300 * second;
      if (!timeline.due(now)) continue;
      point[SessionTimeline::Steps] = 10 + i;
      timeline.add(now, point);
    }
    const auto& points = timeline.points();
    require(points.size() <= SessionTimeline::kCapacity && points.size() > SessionTimeline::kCapacity / 2 - 2,
            "capacity: " + std::to_string(points.size()));
    require(timeline.interval_ns() == 4 * SessionTimeline::kFirstIntervalNs, "two halvings expected for 2,000 intervals");
    require(points.front()[SessionTimeline::HostSeconds] == 0 && points.front()[SessionTimeline::Steps] == 10,
            "the start of the session was lost");
    require(points.back()[SessionTimeline::HostSeconds] >= 1997 * 300 && points.back()[SessionTimeline::Steps] >= 2007,
            "the end of the session was lost");
    for (std::size_t i = 1; i < points.size(); ++i)
      require(points[i][SessionTimeline::HostSeconds] > points[i - 1][SessionTimeline::HostSeconds] &&
              points[i][SessionTimeline::Steps] > points[i - 1][SessionTimeline::Steps], "points out of order");
    std::ostringstream json;
    timeline.write_json(json);
    const auto text = json.str();
    require(text.rfind("{\"interval_seconds\":1200,\"columns\":[\"host_seconds\",\"steps\"", 0) == 0 &&
            text.find("\"points\":[[0,10,0,0,0,0,0,0,0,0,0,0,0,0],[") != std::string::npos &&
            text.find("\"restarts\",\"user_service_failures\"]") != std::string::npos && text.back() == '}',
            "report shape: " + text.substr(0, 200));
    std::cout << "SESSION_TIMELINE_PASS points=" << points.size() << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "SESSION_TIMELINE_FAIL " << error.what() << '\n';
    return 1;
  }
}
