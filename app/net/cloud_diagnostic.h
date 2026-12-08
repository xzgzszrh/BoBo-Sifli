#pragma once

#include <BoBoVersion.h>
#include <http_parser.h>
#include <strings.h>

#include <cstring>
#include <string>
#include <string_view>

// The console uses the same origin as the shared firmware. Never treat the empty
// (disabled) origin as a prefix. Use the port and full hostname to select trust.
namespace cloud_diagnostic {
inline bool enabled() { return BOBO_CLOUD_URL[0] && BOBO_CLOUD_HOST[0]; }

inline std::string urlForPath(std::string_view path) {
  if (!enabled() || path.empty() || path.front() != '/' || path.substr(0, 2) == "//") return {};
  for (unsigned char c : path) if (c <= ' ' || c == 0x7f || c == '\\') return {};
  return std::string(BOBO_CLOUD_URL).append(path);
}

inline bool isCloudHost(std::string_view host) {
  return enabled() && host.size() == std::strlen(BOBO_CLOUD_HOST) &&
         strncasecmp(host.data(), BOBO_CLOUD_HOST, host.size()) == 0;
}

inline bool isCloudUrl(std::string_view url) {
  if (!enabled()) return false;
  http_parser_url u{};
  if (http_parser_parse_url(url.data(), url.size(), 0, &u) || !(u.field_set & (1 << UF_SCHEMA)) ||
      !(u.field_set & (1 << UF_HOST))) return false;
  const auto scheme = url.substr(u.field_data[UF_SCHEMA].off, u.field_data[UF_SCHEMA].len);
  return scheme.size() == 5 && strncasecmp(scheme.data(), "https", 5) == 0 &&
         isCloudHost(url.substr(u.field_data[UF_HOST].off, u.field_data[UF_HOST].len)) &&
         ((u.field_set & (1 << UF_PORT)) ? u.port : 443) == BOBO_CLOUD_PORT;
}
}  // namespace cloud_diagnostic
