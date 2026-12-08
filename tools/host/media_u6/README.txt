SF-MEDIA U6 host test (the patched HuabaoActivity preview code on host stubs vs an independent Python model).
  python -I make_test_bmps.py <dir>                       test pictures (480x800 2 bpp poster, 342x608 16-step ramp)
  python -I extract.py <bobo-firmware/src/activities/apps/HuabaoActivity.cpp> u6_block.inc
  (WSL) g++ -std=c++17 -O1 -Wall -fsanitize=address,undefined -o u6_host u6_host.cpp
  ./u6_host <bmp> out.pgm [flip] [hole x y w h]           the portrait screen bobo_fb would show (grey = 15 - ink)
  python -I sim_preview.py <bmp> model.pgm [flip]        the Python model
  python -I pgmdiff.py out.pgm model.pgm                  2 bpp poster: 2 of 831,744 px differ (float vs double on the
                                                          diagonal, each equal to a 1-px neighbour); ramp: identical
  python -I fb_crop.py hist <pgm> [x y w h] | crop ...    grey-level histogram / side-by-side crops of bobo_fb frames
