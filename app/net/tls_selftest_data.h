// bobo-sifli SF-NET: test certificates for bobo_net tlsself (app/net/tls_sifli.cpp) - a throwaway P-256 root and two leaves for
// bobo-tls-test.local made with OpenSSL 3.5 on a development PC (the keys are not in the repo):
// leaf valid 2025-01-01..2045-01-01, expired leaf 2025-01-01..2025-06-01. Certificates only, nothing secret.
#pragma once

static const char kTestRootPem[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIBpTCCAUugAwIBAgIUOUNT0q0c9p2CXMA7bIliRW8akUUwCgYIKoZIzj0EAwIw\n"
    "KDEmMCQGA1UEAwwdQm9CbyBTaUZsaSBUTFMgc2VsZi10ZXN0IHJvb3QwHhcNMjUw\n"
    "MTAxMDAwMDAwWhcNNDUwMTAxMDAwMDAwWjAoMSYwJAYDVQQDDB1Cb0JvIFNpRmxp\n"
    "IFRMUyBzZWxmLXRlc3Qgcm9vdDBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABGT/\n"
    "sUmOUH/bt7sx+dCfvWxrGmItaSnzfI/5pUdXptkuv4rdY15tnPkE7M5KY7bzk/Nj\n"
    "rnW8vv5XThv97JpYwVOjUzBRMB0GA1UdDgQWBBSRqwu/mHhd6Le4VW2pIZ3rgyGp\n"
    "PjAfBgNVHSMEGDAWgBSRqwu/mHhd6Le4VW2pIZ3rgyGpPjAPBgNVHRMBAf8EBTAD\n"
    "AQH/MAoGCCqGSM49BAMCA0gAMEUCIQCDZTRxEFMY6TNaLJSSavCy9fpXNO7+j2wc\n"
    "ymMMvkkzPgIgUkgZOOd7Xh2XIlGB7m7ocWEQDZwoT/E0Dlc/POCf4ok=\n"
    "-----END CERTIFICATE-----\n";
static const char kTestLeafPem[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIB2DCCAX+gAwIBAgIUCK5fVnEAZ3WBrvFVYXIUHf7p6JQwCgYIKoZIzj0EAwIw\n"
    "KDEmMCQGA1UEAwwdQm9CbyBTaUZsaSBUTFMgc2VsZi10ZXN0IHJvb3QwHhcNMjUw\n"
    "MTAxMDAwMDAwWhcNNDUwMTAxMDAwMDAwWjAeMRwwGgYDVQQDDBNib2JvLXRscy10\n"
    "ZXN0LmxvY2FsMFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAETA97XEms1PDpmY3V\n"
    "y7wLBvNWjnAzOQ8T1+4BCnCuuWmPWQ74urxyV5Od6h2MQlFexx4b18SLSFYM6szC\n"
    "gtlB5aOBkDCBjTAeBgNVHREEFzAVghNib2JvLXRscy10ZXN0LmxvY2FsMAkGA1Ud\n"
    "EwQCMAAwCwYDVR0PBAQDAgeAMBMGA1UdJQQMMAoGCCsGAQUFBwMBMB0GA1UdDgQW\n"
    "BBTGii3cnEA6J6qTzg9HHAZCJvBcWDAfBgNVHSMEGDAWgBSRqwu/mHhd6Le4VW2p\n"
    "IZ3rgyGpPjAKBggqhkjOPQQDAgNHADBEAiBqIBFIbBV3RRQ2wEtbqXJm5/RoJ9p+\n"
    "kiXydaRmhDhdFAIgXaaCL0TOdaskYljFFR7GzLYAhE6U01gJa2c2yUBfcSA=\n"
    "-----END CERTIFICATE-----\n";
static const char kTestExpiredPem[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIB2TCCAX+gAwIBAgIUCK5fVnEAZ3WBrvFVYXIUHf7p6JUwCgYIKoZIzj0EAwIw\n"
    "KDEmMCQGA1UEAwwdQm9CbyBTaUZsaSBUTFMgc2VsZi10ZXN0IHJvb3QwHhcNMjUw\n"
    "MTAxMDAwMDAwWhcNMjUwNjAxMDAwMDAwWjAeMRwwGgYDVQQDDBNib2JvLXRscy10\n"
    "ZXN0LmxvY2FsMFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAETA97XEms1PDpmY3V\n"
    "y7wLBvNWjnAzOQ8T1+4BCnCuuWmPWQ74urxyV5Od6h2MQlFexx4b18SLSFYM6szC\n"
    "gtlB5aOBkDCBjTAeBgNVHREEFzAVghNib2JvLXRscy10ZXN0LmxvY2FsMAkGA1Ud\n"
    "EwQCMAAwCwYDVR0PBAQDAgeAMBMGA1UdJQQMMAoGCCsGAQUFBwMBMB0GA1UdDgQW\n"
    "BBTGii3cnEA6J6qTzg9HHAZCJvBcWDAfBgNVHSMEGDAWgBSRqwu/mHhd6Le4VW2p\n"
    "IZ3rgyGpPjAKBggqhkjOPQQDAgNIADBFAiArjeZZbw940vXWhf4Ki3mTCwaIMMDB\n"
    "NFa0eY88N5dYhgIhAKJ5Q/f5np8GYezOSta+HHPvNBI84yWixtPKbLwTeOck\n"
    "-----END CERTIFICATE-----\n";
