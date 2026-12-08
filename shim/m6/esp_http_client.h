// bobo-sifli shim (SF-M6): the esp_http_client API surface BoBo's HTTP code names (WeReadHttpClient.h and its
// users), with no network behind it: init returns no client, every call fails. HTTP/TLS on SiFli is step 8
// (bobo::net over the AIC8800 + lwIP + mbedTLS); until then the HTTP paths take their failure branches.
#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_err.h"

typedef struct esp_http_client* esp_http_client_handle_t;
typedef enum {
  HTTP_METHOD_GET = 0,
  HTTP_METHOD_POST,
  HTTP_METHOD_PUT,
  HTTP_METHOD_PATCH,
  HTTP_METHOD_DELETE,
  HTTP_METHOD_HEAD,
  HTTP_METHOD_NOTIFY,
  HTTP_METHOD_SUBSCRIBE,
  HTTP_METHOD_UNSUBSCRIBE,
  HTTP_METHOD_OPTIONS,
  HTTP_METHOD_COPY,
  HTTP_METHOD_MOVE,
  HTTP_METHOD_LOCK,
  HTTP_METHOD_UNLOCK,
  HTTP_METHOD_PROPFIND,
  HTTP_METHOD_PROPPATCH,
  HTTP_METHOD_MKCOL,
  HTTP_METHOD_MAX
} esp_http_client_method_t;
typedef enum {
  HTTP_EVENT_ERROR = 0,
  HTTP_EVENT_ON_CONNECTED,
  HTTP_EVENT_HEADERS_SENT,
  HTTP_EVENT_HEADER_SENT = HTTP_EVENT_HEADERS_SENT,
  HTTP_EVENT_ON_HEADER,
  HTTP_EVENT_ON_DATA,
  HTTP_EVENT_ON_FINISH,
  HTTP_EVENT_DISCONNECTED,
  HTTP_EVENT_REDIRECT
} esp_http_client_event_id_t;
typedef enum { HTTP_TRANSPORT_UNKNOWN = 0, HTTP_TRANSPORT_OVER_TCP, HTTP_TRANSPORT_OVER_SSL } esp_http_client_transport_t;
typedef enum { HTTP_AUTH_TYPE_NONE = 0, HTTP_AUTH_TYPE_BASIC, HTTP_AUTH_TYPE_DIGEST } esp_http_client_auth_type_t;

typedef struct esp_http_client_event {
  esp_http_client_event_id_t event_id;
  esp_http_client_handle_t client;
  void* data;
  int data_len;
  void* user_data;
  char* header_key;
  char* header_value;
} esp_http_client_event_t;
typedef esp_err_t (*http_event_handle_cb)(esp_http_client_event_t* evt);

typedef struct {
  const char* url;
  const char* host;
  int port;
  const char* username;
  const char* password;
  esp_http_client_auth_type_t auth_type;
  const char* path;
  const char* query;
  const char* cert_pem;
  size_t cert_len;
  const char* client_cert_pem;
  size_t client_cert_len;
  const char* client_key_pem;
  size_t client_key_len;
  esp_http_client_method_t method;
  int timeout_ms;
  bool disable_auto_redirect;
  int max_redirection_count;
  int max_authorization_retries;
  http_event_handle_cb event_handler;
  esp_http_client_transport_t transport_type;
  int buffer_size;
  int buffer_size_tx;
  void* user_data;
  bool is_async;
  bool use_global_ca_store;
  bool skip_cert_common_name_check;
  const char* common_name;
  esp_err_t (*crt_bundle_attach)(void* conf);
  bool keep_alive_enable;
  int keep_alive_idle;
  int keep_alive_interval;
  int keep_alive_count;
} esp_http_client_config_t;

#define ESP_ERR_HTTP_CONNECT (ESP_ERR_HTTP_BASE + 3)
#define ESP_ERR_HTTP_FETCH_HEADER (ESP_ERR_HTTP_BASE + 2)
#define ESP_ERR_HTTP_CONNECTING (ESP_ERR_HTTP_BASE + 6)

inline esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t*) { return nullptr; }
inline esp_err_t esp_http_client_perform(esp_http_client_handle_t) { return ESP_ERR_HTTP_CONNECT; }
inline esp_err_t esp_http_client_open(esp_http_client_handle_t, int) { return ESP_ERR_HTTP_CONNECT; }
inline int esp_http_client_write(esp_http_client_handle_t, const char*, int) { return -1; }
inline int64_t esp_http_client_fetch_headers(esp_http_client_handle_t) { return -1; }
inline int esp_http_client_read(esp_http_client_handle_t, char*, int) { return -1; }
inline int esp_http_client_read_response(esp_http_client_handle_t, char*, int) { return -1; }
inline int esp_http_client_get_status_code(esp_http_client_handle_t) { return 0; }
inline int64_t esp_http_client_get_content_length(esp_http_client_handle_t) { return -1; }
inline bool esp_http_client_is_chunked_response(esp_http_client_handle_t) { return false; }
inline bool esp_http_client_is_complete_data_received(esp_http_client_handle_t) { return false; }
inline bool esp_http_client_is_persistent_connection(esp_http_client_handle_t) { return false; }
inline esp_err_t esp_http_client_close(esp_http_client_handle_t) { return ESP_OK; }
inline esp_err_t esp_http_client_cleanup(esp_http_client_handle_t) { return ESP_OK; }
inline esp_err_t esp_http_client_set_url(esp_http_client_handle_t, const char*) { return ESP_FAIL; }
inline esp_err_t esp_http_client_set_method(esp_http_client_handle_t, esp_http_client_method_t) { return ESP_FAIL; }
inline esp_err_t esp_http_client_set_header(esp_http_client_handle_t, const char*, const char*) { return ESP_FAIL; }
inline esp_err_t esp_http_client_get_header(esp_http_client_handle_t, const char*, char** v) {
  if (v) *v = nullptr;
  return ESP_FAIL;
}
inline esp_err_t esp_http_client_delete_header(esp_http_client_handle_t, const char*) { return ESP_FAIL; }
inline esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t, const char*, int) { return ESP_FAIL; }
inline esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t, int) { return ESP_FAIL; }
inline esp_err_t esp_http_client_set_user_data(esp_http_client_handle_t, void*) { return ESP_FAIL; }
inline esp_err_t esp_http_client_get_user_data(esp_http_client_handle_t, void** d) {
  if (d) *d = nullptr;
  return ESP_FAIL;
}
inline int esp_http_client_get_errno(esp_http_client_handle_t) { return 0; }
inline esp_err_t esp_http_client_flush_response(esp_http_client_handle_t, int* len) {
  if (len) *len = 0;
  return ESP_FAIL;
}
