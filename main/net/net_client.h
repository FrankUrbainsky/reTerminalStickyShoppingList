#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "esp_err.h"

struct HttpResult {
    int status = 0;
    std::uint8_t *body = nullptr;   // NUL-terminated, heap allocated
    std::size_t size = 0;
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

// Convenience: GET and append the JSON body to a std::string.
esp_err_t http_get_string(const char *url,
                          const char *bearer_token,
                          std::string &out);
