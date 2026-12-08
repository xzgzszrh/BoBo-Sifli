// Compiled against three synthetic shared headers by test_cloud_config.py; no I/O or radio.
#include "net/cloud_diagnostic.h"
#include <cassert>

int main() {
  using namespace cloud_diagnostic;
  const bool configured = BOBO_CLOUD_HOST[0] != '\0';
  assert(enabled() == configured);
  assert(!isCloudHost(""));
  assert(isCloudHost("CLOUD.INVALID") == configured);
  assert(!isCloudUrl("https://cloud.invalid.other.invalid:8443/"));
  assert(!isCloudUrl("https://cloud.invalid@other.invalid:443/"));
  assert(!isCloudUrl("http://cloud.invalid/"));
  assert(!isCloudUrl("/only-a-path"));
  assert(!isCloudUrl("https://cloud.invalid:99999/"));
  assert(isCloudUrl("https://cloud.invalid?test=1") == (configured && BOBO_CLOUD_PORT == 443));
  assert(isCloudUrl("https://CLOUD.INVALID:443/") == (configured && BOBO_CLOUD_PORT == 443));
  assert(isCloudUrl("https://CLOUD.INVALID:8443/") == (configured && BOBO_CLOUD_PORT == 8443));
  assert(urlForPath("@other.invalid/").empty());
  assert(urlForPath("").empty());
  assert(urlForPath("//other.invalid/path").empty());
  assert(urlForPath("/bad\\\\path").empty());
  assert(urlForPath("/line\r\nbreak").empty());
  const auto url = urlForPath("/catalog");
  assert(url == (configured ? std::string(BOBO_CLOUD_URL) + "/catalog" : ""));
  assert(isCloudUrl(url) == configured);
}
