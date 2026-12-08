// SF-INPUT (U13): the official firmware's full-screen edge gestures on BoBo SiFli (app/edge_nav_sifli.cpp).
#pragma once

namespace bobo::app_sifli {
void edgeNavBegin();    // after bobo::input::begin(): watch the raw touch stream
void edgeNavService();  // every loop pass, before the activity: the hint on the glass, the released action
}  // namespace bobo::app_sifli
