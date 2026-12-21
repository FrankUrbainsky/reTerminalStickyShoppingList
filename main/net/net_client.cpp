#include "net_client.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"

namespace {
constexpr char kTag[] = "net_client";

// Accumulates the response body from HTTP_EVENT_ON_DATA callbacks.
struct BodyCtx {
    std::uint8_t *body = nullptr;
    std::size_t len = 0;
    std::size_t cap = 0;
    char date[40] = {};  // captured "Date" response header, "" if absent
};

esp_err_t collect_event(esp_http_client_event_t *evt)
{
    auto *ctx = static_cast<BodyCtx *>(evt->user_data);
    switch (evt->event_id) {
    case HTTP_EVENT_ON_HEADER: {
        // The device has no clock of its own; the meal-plan layer anchors
        // "today" on this header. Keys arrive as the server sent them
        // (Mealie lower-cases), so compare case-insensitively.
        if (ctx != nullptr && evt->header_key != nullptr &&
            evt->header_value != nullptr &&
            strncasecmp(evt->header_key, "Date", 4) == 0) {
            std::snprintf(ctx->date, sizeof(ctx->date), "%s",
                          evt->header_value);
        }
        break;
    }
    case HTTP_EVENT_ON_DATA: {
        if (ctx == nullptr || evt->data == nullptr || evt->data_len <= 0) {
            break;
        }
        const std::size_t dlen = static_cast<std::size_t>(evt->data_len);
        if (ctx->len + dlen + 1 > ctx->cap) {
            std::size_t new_cap = ctx->cap != 0 ? ctx->cap * 2 : 1024;
            while (new_cap < ctx->len + dlen + 1) {
                new_cap *= 2;
            }
            auto *grown = static_cast<std::uint8_t *>(realloc(ctx->body, new_cap));
            if (grown == nullptr) {
                ESP_LOGE(kTag, "realloc(%u) failed", (unsigned)new_cap);
                return ESP_ERR_NO_MEM;
            }
            ctx->body = grown;
            ctx->cap = new_cap;
        }
        memcpy(ctx->body + ctx->len, evt->data, dlen);
        ctx->len += dlen;
        ctx->body[ctx->len] = '\0';
        break;
    }
    case HTTP_EVENT_ERROR:
        ESP_LOGW(kTag, "http event: error");
        break;
    default:
        break;
    }
    return ESP_OK;
}

// Human-readable name of an esp_http_client method, for log lines.
const char *method_name(esp_http_client_method_t method)
{
    switch (method) {
    case HTTP_METHOD_GET:
        return "GET";
    case HTTP_METHOD_POST:
        return "POST";
    case HTTP_METHOD_PUT:
        return "PUT";
    case HTTP_METHOD_DELETE:
        return "DELETE";
    case HTTP_METHOD_HEAD:
        return "HEAD";
    case HTTP_METHOD_PATCH:
        return "PATCH";
    default:
        return "?";
    }
}

constexpr int kDefaultTimeoutMs = 15000;
// Boundary for the multipart/form-data builder below; long enough to
// never collide with audio content.
constexpr char kBoundary[] = "----StickyFormBoundary0e5a7c1d9b4f";

}  // namespace

static esp_err_t do_request_ex(const char *url,
                               const char *bearer_token,
                               esp_http_client_method_t method,
                               const char *post_body,
                               int post_len,
                               const char *content_type,
                               int timeout_ms,
                               HttpResult *result)
{
    if (url == nullptr || result == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    std::memset(result, 0, sizeof(*result));

    BodyCtx ctx = {};

    esp_http_client_config_t config = {};
    config.url = url;
    config.method = method;
    config.buffer_size = 4096;
    config.timeout_ms = timeout_ms;
    // esp_http_client_perform() consumes the body internally; without an
    // event handler the data is silently dropped. Collect it here instead.
    config.event_handler = collect_event;
    config.user_data = &ctx;

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == nullptr) {
        ESP_LOGE(kTag, "http client init failed for %s", url);
        return ESP_ERR_NO_MEM;
    }

    if (bearer_token != nullptr && bearer_token[0] != '\0') {
        char auth[600];
        std::snprintf(auth, sizeof(auth), "Bearer %s", bearer_token);
        esp_http_client_set_header(client, "Authorization", auth);
    }
    if (post_body != nullptr && post_len > 0) {
        esp_http_client_set_post_field(client, post_body, post_len);
        esp_http_client_set_header(
            client, "Content-Type",
            content_type != nullptr ? content_type : "application/json");
    }

    esp_err_t err = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    ESP_LOGI(kTag, "%s %s -> %s (status=%d, body=%u bytes)",
             method_name(method), url, esp_err_to_name(err), status,
             (unsigned)ctx.len);
    std::snprintf(result->date_header, sizeof(result->date_header), "%s",
                  ctx.date);

    if (err == ESP_OK) {
        result->status = status;
        if (ctx.len > 0) {
            result->body = ctx.body;
            result->size = ctx.len;
            ctx.body = nullptr;  // ownership transferred to the caller
        } else if (method != HTTP_METHOD_GET) {
            // An empty body is legitimate for mutations (e.g. Homebox's
            // DELETE answering 204); keep ESP_OK. GETs are expected to
            // carry a payload, so an empty one stays an error.
        } else {
            err = ESP_ERR_INVALID_RESPONSE;
        }
        if (err == ESP_OK && status >= 400) {
            err = ESP_FAIL;  // surface server errors instead of parsing them
        }
    } else {
        ESP_LOGW(kTag, "request to %s failed: %s", url, esp_err_to_name(err));
    }

    if (ctx.body != nullptr) {
        free(ctx.body);
    }
    esp_http_client_cleanup(client);
    return err;
}

