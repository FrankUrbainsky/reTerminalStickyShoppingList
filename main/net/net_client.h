#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "esp_err.h"

struct HttpResult {
    int status = 0;
    std::uint8_t *body = nullptr;   // NUL-terminated, heap allocated
    std::size_t size = 0;
    char date_header[40] = {};       // raw "Date" response header, "" if absent
};

// GET url with optional Bearer token. Returns ESP_OK and fills result.
// The caller must free result.body with free().
esp_err_t http_get(const char *url,
                   const char *bearer_token,
                   HttpResult *result);

// POST url with optional Bearer token and optional JSON request body.
// Returns ESP_OK and fills result. The caller must free result.body with
// free() when non-null.
esp_err_t http_post(const char *url,
                    const char *bearer_token,
                    const char *post_body,
                    HttpResult *result);

// POST url with a caller-chosen timeout in milliseconds (the plain
// http_post() uses a 15 s default). Slow endpoints — e.g. an LLM
// completion — need a longer budget.
esp_err_t http_post_timeout(const char *url,
                            const char *bearer_token,
                            const char *post_body,
                            int timeout_ms,
                            HttpResult *result);

// POST url as multipart/form-data. `fields` holds plain "name=value"
// text parts; the optional binary file part is described by the file_*
// arguments (file_data == nullptr sends a form without a file). The
// request body is assembled in memory (PSRAM preferred) and may hold
// hundreds of kilobytes, e.g. a recorded audio upload.
esp_err_t http_post_multipart(const char *url,
                              const char *bearer_token,
                              const char *const *fields,
                              std::size_t field_count,
                              const char *file_field_name,
                              const char *file_name,
                              const char *file_content_type,
                              const void *file_data,
                              std::size_t file_size,
                              int timeout_ms,
                              HttpResult *result);

// PATCH url with optional Bearer token and optional JSON request body.
// Returns ESP_OK and fills result. The caller must free result.body with
// free() when non-null.
esp_err_t http_patch(const char *url,
                     const char *bearer_token,
                     const char *post_body,
                     HttpResult *result);

// DELETE url with optional Bearer token. Returns ESP_OK and fills result.
// The caller must free result.body with free() when non-null.
esp_err_t http_delete(const char *url,
                      const char *bearer_token,
                      HttpResult *result);

// Convenience: GET and copy the JSON body into a caller-supplied buffer.
esp_err_t http_get_json(const char *url,
                        const char *bearer_token,
                        char *out,
                        std::size_t out_size);

// Convenience: GET and copy the JSON body into a caller-supplied buffer, and
// copy the response's "Date" header (IMF-fixdate, e.g. "Mon, 21 Dec 2026
// 19:22:18 GMT") into date_out when non-null. The device has no clock of its
// own, so the meal-plan layer uses this header as its "today" anchor.
esp_err_t http_get_json_with_date(const char *url,
                                   const char *bearer_token,
                                   char *out,
                                   std::size_t out_size,
                                   char *date_out,
                                   std::size_t date_out_size);

// Convenience: GET and append the JSON body to a std::string.
esp_err_t http_get_string(const char *url,
                          const char *bearer_token,
                          std::string &out);
