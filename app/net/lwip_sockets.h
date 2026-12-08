// bobo-sifli SF-NET: lwIP's socket API for C++ files that also define Arduino-style classes (connect/read/write
// members). lwIP's compatibility layer defines connect(), read(), write(), close() ... as function-like macros,
// which would rewrite those member names; this code calls the lwip_* functions explicitly, so the macros go.
#pragma once

#include <lwip/netdb.h>
#include <lwip/sockets.h>

#undef accept
#undef bind
#undef shutdown
#undef getpeername
#undef getsockname
#undef setsockopt
#undef getsockopt
#undef closesocket
#undef connect
#undef listen
#undef recv
#undef recvfrom
#undef recvmsg
#undef send
#undef sendmsg
#undef sendto
#undef socket
#undef select
#undef ioctlsocket
#undef inet_ntop
#undef inet_pton
#undef read
#undef readv
#undef write
#undef writev
#undef close
#undef fcntl
#undef ioctl
#undef poll
#undef gethostbyname
#undef gethostbyname_r
#undef freeaddrinfo
#undef getaddrinfo