esp_err_t http_get(const char *url,
                    const char *bearer_token,
                    HttpResult *result)
{
    return do_request_ex(url, bearer_token, HTTP_METHOD_GET, nullptr, 0,
                         nullptr, kDefaultTimeoutMs, result);
}

esp_err_t http_post(const char *url,
                    const char *bearer_token,
                    const char *post_body,
                    HttpResult *result)
{
    return http_post_timeout(url, bearer_token, post_body,
                             kDefaultTimeoutMs, result);
}

esp_err_t http_post_timeout(const char *url,
                            const char *bearer_token,
                            const char *post_body,
                            int timeout_ms,
                            HttpResult *result)
{
    const int len =
        post_body != nullptr ? static_cast<int>(strlen(post_body)) : 0;
    return do_request_ex(url, bearer_token, HTTP_METHOD_POST, post_body, len,
                         nullptr, timeout_ms, result);
}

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
                              HttpResult *result)
{
    if (url == nullptr || result == nullptr ||
        (file_data == nullptr && file_size > 0)) {
        return ESP_ERR_INVALID_ARG;
    }

    // Assemble the whole body up front: text fields, the optional binary
    // file part, and the closing boundary. Audio uploads run into the
    // hundreds of kilobytes, so prefer PSRAM for the buffer.
    std::size_t cap = file_size + 2048;
    for (std::size_t i = 0; i < field_count; ++i) {
        cap += fields[i] != nullptr ? strlen(fields[i]) + 192 : 0;
    }
    std::uint8_t *body = static_cast<std::uint8_t *>(
        heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (body == nullptr) {
        body = static_cast<std::uint8_t *>(malloc(cap));
    }
    if (body == nullptr) {
        ESP_LOGE(kTag, "no memory for %u-byte multipart body",
                 (unsigned)cap);
        return ESP_ERR_NO_MEM;
    }

    std::size_t len = 0;
    auto append = [&body, &len, cap](const void *data, std::size_t n) {
        if (data != nullptr && n > 0 && len + n <= cap) {
            memcpy(body + len, data, n);
            len += n;
        }
    };
    auto append_str = [&append](const char *s) {
        append(s, s != nullptr ? strlen(s) : 0);
    };

    for (std::size_t i = 0; i < field_count; ++i) {
        const char *field = fields[i];
        if (field == nullptr) {
            continue;
        }
        append_str("--");
        append_str(kBoundary);
        append_str("\r\n");
        append_str("Content-Disposition: form-data; name=\"");
        const char *eq = strchr(field, '=');
        append(field, eq != nullptr ? static_cast<std::size_t>(eq - field)
                                    : strlen(field));
        append_str("\"\r\n\r\n");
        append_str(eq != nullptr ? eq + 1 : "");
        append_str("\r\n");
    }
    if (file_data != nullptr && file_size > 0) {
        append_str("--");
        append_str(kBoundary);
        append_str("\r\n");
        append_str("Content-Disposition: form-data; name=\"");
        append_str(file_field_name);
        append_str("\"; filename=\"");
        append_str(file_name);
        append_str("\"\r\n");
        append_str("Content-Type: ");
        append_str(file_content_type);
        append_str("\r\n\r\n");
        append(file_data, file_size);
        append_str("\r\n");
    }
    append_str("--");
    append_str(kBoundary);
    append_str("--\r\n");

    char content_type[128];
    std::snprintf(content_type, sizeof(content_type),
                  "multipart/form-data; boundary=%s", kBoundary);

    const esp_err_t err = do_request_ex(url, bearer_token, HTTP_METHOD_POST,
                                        reinterpret_cast<const char *>(body),
                                        static_cast<int>(len), content_type,
                                        timeout_ms, result);
    free(body);
    return err;
}
esp_err_t http_patch(const char *url,
                      const char *bearer_token,
                      const char *post_body,
                      HttpResult *result)
{
    return http_post_timeout(url, bearer_token, post_body,
                             kDefaultTimeoutMs, result);
}

esp_err_t http_delete(const char *url,
                       const char *bearer_token,
                       HttpResult *result)
{
    return do_request_ex(url, bearer_token, HTTP_METHOD_DELETE, nullptr, 0,
                         nullptr, kDefaultTimeoutMs, result);
}

esp_err_t http_get_json(const char *url,
                        const char *bearer_token,
                        char *out,
                        std::size_t out_size)
{
    return http_get_json_with_date(url, bearer_token, out, out_size,
                                   nullptr, 0);
}

esp_err_t http_get_json_with_date(const char *url,
                                   const char *bearer_token,
                                   char *out,
                                   std::size_t out_size,
                                   char *date_out,
                                   std::size_t date_out_size)
{
    HttpResult result = {};
    const esp_err_t err = http_get(url, bearer_token, &result);
    if (err != ESP_OK || result.body == nullptr) {
        return err != ESP_OK ? err : ESP_ERR_INVALID_STATE;
    }

    std::snprintf(out, out_size, "%s", reinterpret_cast<const char *>(result.body));
    if (date_out != nullptr && date_out_size > 0) {
        std::snprintf(date_out, date_out_size, "%s", result.date_header);
    }
    free(result.body);
    return ESP_OK;
}

esp_err_t http_get_string(const char *url,
                          const char *bearer_token,
                          std::string &out)
{
    HttpResult result = {};
    const esp_err_t err = http_get(url, bearer_token, &result);
    if (err != ESP_OK || result.body == nullptr) {
        return err != ESP_OK ? err : ESP_ERR_INVALID_STATE;
    }

    out.assign(reinterpret_cast<const char *>(result.body), result.size);
    free(result.body);
    return ESP_OK;
}
