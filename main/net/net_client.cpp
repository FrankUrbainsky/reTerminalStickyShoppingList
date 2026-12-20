#include "net_client.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "esp_log.h"
#include "esp_http_client.h"

namespace {
constexpr char kTag[] = "net_client";

// Accumulates the response body from HTTP_EVENT_ON_DATA callbacks.
struct BodyCtx {
    std::uint8_t *body = nullptr;
    std::size_t len = 0;
    std::size_t cap = 0;
};

esp_err_t collect_event(esp_http_client_event_t *evt)
{
    auto *ctx = static_cast<BodyCtx *>(evt->user_data);
    switch (evt->event_id) {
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

}  // namespace

static esp_err_t do_request(const char *url,
                     const char *bearer_token,
                     esp_http_client_method_t method,
                     const char *post_body,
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
    config.timeout_ms = 15000;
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
    if (post_body != nullptr) {
        esp_http_client_set_post_field(client, post_body,
                                        static_cast<int>(strlen(post_body)));
        esp_http_client_set_header(client, "Content-Type", "application/json");
    }

    esp_err_t err = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    ESP_LOGI(kTag, "%s %s -> %s (status=%d, body=%u bytes)",
             method_name(method), url, esp_err_to_name(err), status,
             (unsigned)ctx.len);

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
    return do_request(url, bearer_token, HTTP_METHOD_GET, nullptr, result);
}

esp_err_t http_post(const char *url,
                    const char *bearer_token,
                    const char *post_body,
                    HttpResult *result)
{
    return do_request(url, bearer_token, HTTP_METHOD_POST, post_body, result);
}

esp_err_t http_patch(const char *url,
                      const char *bearer_token,
                      const char *post_body,
                      HttpResult *result)
{
    return do_request(url, bearer_token, HTTP_METHOD_PATCH, post_body, result);
}

esp_err_t http_delete(const char *url,
                       const char *bearer_token,
                       HttpResult *result)
{
    return do_request(url, bearer_token, HTTP_METHOD_DELETE, nullptr, result);
}

esp_err_t http_get_json(const char *url,
                        const char *bearer_token,
                        char *out,
                        std::size_t out_size)
{
    HttpResult result = {};
    const esp_err_t err = http_get(url, bearer_token, &result);
    if (err != ESP_OK || result.body == nullptr) {
        return err != ESP_OK ? err : ESP_ERR_INVALID_STATE;
    }

    std::snprintf(out, out_size, "%s", reinterpret_cast<const char *>(result.body));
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
