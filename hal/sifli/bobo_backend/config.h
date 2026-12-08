// bobo-hal SiFli backend (SF32LB57 HCPU, RT-Thread 3.1 of SiFli-SDK f0cb4ac0): build-wide settings.
// Implements the interface of feature/26-hal lib/bobo-hal/include/bobo/{hal,os,mem,log,time}.h
// @ 5754660c (used unchanged by path, see ported/README.md and hal/README.md).
#pragma once

#define BOBO_HAL_BACKEND_SIFLI 1

// Board capabilities (include/bobo/hal.h; SF-NET N2, feature/port 8394f753). The AIC8800 station runs without modem
// sleep (what SF-NET's SiFli Wi-Fi did with the device-name check before).
#define BOBO_NET_NO_MODEM_SLEEP 1

// The RT-Thread wrappers are short forwarders too; inline them the same way as on ESP32.
#define BOBO_INLINE inline __attribute__((always_inline))
