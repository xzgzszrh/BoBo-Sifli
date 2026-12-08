/* bobo-sifli SF-NET (step 8): mbedTLS 2.28 user configuration, applied after the SDK's tls_config.h through
 * MBEDTLS_USER_CONFIG_FILE (project-ab/Kconfig.proj) - the mechanism of SiFli-EPD-Platform's epd_tls_config.h.
 * C and C++; included by every mbedTLS translation unit. */
#ifndef BOBO_TLS_CONFIG_H
#define BOBO_TLS_CONFIG_H

/* mbedtls_calloc/free go through mbedtls_platform_set_calloc_free(): BoBo puts TLS objects and record buffers in
 * PSRAM (app/net/tls_sifli.cpp; ESP32: src/network/TlsMemory.cpp). */
#define MBEDTLS_PLATFORM_MEMORY

/* Certificate validity dates against the RTC (time()). BoBo's verify callback ignores date verdicts while the
 * clock has not been set (before 2025-01-01, i.e. before SNTP) - the rule SecureClient applies on ESP32/wolfSSL. */
#define MBEDTLS_HAVE_TIME_DATE

/* Software AES tables (8.5 KiB) as constants in flash, not generated into static SRAM - the platform's
 * epd_tls_config.h does the same; static SRAM (RAM0, 164 KiB for .data+.bss) is the scarce region. */
#define MBEDTLS_AES_ROM_TABLES

/* Record buffers: 16 KiB in (a server may send full-size records), 4 KiB out (the ESP32-S31 configuration). */
#define MBEDTLS_SSL_IN_CONTENT_LEN 16384
#define MBEDTLS_SSL_OUT_CONTENT_LEN 4096

#endif
