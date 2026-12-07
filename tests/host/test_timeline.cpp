#include "saturn/timeline.h"
#include <cassert>
#include <cstdio>

int main() {
    sat_timeline_span_t spans[2];
    sat_timeline_lane_t lane;
    sat_timeline_init(&lane, spans, 2);
    sat_timeline_reset(&lane, 65530);                 // counter wraps in the frame
    sat_timeline_begin(&lane, 7, 65532);
    sat_timeline_end(&lane, 4);
    assert(lane.count == 1 && spans[0].tag == 7 && spans[0].start == 2 && spans[0].end == 10);
    sat_timeline_begin(&lane, 7, 5);
    sat_timeline_begin(&lane, 8, 6);                  // refused: already open
    sat_timeline_end(&lane, 8);
    assert(lane.errors == 1 && lane.count == 2 && spans[1].tag == 7);
    assert(sat_timeline_total(&lane, 7) == 11 && sat_timeline_total(&lane, 8) == 0);
    sat_timeline_begin(&lane, 9, 10);
    sat_timeline_end(&lane, 11);                      // full
    sat_timeline_end(&lane, 12);                      // nothing open
    assert(lane.count == 2 && lane.dropped == 1 && lane.errors == 2);
    sat_timeline_reset(&lane, 0);
    assert(!lane.count && !lane.dropped && !lane.errors);

    // remote counter 1000 ahead; also across the wrap of either counter
    assert(sat_timeline_clock_offset(100, 1104, 108) == 1000);
    assert(sat_timeline_clock_offset(65534, 999, 2) == 999);
    assert(sat_timeline_clock_offset(10, 65535, 14) == 65523);

    assert(sat_timeline_column(0, 100, 200) == 0);
    assert(sat_timeline_column(50, 100, 200) == 100);
    assert(sat_timeline_column(100, 100, 200) == 200);
    assert(sat_timeline_column(5, 0, 200) == 200);

    sat_timeline_init(&lane, nullptr, 4);
    sat_timeline_begin(&lane, 1, 0);
    sat_timeline_end(&lane, 1);
    assert(!lane.count && lane.dropped == 1);
    std::puts("test_timeline: ok");
    return 0;
}
