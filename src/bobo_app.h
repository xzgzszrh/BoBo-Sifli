// bobo-sifli SF-M6: BoBo itself (activity framework, Home, settings ... from feature/port, unchanged) on the
// SF32LB57; the SiFli counterpart of src/main.cpp's setup()/loop(). Implementation: app/bobo_app_sifli.cpp.
// The dev shell (shell.cpp) owns the main thread and calls these; the language page / light-app launcher take
// the panel and input over with bobo_app_suspend() and give them back with bobo_app_resume().
#pragma once

// setup(): settings, recent books, language, fonts, renderer, activity manager; Home on the panel.
// False: BoBo could not start (the shell falls back to its own screens).
bool bobo_app_begin();
// One loop() pass, then wait for input up to the loop's next deadline (event-driven: an input event ends the
// wait at once; <= 50 ms otherwise).
void bobo_app_tick();
void bobo_app_suspend();
bool bobo_app_resume();
