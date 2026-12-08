// bobo-sifli SF-GAPS: arduino-esp32's WebServer takes its HTTPMethod enum (HTTP_GET, HTTP_POST, ...) from ESP-IDF's
// http_parser.h (HTTP_Method.h). The header is ESP-IDF's, vendored unchanged in third_party/http_parser (same file
// as SF-INT's copy on sifli-int). Only the enum is used here: WebServer parses requests itself (Parsing.cpp).
#pragma once

#include "../../third_party/http_parser/http_parser.h"
