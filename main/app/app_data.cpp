#include "app_data.h"

#include <cstdarg>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <mutex>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "config.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "homebox_page.h"
#include "net_client.h"

namespace {

constexpr char kTag[] = "app_data";

// Serializes concurrent AI round trips: the STT/LLM request buffers and the
// conversation history below are file-static, so two worker tasks must never
// run the pipeline at the same time. A worker blocked on this mutex polls the
// abort callback before and after taking it (see ai_voice_process), so a
// cancelled or superseded session never queues behind a live one for long.
std::mutex s_ai_mutex;

// ---------------------------------------------------------------------------
// Minimal JSON helpers (the payloads are flat enough for string scanning).
// ---------------------------------------------------------------------------

// Map a hex digit character to its value, or -1 if not a hex digit.
static int hex_digit_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Append the UTF-8 encoding of code point cp to out[len:], bounds-checked.
// Returns the new length. (BMP only — surrogate pairs are not expected.)
static size_t append_utf8(char *out, size_t len, size_t out_size, uint32_t cp)
{
    char buf[3];
    size_t n;
    if (cp < 0x80) {
        buf[0] = static_cast<char>(cp);
        n = 1;
    } else if (cp < 0x800) {
        buf[0] = static_cast<char>(0xC0u | (cp >> 6));
        buf[1] = static_cast<char>(0x80u | (cp & 0x3F));
        n = 2;
    } else {
        buf[0] = static_cast<char>(0xE0u | (cp >> 12));
        buf[1] = static_cast<char>(0x80u | ((cp >> 6) & 0x3F));
        buf[2] = static_cast<char>(0x80u | (cp & 0x3F));
        n = 3;
    }
    for (size_t i = 0; i < n && len + 1 < out_size; ++i) {
        out[len++] = buf[i];
    }
    return len;
}

// Copy the string value that follows "key": within [start, end) into out.
// Handles \" escapes literally (drops the backslash), decodes the JSON
// control-character escapes \n \t \r to the real characters, and decodes
// \uXXXX escapes (BMP) to UTF-8 — Koffan sends e.g. "&" as \u0026.
static bool extract_string_field(const char *start, const char *end, const char *key,
                                 char *out, size_t out_size)
{
    char pattern[64];
    std::snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const size_t plen = strlen(pattern);
    for (const char *p = start; p != nullptr && p + plen <= end;) {
        p = strstr(p, pattern);
        if (p == nullptr || p + plen > end) {
            return false;
        }
        p += plen;
        while (p < end && (*p == ' ' || *p == '\t' || *p == ':')) {
            ++p;
        }
        if (p >= end || *p != '"') {
            // Value is not a string (null/number); keep looking.
            continue;
        }
        ++p;
        size_t len = 0;
        while (p < end && *p != '"') {
            char c = *p++;
            if (c == '\\' && p < end) {
                c = *p++;
                if (c == 'u') {
                    // \uXXXX: decode a BMP code point to UTF-8. Only consume
                    // the digits when all four are valid hex; otherwise fall
                    // through and keep 'u' literally.
                    uint32_t cp = 0;
                    bool ok = true;
                    for (int i = 0; i < 4; ++i) {
                        const int v = (p + i < end) ? hex_digit_value(p[i]) : -1;
                        if (v < 0) {
                            ok = false;
                            break;
                        }
                        cp = (cp << 4) | static_cast<uint32_t>(v);
                    }
                    if (ok) {
                        p += 4;
                        len = append_utf8(out, len, out_size, cp);
                        continue;
                    }
                } else if (c == 'n' || c == 't' || c == 'r') {
                    // JSON control-character escapes: decode to the real
                    // characters. The text wrapper treats anything <= 0x20 as
                    // a word separator, so embedded newlines in recipe step
                    // text simply flow as line breaks.
                    c = c == 'n' ? '\n' : (c == 't' ? '\t' : '\r');
                }
                // Any other escape (\" \\ \/ \b \f) stays literal.
            }
            if (len + 1 < out_size) {
                out[len++] = c;
            }
        }
        out[len] = '\0';
        return true;
    }
    return false;
}

// Copy the integer value that follows "key": within [start, end).
static bool extract_int_field(const char *start, const char *end, const char *key,
                              long &out)
{
    char pattern[64];
    std::snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    const size_t plen = strlen(pattern);
    for (const char *p = start; p != nullptr && p + plen <= end;) {
        p = strstr(p, pattern);
        if (p == nullptr || p + plen > end) {
            return false;
        }
        p += plen;
        while (p < end && (*p == ' ' || *p == '\t')) {
            ++p;
        }
        if (p >= end) {
            return false;
        }
        char *stop = nullptr;
        const long value = std::strtol(p, &stop, 10);
        if (stop != p) {
            out = value;
            return true;
        }
        // Value is not a number (null/string); keep looking.
        p = stop != nullptr ? stop : p + 1;
    }
    return false;
}

// Walk a top-level JSON array of flat objects and call visit() for each
// object body. array_start points just past the opening '['. Returns the
// number of objects visited; returning false from visit() stops the walk.
template <typename Visitor>
static int walk_json_array_at(const char *array_start, Visitor visit)
{
    int count = 0;
    const char *p = array_start;
    while (true) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == ',') {
            ++p;
        }
        if (*p == '\0' || *p == ']') {
            break;
        }
        if (*p != '{') {
            ++p;
            continue;
        }
        // Find the end of this object via brace-depth counting.
        int depth = 0;
        const char *q = p;
        while (*q != '\0') {
            if (*q == '{') {
                ++depth;
            } else if (*q == '}') {
                if (--depth == 0) {
                    break;
                }
            }
            ++q;
        }
        if (*q != '}') {
            break;  // truncated JSON
        }
        if (!visit(p, q)) {
            break;  // visitor asked to stop
        }
        ++count;
        p = q + 1;
    }
    return count;
}

// Walk a top-level JSON array of flat objects ({"..":[{...},{...}]}) and call
// visit() for each object body.
template <typename Visitor>
static int walk_json_array(const char *json, const char *key, Visitor visit)
{
    const char *array_key = strstr(json, key);
    if (array_key == nullptr) {
        return 0;
    }
    array_key = strchr(array_key + strlen(key), '[');
    if (array_key == nullptr) {
        return 0;
    }
    return walk_json_array_at(array_key + 1, visit);
}

// ---------------------------------------------------------------------------
// Date helpers (civil calendar, no libc timezone involvement).
// ---------------------------------------------------------------------------

// Days since 1970-01-01 (Howard Hinnant's civil calendar algorithms).
static long days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    const long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long>(doe) - 719468;
}

static void civil_from_days(long z, int &y, int &m, int &d)
{
    z += 719468;
    const long era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe =
        (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long yy = static_cast<long>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    m = static_cast<int>(mp + (mp < 10 ? 3 : -9));
    y = static_cast<int>(yy + (m <= 2));
}

static bool parse_iso_date(const char *s, int &y, int &m, int &d)
{
    if (s == nullptr || strlen(s) < 10) {
        return false;
    }
    int yy = 0;
    int mm = 0;
    int dd = 0;
    if (std::sscanf(s, "%4d-%2d-%2d", &yy, &mm, &dd) != 3) {
        return false;
    }
    if (mm < 1 || mm > 12 || dd < 1 || dd > 31) {
        return false;
    }
    y = yy;
    m = mm;
    d = dd;
    return true;
}

static const char *weekday_full_name(long days)
{
    // 1970-01-01 was a Thursday; Monday = 0.
    static const char *kNames[] = {"Montag", "Dienstag", "Mittwoch",
                                   "Donnerstag", "Freitag", "Samstag",
                                   "Sonntag"};
    long idx = (days + 3) % 7;
    if (idx < 0) {
        idx += 7;
    }
    return kNames[idx];
}

// --- Server-date anchoring -------------------------------------------------
// The device has no clock of its own: "today" is whatever the Mealie server
// says. When today carries no meal plan, /today answers with a bare [] and no
// entry brings a date along — the Date response header (IMF-fixdate, sent by
// every HTTP/1.1 server) is the remaining anchor. It is parsed to epoch
// seconds, converted to the German local date and shown as the shown day.

// "Mon, 21 Dec 2026 19:22:18 GMT" -> UTC epoch seconds. False when the
// header is missing or malformed; the zone token is assumed GMT, as servers
// send it for HTTP dates.
static bool parse_http_date_epoch(const char *header, long &epoch_out)
{
    if (header == nullptr || header[0] == '\0') {
        return false;
    }
    static const char *kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    int day = 0;
    int year = 0;
    int hh = 0;
    int mm = 0;
    int ss = 0;
    char month[4] = {};
    // The weekday name runs up to the first comma; the fixed-order fields
    // follow it.
    if (std::sscanf(header, "%*[^,], %d %3s %d %d:%d:%d", &day, month, &year,
                    &hh, &mm, &ss) != 6) {
        return false;
    }
    int month_num = 0;
    for (int i = 0; i < 12; ++i) {
        if (strncasecmp(month, kMonths[i], 3) == 0) {
            month_num = i + 1;
            break;
        }
    }
    if (month_num == 0 || day < 1 || day > 31 || year < 1970 || year > 9999 ||
        hh > 23 || mm > 59 || ss > 60) {
        return false;
    }
    epoch_out = days_from_civil(year, month_num, day) * 86400L +
                static_cast<long>(hh) * 3600L + static_cast<long>(mm) * 60L +
                ss;
    return true;
}

// Epoch day of the last Sunday of a month. Sunday is index 6 in
// weekday_full_name's Monday=0 scheme, i.e. (days+3)%7 == 6.
static long last_sunday_epoch_day(int year, int month)
{
    static const int kDays[] = {31, 28, 31, 30, 31, 30,
                                31, 31, 30, 31, 30, 31};
    const bool leap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
    const int last = kDays[month - 1] + ((month == 2 && leap) ? 1 : 0);
    const long last_dow = (days_from_civil(year, month, last) + 3) % 7;
    const long back = (last_dow - 6 + 7) % 7;
    return days_from_civil(year, month, last - static_cast<int>(back));
}

// German local offset in hours for a UTC epoch: 1 (CET) or 2 (CEST). EU
// summer time runs from 01:00 UTC on the last Sunday of March to 01:00 UTC
// on the last Sunday of October — fixed rules, no tz database needed.
static int german_offset_hours(long epoch_utc)
{
    int y = 0;
    int m = 0;
    int d = 0;
    const long day = epoch_utc / 86400L;  // these epochs are >= 1970
    civil_from_days(day, y, m, d);
    const int hour = static_cast<int>((epoch_utc % 86400L) / 3600L);
    const long dst_start = last_sunday_epoch_day(y, 3);
    const long dst_end = last_sunday_epoch_day(y, 10);
    const bool in_dst = (day > dst_start || (day == dst_start && hour >= 1)) &&
                        (day < dst_end || (day == dst_end && hour < 1));
    return in_dst ? 2 : 1;
}

// UTC epoch -> "YYYY-MM-DD" of the German local date.
static void epoch_to_local_iso_date(long epoch_utc, char *out,
                                     std::size_t out_size)
{
    int y = 0;
    int m = 0;
    int d = 0;
    const long local_epoch =
        epoch_utc + static_cast<long>(german_offset_hours(epoch_utc)) * 3600L;
    civil_from_days(local_epoch / 86400L, y, m, d);
    std::snprintf(out, out_size, "%04d-%02d-%02d", y, m, d);
}

}  // namespace

void shift_iso_date(char *date, int delta)
{
    if (date == nullptr || delta == 0) {
        return;
    }
    int y = 0;
    int m = 0;
    int d = 0;
    if (!parse_iso_date(date, y, m, d)) {
        return;
    }
    civil_from_days(days_from_civil(y, m, d) + delta, y, m, d);
    std::snprintf(date, 11, "%04d-%02d-%02d", y, m, d);
}

void format_date_german(const char *iso_date, char *out, size_t out_size)
{
    int y = 0;
    int m = 0;
    int d = 0;
    if (!parse_iso_date(iso_date, y, m, d)) {
        std::snprintf(out, out_size, "%s", iso_date != nullptr ? iso_date : "");
        return;
    }
    // German short style: "Freitag, 18.12." — full weekday, no year.
    std::snprintf(out, out_size, "%s, %02d.%02d",
                  weekday_full_name(days_from_civil(y, m, d)), d, m);
}

// ---------------------------------------------------------------------------
// Koffan
// ---------------------------------------------------------------------------

void update_shopping_list(AppState &state)
{
    char body[16384] = {};
    const esp_err_t result = http_get_json(KOFFAN_BASE_URL_MACRO "/api/v1/sections/"
                                               KOFFAN_SECTION_ID_MACRO "/items",
                                           KOFFAN_TOKEN_MACRO, body, sizeof(body));
    state.shopping_list.valid = result == ESP_OK;
    state.shopping_list.error = result;

    if (result != ESP_OK) {
        ESP_LOGW(kTag, "Shopping list fetch failed: %s", esp_err_to_name(result));
        state.shopping_list.count = 0;
        return;
    }

    // The body is {"items":[{...},{...}]} with flat item objects; walk them
    // object by object and pull out each item's id, name and completed flag.
    auto visit = [&](const char *start, const char *end) {
        if (state.shopping_list.count >= 128) {
            return false;
        }
        ShoppingItem &item = state.shopping_list.items[state.shopping_list.count];
        std::snprintf(item.name, sizeof(item.name), "%s", "");
        item.completed = false;
        item.quantity = 0;
        long id = 0;
        if (extract_int_field(start, end, "id", id)) {
            item.id = static_cast<int>(id);
        } else {
            item.id = 0;
        }
        char name[128];
        if (extract_string_field(start, end, "name", name, sizeof(name))) {
            std::strncpy(item.name, name, sizeof(item.name) - 1);
            item.name[sizeof(item.name) - 1] = '\0';
        }
        // "completed":true|false — a boolean, scanned as a bare token.
        for (const char *s = start; s < end;) {
            const char *c = strstr(s, "\"completed\":");
            if (c == nullptr || c >= end) {
                break;
            }
            item.completed = (strncmp(c + 12, "true", 4) == 0);
            break;
        }
        ++state.shopping_list.count;
        return true;
    };
    // visit() below uses state.shopping_list.count as its write cursor into
    // items[]; without this reset the cursor carries over from the previous
    // fetch and the count oscillates (69 -> 59 -> 69 ...), duplicating the
    // first server items on alternate reloads.
    state.shopping_list.count = 0;
    const int count = walk_json_array(body, "\"items\"", visit);
    state.shopping_list.count = count;
    shopping_list_sort_unchecked_first(state);
    ESP_LOGI(kTag, "Shopping list: %d items", count);
}

void shopping_list_sort_unchecked_first(AppState &state)
{
    // Stable partition into unticked-first / completed-after, preserving the
    // relative order within each group. No allocation: a single swap pass.
    ShoppingItem *items = state.shopping_list.items;
    const int count = state.shopping_list.count;
    int write = 0;
    for (int read = 0; read < count; ++read) {
        if (!items[read].completed) {
            if (write != read) {
                const ShoppingItem tmp = items[read];
                items[read] = items[write];
                items[write] = tmp;
            }
            ++write;
        }
    }
}

esp_err_t koffan_toggle_item(int item_id)
{
    if (item_id <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    char url[192];
    std::snprintf(url, sizeof(url), "%s/api/v1/items/%d/toggle",
                  KOFFAN_BASE_URL_MACRO, item_id);
    HttpResult result = {};
    const esp_err_t err = http_post(url, KOFFAN_TOKEN_MACRO, nullptr, &result);
    if (result.body != nullptr) {
        free(result.body);
    }
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "Toggle item %d failed: %s", item_id, esp_err_to_name(err));
    }
    return err;
}

esp_err_t koffan_create_item(const char *name, int quantity)
{
    if (name == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    // JSON-escape the name: only the two characters that can break out of
    // a JSON string matter here (control characters are not expected in
    // item names).
    char escaped[256];
    size_t e = 0;
    for (const char *p = name; *p != '\0' && e + 2 < sizeof(escaped); ++p) {
        if (*p == '"' || *p == '\\') {
            escaped[e++] = '\\';
        }
        escaped[e++] = *p;
    }
    escaped[e] = '\0';
    char body[512];
    std::snprintf(body, sizeof(body),
                  "{\"name\":\"%s\",\"quantity\":%d,\"section_id\":1}",
                  escaped, quantity);
    HttpResult result = {};
    const esp_err_t err =
        http_post(KOFFAN_BASE_URL_MACRO "/api/v1/items", KOFFAN_TOKEN_MACRO,
                  body, &result);
    if (result.body != nullptr) {
        free(result.body);
    }
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "Create Koffan item '%s' failed: %s", name,
                 esp_err_to_name(err));
    }
    return err;
}

// ---------------------------------------------------------------------------
// Mealie
// ---------------------------------------------------------------------------

static const char *entry_type_german(const char *type)
{
    if (type == nullptr) {
        return "";
    }
    if (strcmp(type, "breakfast") == 0) {
        return "Frühstück";
    }
    if (strcmp(type, "lunch") == 0) {
        return "Mittagessen";
    }
    if (strcmp(type, "dinner") == 0) {
        return "Abendessen";
    }
    if (strcmp(type, "snack") == 0) {
        return "Snack";
    }
    return type;  // unknown types pass through unchanged
}

// ---------------------------------------------------------------------------
// Meal-plan day cache
// ---------------------------------------------------------------------------
// Day navigation used to hit the network on every swipe. Mealie's range query
// (?start_date=&end_date=) answers a whole window in one paginated request,
// so we keep the last kCacheMaxDays distinct days in RAM and serve swipes from
// memory. Stepping outside the cache costs one window fetch, which then caches
// the days around the newly shown one as well. The cache is RAM-only: it
// refills on boot, and the OK button (RefreshPage) forces a fresh fetch.

namespace {

constexpr int kCacheMaxDays = 31;     // distinct days kept (~4 weeks of slack)
constexpr int kCacheWindowBack = 7;  // days fetched before the shown day
constexpr int kCacheWindowFwd = 7;   // days fetched after the shown day
constexpr int kCacheEntriesPerDay = 6;

struct CachedMealDay {
    char date[16];  // "2026-12-18"
    MealPlanEntry entries[kCacheEntriesPerDay];
    int entry_count = 0;
};

CachedMealDay s_day_cache[kCacheMaxDays];
int s_day_cache_count = 0;

// Shared response buffer for meal-plan fetches. The main task only has 32 KB
// of stack: two nested 16 KB stack buffers (update_meal_plan + window fetch)
// overflowed it, so the buffer lives in BSS and is reused by every fetch.
// 40 KB holds a full page of 50 meal entries (Mealie caps per_page at 50).
constexpr size_t kMealBodySize = 40960;
char s_meal_body[kMealBodySize];

// Absolute day distance between two ISO dates; 0 when either side fails to
// parse (eviction then drops an arbitrary day, fine for junk input).
long iso_date_distance_days(const char *a, const char *b)
{
    int ay = 0, am = 0, ad = 0;
    int by = 0, bm = 0, bd = 0;
    if (!parse_iso_date(a, ay, am, ad) || !parse_iso_date(b, by, bm, bd)) {
        return 0;
    }
    const long diff = days_from_civil(ay, am, ad) - days_from_civil(by, bm, bd);
    return diff < 0 ? -diff : diff;
}

// Returns the cache slot for `date`, creating one when missing. When the cache
// is full, the day farthest from `date` is evicted, so the cache stays centred
// on wherever the user is browsing.
CachedMealDay *cache_slot_for_date(const char *date)
{
    for (int i = 0; i < s_day_cache_count; ++i) {
        if (strcmp(s_day_cache[i].date, date) == 0) {
            return &s_day_cache[i];
        }
    }
    CachedMealDay *slot = nullptr;
    if (s_day_cache_count < kCacheMaxDays) {
        slot = &s_day_cache[s_day_cache_count++];
    } else {
        int victim = 0;
        long farthest = -1;
        for (int i = 0; i < kCacheMaxDays; ++i) {
            const long dist = iso_date_distance_days(s_day_cache[i].date, date);
            if (dist > farthest) {
                farthest = dist;
                victim = i;
            }
        }
        slot = &s_day_cache[victim];
    }
    slot->entry_count = 0;
    std::snprintf(slot->date, sizeof(slot->date), "%s", date);
    return slot;
}

const CachedMealDay *cache_find_date(const char *date)
{
    if (date == nullptr || date[0] == '\0') {
        return nullptr;
    }
    for (int i = 0; i < s_day_cache_count; ++i) {
        if (strcmp(s_day_cache[i].date, date) == 0) {
            return &s_day_cache[i];
        }
    }
    return nullptr;
}

// Appends one meal-plan item object to the slot for its date.
bool cache_visit_meal_item(const char *start, const char *end)
{
    char date[16] = {};
    if (!extract_string_field(start, end, "date", date, sizeof(date))) {
        return true;  // no date field: skip the item
    }
    char type[24] = {};
    char name[96] = {};
    char recipe_id[40] = {};
    const bool has_type =
        extract_string_field(start, end, "entryType", type, sizeof(type));
    const bool has_name =
        extract_string_field(start, end, "name", name, sizeof(name));
    // Top-level "recipeId" (null for free-text entries); the nested "recipe"
    // object carries its own "id", which extract_string_field does not match.
    const bool has_recipe_id =
        extract_string_field(start, end, "recipeId", recipe_id,
                             sizeof(recipe_id));

    CachedMealDay *day = cache_slot_for_date(date);
    if (day->entry_count >= kCacheEntriesPerDay) {
        return true;  // this day already holds its maximum
    }
    // One line per meal: a cold start parses today's meals twice (the bare
    // /today array plus the window fetch), and Mealie may itself list the
    // same recipe more than once (multiple portions). Both cases would show
    // the meal twice, so deduplicate by name within the day.
    if (has_name) {
        for (int i = 0; i < day->entry_count; ++i) {
            if (strcmp(day->entries[i].recipe_name, name) == 0) {
                return true;
            }
        }
    }
    MealPlanEntry &entry = day->entries[day->entry_count++];
    entry.category[0] = '\0';
    entry.recipe_name[0] = '\0';
    entry.recipe_id[0] = '\0';
    if (has_type) {
        std::strncpy(entry.category, entry_type_german(type),
                     sizeof(entry.category) - 1);
        entry.category[sizeof(entry.category) - 1] = '\0';
    }
    if (has_name) {
        std::strncpy(entry.recipe_name, name, sizeof(entry.recipe_name) - 1);
        entry.recipe_name[sizeof(entry.recipe_name) - 1] = '\0';
    }
    if (has_recipe_id) {
        std::strncpy(entry.recipe_id, recipe_id, sizeof(entry.recipe_id) - 1);
        entry.recipe_id[sizeof(entry.recipe_id) - 1] = '\0';
    }
    return true;
}

// Parses one Mealie response body into the cache. /today answers with a bare
// array, date-filtered queries with a paginated envelope {"items":[...],
// "total_pages":N}; total_pages is reported back for the fetch loop.
void cache_parse_meal_body(const char *body, int &total_pages)
{
    total_pages = 1;
    long pages = 1;
    if (extract_int_field(body, body + strlen(body), "total_pages", pages) &&
        pages > 1 && pages <= 16) {
        total_pages = static_cast<int>(pages);
    }
    const char *p = body;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        ++p;
    }
    if (*p == '[') {
        walk_json_array_at(p + 1, cache_visit_meal_item);
    } else {
        walk_json_array(body, "\"items\"", cache_visit_meal_item);
    }
}

// Fetches [start_date, end_date] from Mealie, following pagination, and stores
// every day in the cache. Returns ESP_OK when at least the first page arrived.
esp_err_t fetch_meal_plan_window(const char *start_date, const char *end_date)
{
    char url[384];
    esp_err_t result = ESP_FAIL;
    int total_pages = 1;
    for (int page = 1; page <= total_pages; ++page) {
        std::snprintf(url, sizeof(url),
                      "%s/api/households/mealplans?start_date=%s&end_date=%s"
                      "&page=%d",
                      MEALIE_BASE_URL_MACRO, start_date, end_date, page);
        const esp_err_t err =
            http_get_json(url, MEALIE_TOKEN_MACRO, s_meal_body,
                          sizeof(s_meal_body));
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "Meal plan window page %d failed: %s", page,
                     esp_err_to_name(err));
            break;  // keep whatever earlier pages cached
        }
        cache_parse_meal_body(s_meal_body, total_pages);
        result = ESP_OK;
    }
    return result;
}

}  // namespace

void update_meal_plan(AppState &state, bool force_refresh)
{
    // The OK button posts RefreshPage: honour it with a genuinely fresh fetch.
    if (force_refresh) {
        s_day_cache_count = 0;
    }

    // 1. Cache hit: serve the shown day without touching the network.
    const CachedMealDay *cached = cache_find_date(state.meal_plan.date);
    if (cached != nullptr) {
        state.meal_plan.valid = true;
        state.meal_plan.error = ESP_OK;
        state.meal_plan.entry_count = cached->entry_count;
        if (cached->entry_count > 0) {
            std::memcpy(state.meal_plan.entries, cached->entries,
                        static_cast<size_t>(cached->entry_count) *
                            sizeof(MealPlanEntry));
        }
        ESP_LOGI(kTag, "Meal plan %s: %d entries (cache)",
                 state.meal_plan.date, state.meal_plan.entry_count);
        return;
    }

    // 2. Cold start: the device has no clock of its own, so ask the server
    //    which day "today" is before a window can be built around it.
    if (state.meal_plan.date[0] == '\0') {
        char date_header[40] = {};
        const esp_err_t err = http_get_json_with_date(
            MEALIE_BASE_URL_MACRO "/api/households/mealplans/today",
            MEALIE_TOKEN_MACRO, s_meal_body, sizeof(s_meal_body), date_header,
            sizeof(date_header));
        if (err != ESP_OK) {
            state.meal_plan.valid = false;
            state.meal_plan.error = err;
            state.meal_plan.entry_count = 0;
            ESP_LOGW(kTag, "Meal plan fetch failed: %s",
                     esp_err_to_name(err));
            return;
        }
        int total_pages = 1;
        cache_parse_meal_body(s_meal_body, total_pages);
        if (s_day_cache_count > 0) {
            std::snprintf(state.meal_plan.date, sizeof(state.meal_plan.date), "%s",
                          s_day_cache[0].date);
        } else {
            // Nothing planned today: /today carries no date anchor of its
            // own. Fall back to the server's Date response header, converted
            // to the German local date, so the date line renders and the day
            // arrows navigate instead of dead-ending on an empty string.
            long epoch = 0;
            if (!parse_http_date_epoch(date_header, epoch)) {
                state.meal_plan.valid = true;
                state.meal_plan.error = ESP_OK;
                state.meal_plan.entry_count = 0;
                ESP_LOGW(kTag,
                         "Meal plan: no entries today and no usable Date header");
                return;
            }
            epoch_to_local_iso_date(epoch, state.meal_plan.date,
                                    sizeof(state.meal_plan.date));
            ESP_LOGI(kTag,
                     "Meal plan: no entries today; anchored on server date %s",
                     state.meal_plan.date);
        }
    }

    // 3. Cache miss: fetch the window around the shown day so neighbouring
    //    days are cached too — day swipes then stay offline-fast.
    char window_start[16] = {};
    char window_end[16] = {};
    std::snprintf(window_start, sizeof(window_start), "%s",
                  state.meal_plan.date);
    shift_iso_date(window_start, -kCacheWindowBack);
    std::snprintf(window_end, sizeof(window_end), "%s", state.meal_plan.date);
    shift_iso_date(window_end, kCacheWindowFwd);
    const esp_err_t err = fetch_meal_plan_window(window_start, window_end);
    if (err != ESP_OK) {
        state.meal_plan.valid = false;
        state.meal_plan.error = err;
        state.meal_plan.entry_count = 0;
        ESP_LOGW(kTag, "Meal plan window fetch failed: %s",
                 esp_err_to_name(err));
        return;
    }
    // Mark every day of the window as fetched — including the unplanned ones —
    // so swiping through a run of empty days stays cache-fast too.
    char probe[16] = {};
    std::snprintf(probe, sizeof(probe), "%s", window_start);
    for (int i = 0; i <= kCacheWindowBack + kCacheWindowFwd; ++i) {
        cache_slot_for_date(probe);
        shift_iso_date(probe, 1);
    }

    const CachedMealDay *day = cache_find_date(state.meal_plan.date);
    state.meal_plan.valid = true;
    state.meal_plan.error = ESP_OK;
    state.meal_plan.entry_count = day != nullptr ? day->entry_count : 0;
    if (day != nullptr && day->entry_count > 0) {
        std::memcpy(state.meal_plan.entries, day->entries,
                    static_cast<size_t>(day->entry_count) *
                        sizeof(MealPlanEntry));
    }
    ESP_LOGI(kTag, "Meal plan %s: %d entries (window %s..%s)",
             state.meal_plan.date, state.meal_plan.entry_count, window_start,
             window_end);
}

void update_recipe(AppState &state, const char *recipe_id)
{
    if (recipe_id == nullptr || recipe_id[0] == '\0') {
        return;  // nothing selected: keep the current recipe state
    }
    char url[128];
    std::snprintf(url, sizeof(url), "%s/api/recipes/%s",
                  MEALIE_BASE_URL_MACRO, recipe_id);
    // Reuse the shared BSS response buffer: the main task's 32 KB stack must
    // not host another large frame (see s_meal_body above).
    const esp_err_t result = http_get_json(url, MEALIE_TOKEN_MACRO,
                                           s_meal_body, sizeof(s_meal_body));
    state.recipe.valid = result == ESP_OK;
    state.recipe.error = result;

    if (result != ESP_OK) {
        ESP_LOGW(kTag, "Recipe %s fetch failed: %s", recipe_id,
                 esp_err_to_name(result));
        state.recipe.ingredient_count = 0;
        state.recipe.step_count = 0;
        return;
    }

    const char *body = s_meal_body;
    const char *end = body + std::strlen(body);
    RecipeData &recipe = state.recipe;
    std::snprintf(recipe.id, sizeof(recipe.id), "%s", recipe_id);
    recipe.name[0] = '\0';
    // The top-level "name" is the first "name" key in the document (Mealie
    // serializes the recipe's own fields before the nested unit/food objects).
    extract_string_field(body, end, "name", recipe.name, sizeof(recipe.name));

    // Ingredients: walk recipeIngredient[] and take each item's pre-formatted
    // "display" string ("2 Stück  Zucchini"), ready to render as-is.
    recipe.ingredient_count = 0;
    auto visit_ingredient = [&](const char *start, const char *item_end) {
        if (recipe.ingredient_count >= RecipeData::kMaxIngredients) {
            return false;
        }
        const int index = recipe.ingredient_count;
        char display[160];
        display[0] = '\0';
        extract_string_field(start, item_end, "display", display,
                             sizeof(display));
        if (display[0] == '\0') {
            return true;  // no display string: skip the line
        }
        std::strncpy(recipe.ingredients[index], display,
                     sizeof(recipe.ingredients[0]) - 1);
        recipe.ingredients[index][sizeof(recipe.ingredients[0]) - 1] = '\0';
        recipe.ingredient_checked[index] = false;
        ++recipe.ingredient_count;
        return true;
    };
    walk_json_array(body, "\"recipeIngredient\"", visit_ingredient);

    // Steps: walk recipeInstructions[]. In practice "summary" carries the
    // step heading ("Vorbereitung") while "title" is empty; keep either.
    recipe.step_count = 0;
    auto visit_step = [&](const char *start, const char *item_end) {
        if (recipe.step_count >= RecipeData::kMaxSteps) {
            return false;
        }
        const int index = recipe.step_count++;
        char title[64] = {};
        char summary[64] = {};
        char text[384] = {};
        extract_string_field(start, item_end, "title", title, sizeof(title));
        extract_string_field(start, item_end, "summary", summary,
                             sizeof(summary));
        extract_string_field(start, item_end, "text", text, sizeof(text));
        std::snprintf(recipe.step_titles[index],
                      sizeof(recipe.step_titles[index]), "%s",
                      summary[0] != '\0' ? summary : title);
        std::strncpy(recipe.step_texts[index], text,
                     sizeof(recipe.step_texts[index]) - 1);
        recipe.step_texts[index][sizeof(recipe.step_texts[index]) - 1] = '\0';
        return true;
    };
    walk_json_array(body, "\"recipeInstructions\"", visit_step);

    // A freshly fetched recipe always starts at its ingredient page.
    recipe.current_page = 0;
    ESP_LOGI(kTag, "Recipe '%s': %d ingredients, %d steps", recipe.name,
             recipe.ingredient_count, recipe.step_count);
}

// ---------------------------------------------------------------------------
// Homebox (inventory view)
// ---------------------------------------------------------------------------

namespace {

// Shared response buffer for Homebox fetches (BSS, not the task stack — the
// main task only has 32 KB of stack, see the s_meal_body note above). 32 KB
// comfortably holds a container's item list (largest observed: 19 items); the
// entity tree is tiny.
constexpr size_t kHomeboxBodySize = 32768;
char s_homebox_body[kHomeboxBodySize];

}  // namespace

void update_homebox_overview(AppState &state)
{
    HomeboxData &hb = state.homebox;
    hb.container_count = 0;

    const esp_err_t result =
        http_get_json(HOMEBOX_BASE_URL_MACRO "/api/v1/entities/tree",
                      HOMEBOX_TOKEN_MACRO, s_homebox_body,
                      sizeof(s_homebox_body));
    hb.valid = result == ESP_OK;
    hb.error = result;

    if (result != ESP_OK) {
        ESP_LOGW(kTag, "Homebox tree fetch failed: %s",
                 esp_err_to_name(result));
        return;
    }

    // The tree is a bare JSON array of location nodes:
    // [{"id":...,"name":...,"type":"location","children":[...]}]. Find the
    // kitchen location by name — its UUID is never hardcoded — and collect
    // its sub-containers (the boxes). Unassigned items (parent: null) belong
    // to no location and are deliberately not shown anywhere.
    const char *body = s_homebox_body;
    const char *array_start = strchr(body, '[');
    if (array_start == nullptr) {
        hb.valid = false;
        hb.error = ESP_ERR_INVALID_RESPONSE;
        ESP_LOGW(kTag, "Homebox tree is not a JSON array");
        return;
    }

    bool found = false;
    auto visit_node = [&](const char *start, const char *end) {
        char name[96];
        if (!extract_string_field(start, end, "name", name, sizeof(name)) ||
            strcmp(name, HOMEBOX_LOCATION_MACRO) != 0) {
            return true;  // not the kitchen location; keep looking
        }
        found = true;
        std::strncpy(hb.location_name, name, sizeof(hb.location_name) - 1);
        hb.location_name[sizeof(hb.location_name) - 1] = '\0';

        auto visit_child = [&](const char *cstart, const char *cend) {
            if (hb.container_count >= HomeboxData::kMaxContainers) {
                return false;
            }
            HomeboxContainer &container = hb.containers[hb.container_count];
            std::snprintf(container.id, sizeof(container.id), "%s", "");
            std::snprintf(container.name, sizeof(container.name), "%s", "");
            if (!extract_string_field(cstart, cend, "id", container.id,
                                      sizeof(container.id))) {
                return true;  // node without id — skip it
            }
            extract_string_field(cstart, cend, "name", container.name,
                                 sizeof(container.name));
            ++hb.container_count;
            return true;
        };
        // The children array lives inside this node's body; walking it with
        // the shared helper finds the first "children" key in the body.
        walk_json_array(start, "\"children\"", visit_child);
        return false;  // first match wins; stop the top-level walk
    };
    walk_json_array_at(array_start + 1, visit_node);

    if (!found) {
        hb.valid = false;
        hb.error = ESP_ERR_NOT_FOUND;
        ESP_LOGW(kTag, "Homebox tree has no location named '%s'",
                 HOMEBOX_LOCATION_MACRO);
        return;
    }
    ESP_LOGI(kTag, "Homebox overview: %d containers under '%s'",
             hb.container_count, hb.location_name);
}

esp_err_t update_homebox_items(AppState &state)
{
    HomeboxData &hb = state.homebox;
    hb.item_count = 0;
    hb.item_scroll = 0;

    if (hb.selected_container < 0 ||
        hb.selected_container >= hb.container_count) {
        return ESP_ERR_INVALID_ARG;
    }
    const HomeboxContainer &container = hb.containers[hb.selected_container];

    char url[256];
    std::snprintf(url, sizeof(url), "%s/api/v1/entities?parentIds=%s",
                  HOMEBOX_BASE_URL_MACRO, container.id);
    const esp_err_t result =
        http_get_json(url, HOMEBOX_TOKEN_MACRO, s_homebox_body,
                      sizeof(s_homebox_body));
    if (result != ESP_OK) {
        hb.error = result;
        ESP_LOGW(kTag, "Homebox items fetch failed for '%s': %s",
                 container.name, esp_err_to_name(result));
        return result;
    }

    // The envelope is {"page":-1,...,"items":[{...},...]}; item objects put
    // their own id/name/quantity before the nested parent/entityType objects,
    // so the first-occurrence field scanners pick the right values.
    auto visit_item = [&](const char *start, const char *end) {
        if (hb.item_count >= HomeboxData::kMaxItems) {
            return false;
        }
        HomeboxItem &item = hb.items[hb.item_count];
        std::snprintf(item.id, sizeof(item.id), "%s", "");
        std::snprintf(item.name, sizeof(item.name), "%s", "");
        item.quantity = 0;
        extract_string_field(start, end, "id", item.id, sizeof(item.id));
        extract_string_field(start, end, "name", item.name,
                             sizeof(item.name));
        long quantity = 0;
        extract_int_field(start, end, "quantity", quantity);
        item.quantity = quantity > 0 ? static_cast<int>(quantity) : 0;
        ++hb.item_count;
        return true;
    };
    walk_json_array(s_homebox_body, "\"items\"", visit_item);

    // Sort by name (case-insensitive) — insertion sort, the lists are small
    // (largest observed: 19 items).
    for (int i = 1; i < hb.item_count; ++i) {
        const HomeboxItem key = hb.items[i];
        int j = i - 1;
        while (j >= 0 && strcasecmp(hb.items[j].name, key.name) > 0) {
            hb.items[j + 1] = hb.items[j];
            --j;
        }
        hb.items[j + 1] = key;
    }
    ESP_LOGI(kTag, "Homebox items '%s': %d", container.name, hb.item_count);
    return ESP_OK;
}

esp_err_t homebox_apply_action(AppState &state, int item_index,
                               bool decrease, bool add_zettel)
{
    HomeboxData &hb = state.homebox;
    if (item_index < 0 || item_index >= hb.item_count) {
        return ESP_ERR_INVALID_ARG;
    }
    const HomeboxItem &item = hb.items[item_index];
    // The reference above aliases a slot of the local mirror array, and the
    // deletion branch shifts that array in place — after the shift, the
    // referenced slot holds the *next* item. Snapshot the name before any
    // local mutation can overwrite it (this bug once sent the item below a
    // deleted one to the shopping list instead of the deleted one).
    char item_name[96];
    std::snprintf(item_name, sizeof(item_name), "%s", item.name);

    char url[256];
    std::snprintf(url, sizeof(url), "%s/api/v1/entities/%s",
                  HOMEBOX_BASE_URL_MACRO, item.id);
    HttpResult result = {};
    esp_err_t err;
    if (decrease) {
        // Patch the quantity down by one, never below zero. The UI only
        // offers this button while quantity > 1, but stay defensive.
        char body[64];
        std::snprintf(body, sizeof(body), "{\"quantity\":%d}",
                      item.quantity > 1 ? item.quantity - 1 : 0);
        err = http_patch(url, HOMEBOX_TOKEN_MACRO, body, &result);
    } else {
        err = http_delete(url, HOMEBOX_TOKEN_MACRO, &result);
    }
    if (result.body != nullptr) {
        free(result.body);
    }
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "Homebox %s '%s' failed: %s",
                 decrease ? "decrease" : "delete", item.name,
                 esp_err_to_name(err));
        return err;
    }

    // Mirror the accepted change locally; no refetch needed.
    if (decrease) {
        hb.items[item_index].quantity =
            item.quantity > 1 ? item.quantity - 1 : 0;
    } else {
        for (int i = item_index; i < hb.item_count - 1; ++i) {
            hb.items[i] = hb.items[i + 1];
        }
        --hb.item_count;
        if (hb.item_scroll > hb.item_count - 1) {
            hb.item_scroll = hb.item_count > 0 ? hb.item_count - 1 : 0;
        }
    }

    if (add_zettel) {
        // The companion button also puts the item on the Koffan shopping
        // list (quantity 1). A Koffan failure is logged but does not roll
        // back the Homebox change.
        const esp_err_t koffan_err = koffan_create_item(item_name, 1);
        if (koffan_err != ESP_OK) {
            ESP_LOGW(kTag, "Koffan add for '%s' failed: %s", item_name,
                     esp_err_to_name(koffan_err));
        }
    }
    return ESP_OK;
}// ---------------------------------------------------------------------------
// AI voice view
// ---------------------------------------------------------------------------

namespace {

// Temporary debug (2026-12-21): dump every captured WAV over serial as
// base64 so the audio can be pulled off the device and analysed — the
// STT server ignores the language form field and auto-detects, and a
// real-voice capture came back as English gibberish while clean TTS
// audio transcribed correctly. The dump tells us whether the PDM
// capture itself is healthy (rate, level, spectrum). Set false to
// silence; ~150 KB of base64 per recording at 115200 baud ≈ 15 s.
constexpr bool kDumpCapturedAudio = false;

// Minimal base64 encoder (RFC 4648) for the debug dump; avoids pulling
// the mbedtls component into the main component's requirements just for
// this. Writes NUL-terminated output of at least 4*ceil(len/3)+1 bytes.
void base64_encode_local(char *out, const uint8_t *data, size_t len)
{
    static const char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) |
                           ((i + 1 < len ? static_cast<uint32_t>(data[i + 1])
                                          : 0u) << 8) |
                           (i + 2 < len ? static_cast<uint32_t>(data[i + 2])
                                         : 0u);
        out[o++] = kAlphabet[(v >> 18) & 0x3F];
        out[o++] = kAlphabet[(v >> 12) & 0x3F];
        out[o++] = i + 1 < len ? kAlphabet[(v >> 6) & 0x3F] : '=';
        out[o++] = i + 2 < len ? kAlphabet[v & 0x3F] : '=';
    }
    out[o] = '\0';
}

void dump_audio_base64(const uint8_t *data, size_t len)
{
    if (!kDumpCapturedAudio || len == 0) {
        return;
    }
    const size_t b64_len = 4 * ((len + 2) / 3);
    char *b64 = static_cast<char *>(malloc(b64_len + 1));
    if (b64 == nullptr) {
        ESP_LOGW(kTag, "audio dump: no memory for base64 (%u bytes)",
                 static_cast<unsigned>(b64_len));
        return;
    }
    base64_encode_local(b64, data, len);
    // 384 bytes per line -> 512 base64 chars, safely under the log
    // line limit; the UART VFS blocks when its ring buffer is full, so
    // the monitor side provides natural flow control.
    constexpr size_t kChunk = 384;
    size_t chunk_idx = 0;
    for (size_t off = 0; off < b64_len; off += kChunk, ++chunk_idx) {
        const size_t n = (b64_len - off) < kChunk ? (b64_len - off)
                                                  : kChunk;
        char line[kChunk + 1];
        memcpy(line, b64 + off, n);
        line[n] = '\0';
        ESP_LOGI("mic_dump", "%s", line);
        // Yield to the idle task every ~8 KB: without this the main
        // task starves IDLE0 for the whole ~20 s dump and the task
        // watchdog aborts the device (observed 2026-12-21: two
        // consecutive WDT resets during the dump).
        if ((chunk_idx % 21) == 20) {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }
    free(b64);
}

// Level statistics for a raw 16-bit mono PCM buffer: RMS, peak and the
// count of samples at full scale. A healthy speaking voice sits around
// -20 dBFS RMS (≈ 3000 of 32767); constant full-scale peaks mean the
// mic/analog path clips.
void log_audio_stats(const char *tag, const uint8_t *pcm, size_t len)
{
    const size_t n = len / sizeof(int16_t);
    if (n == 0) {
        return;
    }
    const int16_t *s = reinterpret_cast<const int16_t *>(pcm);
    int64_t sum_sq = 0;
    int32_t peak = 0;
    size_t clipped = 0;
    for (size_t i = 0; i < n; ++i) {
        const int32_t v = s[i];
        const int32_t av = v < 0 ? -v : v;
        if (av > peak) {
            peak = av;
        }
        if (av >= 32700) {
            clipped++;
        }
        sum_sq += static_cast<int64_t>(v) * v;
    }
    const double rms = sqrt(static_cast<double>(sum_sq) / n);
    ESP_LOGI(tag, "audio stats: %u samples (%.2f s), rms=%.0f, peak=%d, "
                  "clipped=%u",
             static_cast<unsigned>(n),
             static_cast<double>(len) / 32000.0, rms,
             static_cast<int>(peak), static_cast<unsigned>(clipped));
}

// Network budgets: the STT service transcribes quickly, but the LLM
// completion can take a while — and must never be mistaken for a hung
// connection by the 15 s default.
constexpr int kSttTimeoutMs = 30000;
constexpr int kLlmTimeoutMs = 120000;

// System prompt for the voice view. Short German answers: the e-ink
// screen is the output channel, and the transcription may contain
// errors the LLM should silently correct. The two device actions are a
// bounded vocabulary (see ai_execute_actions below): the model signals
// them by embedding a JSON object in its answer, which the firmware
// executes and then replaces the screen with the resulting data page.
constexpr char kAiSystemPrompt[] =
    "Du bist der Sprachassistent eines Küchen-Terminals. Der Nutzer "
    "spricht per Mikrofon; dir wird die Transkription gezeigt, die "
    "Fehler enthalten kann. Antworte auf Deutsch in höchstens drei "
    "kurzen Sätzen. "
    "Du kannst zwei Geräte-Aktionen auslösen. Wenn der Nutzer etwas "
    "hinzufügen oder bestellen möchte, antworte NUR mit genau einer "
    "JSON-Zeile ohne weiteren Text: "
    "{\"action\":\"add_to_list\",\"name\":\"Brot\",\"quantity\":2} — "
    "name ist der Artikel, quantity ist optional (Standard 1). "
    "Wenn der Nutzer fragt, ob oder wo etwas auf Vorrat ist, antworte "
    "NUR mit: {\"action\":\"search_inventory\",\"name\":\"Brot\"} — "
    "name ist der Suchbegriff. "
    "Bei diesen zwei Aktionen zeigt der Bildschirm die Einkaufsliste "
    "bzw. das Inventar mit markierter Zeile; dein Text wird dann nicht "
    "angezeigt. Alle sonstigen Fragen: kurze Textantwort ohne JSON.";

// Response budget for the screen: the wrapped view fits roughly 20 lines
// at scale 2; cut longer answers at a UTF-8 character boundary.
constexpr size_t kResponseScreenBytes = 700;

// Escapes a string for use inside a JSON string value: quotes,
// backslashes and control characters. Raw UTF-8 passes through (valid
// JSON). Writes at most out_size-1 characters plus NUL.
void json_escape_into(const char *src, char *out, size_t out_size)
{
    size_t e = 0;
    for (const char *p = src; *p != '\0' && e + 2 < out_size; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c == '"' || c == '\\') {
            out[e++] = '\\';
            out[e++] = static_cast<char>(c);
        } else if (c < 0x20) {
            switch (c) {
            case '\n': out[e++] = '\\'; out[e++] = 'n'; break;
            case '\r': out[e++] = '\\'; out[e++] = 'r'; break;
            case '\t': out[e++] = '\\'; out[e++] = 't'; break;
            default:
                e += static_cast<size_t>(
                    std::snprintf(out + e, out_size - e, "\\u%04x", c));
                break;
            }
        } else {
            out[e++] = static_cast<char>(c);
        }
    }
    out[e] = '\0';
}

// Strips leading and trailing ASCII whitespace in place.
void trim_ascii_space(char *s)
{
    size_t n = strlen(s);
    size_t start = 0;
    while (start < n && (s[start] == ' ' || s[start] == '\t' ||
                         s[start] == '\n' || s[start] == '\r')) {
        ++start;
    }
    while (n > start && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                         s[n - 1] == '\n' || s[n - 1] == '\r')) {
        --n;
    }
    if (start > 0) {
        memmove(s, s + start, n - start);
    }
    s[n - start] = '\0';
}

// Writes a canonical 44-byte RIFF/WAVE header (PCM, mono, 16 kHz,
// 16-bit) at the front of buf; the PCM samples follow at buf + 44.
void write_wav_header(uint8_t *buf, size_t pcm_len)
{
    auto put_u16 = [](uint8_t *p, uint32_t v) {
        p[0] = v & 0xFF;
        p[1] = (v >> 8) & 0xFF;
    };
    auto put_u32 = [](uint8_t *p, uint32_t v) {
        p[0] = v & 0xFF;
        p[1] = (v >> 8) & 0xFF;
        p[2] = (v >> 16) & 0xFF;
        p[3] = (v >> 24) & 0xFF;
    };
    memcpy(buf, "RIFF", 4);
    put_u32(buf + 4, static_cast<uint32_t>(36 + pcm_len));
    memcpy(buf + 8, "WAVE", 4);
    memcpy(buf + 12, "fmt ", 4);
    put_u32(buf + 16, 16);       // fmt chunk size
    put_u16(buf + 20, 1);        // PCM format
    put_u16(buf + 22, 1);        // mono
    put_u32(buf + 24, 16000);    // sample rate
    put_u32(buf + 28, 32000);    // byte rate
    put_u16(buf + 32, 2);        // block align
    put_u16(buf + 34, 16);       // bits per sample
    memcpy(buf + 36, "data", 4);
    put_u32(buf + 40, static_cast<uint32_t>(pcm_len));
}

// Truncates s to at most max_bytes, backing up to a UTF-8 character
// boundary (never splitting a multi-byte sequence) and appending an
// ellipsis when something was cut.
void truncate_utf8(char *s, size_t max_bytes)
{
    const size_t len = strlen(s);
    if (len <= max_bytes) {
        return;
    }
    size_t cut = max_bytes - 3;  // room for the ellipsis
    while (cut > 0 &&
           (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) {
        --cut;  // skip UTF-8 continuation bytes
    }
    s[cut] = '\0';
    memcpy(s + cut, "…", 4);  // U+2026 HORIZONTAL ELLIPSIS
}

// Rolling conversation history so follow-up questions see previous
// turns: six messages (three user/assistant exchanges), oldest turns
// fall off the front. RAM-resident only — deep sleep and reboots start
// a fresh conversation, which is the desired behavior for a kitchen
// terminal that sleeps after 10 idle minutes.
constexpr size_t kHistoryMaxMessages = 6;
constexpr size_t kHistoryMsgBytes = 512;
struct AiHistoryMsg {
    char role[12];
    char content[kHistoryMsgBytes];
};
AiHistoryMsg s_ai_history[kHistoryMaxMessages];
size_t s_ai_history_count = 0;

// Appends formatted text at offset `off` in buf, never writing past
// cap - 1 bytes so the buffer stays NUL-terminated. Returns the new
// logical offset, clamped to the usable size.
size_t append_clamped(char *buf, size_t off, size_t cap,
                      const char *fmt, ...)
{
    if (off + 1 >= cap) {
        return off;
    }
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf + off, cap - off, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return off;
    }
    const size_t next = off + static_cast<size_t>(n);
    return next > cap - 1 ? cap - 1 : next;
}

// Records one conversation turn; when the buffer is full the oldest
// message is dropped and everything shifts down by one.
void ai_history_append(const char *role, const char *content)
{
    if (s_ai_history_count == kHistoryMaxMessages) {
        memmove(s_ai_history, s_ai_history + 1,
                (kHistoryMaxMessages - 1) * sizeof(s_ai_history[0]));
        s_ai_history_count = kHistoryMaxMessages - 1;
    }
    AiHistoryMsg &msg = s_ai_history[s_ai_history_count];
    strncpy(msg.role, role, sizeof(msg.role) - 1);
    msg.role[sizeof(msg.role) - 1] = '\0';
    strncpy(msg.content, content, kHistoryMsgBytes - 1);
    msg.content[kHistoryMsgBytes - 1] = '\0';
    truncate_utf8(msg.content, kHistoryMsgBytes);
    ++s_ai_history_count;
}

// Static buffers for the round trip: the escaped user message and the LLM
// request body run into kilobytes; keep them out of the task stack.
char s_ai_user_msg[AiVoiceData::kMaxTranscription * 3 + 64];
char s_ai_llm_body[AiVoiceData::kMaxTranscription * 3 *
                       (kHistoryMaxMessages + 1) + 2048];
char s_ai_stt_text[AiVoiceData::kMaxTranscription];
char s_ai_llm_content[AiVoiceData::kMaxResponse * 2];
char s_ai_hist_esc[kHistoryMsgBytes * 3 + 8];
// The system prompt embeds JSON examples with literal quote characters;
// it must be escaped before it goes into the request body (worst case
// doubles every quote character).
char s_ai_prompt_esc[sizeof(kAiSystemPrompt) * 2];

// ---------------------------------------------------------------------------
// Voice action vocabulary (the "on-device tools" contract).
//
// The LLM triggers bounded actions by embedding JSON objects in its
// answer; ai_execute_actions() scans the answer for top-level objects
// (string-aware brace matching) and dispatches on the "action" field.
// Unknown actions are logged and ignored — a malformed contract degrades
// to plain text on the AiVoice page. Current vocabulary:
//
//   {"action":"add_to_list","name":"Brot","quantity":2}
//       -> POST the item to Koffan, navigate to the shopping list
//          (scrolled to the new row). quantity optional, default 1.
//   {"action":"search_inventory","name":"Brot"}
//       -> search Homebox for the term, open the matching Küche
//          container, invert the matching rows, navigate to the item
//          view scrolled to the first match.
//
// Navigation is a plain state.current_page write; the app layer notices
// the change after ai_voice_process() returns and fetches/positions the
// target page like any other page entry.
// ---------------------------------------------------------------------------

// Upper bound on action objects honoured per response, so a runaway or
// prompt-injected answer cannot loop the network for minutes.
constexpr int kMaxActionsPerResponse = 8;

struct AiActionOutcome {
    bool any_action = false;      // at least one action object was parsed
    bool navigated = false;       // state.current_page was set to a page
    bool list_added = false;      // at least one add_to_list succeeded
    bool searched = false;        // search_inventory action was executed
    bool inventory_found = false; // search_inventory found a match
};

// Percent-encode a URL path/query component (RFC 3986 unreserved chars
// pass through; everything else becomes %XX — UTF-8 bytes included, so
// umlauts survive into the Homebox ?q= filter).
void url_encode_component(const char *src, char *out, size_t out_size)
{
    size_t o = 0;
    for (const char *p = src; *p != '\0' && o + 4 < out_size; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        const bool unreserved =
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~';
        if (unreserved) {
            out[o++] = static_cast<char>(c);
        } else {
            o += static_cast<size_t>(
                std::snprintf(out + o, out_size - o, "%%%02X", c));
        }
    }
    out[o] = '\0';
}

// Return a pointer to the '}' closing the JSON object that starts at s,
// or nullptr when the object is truncated. String-aware: braces inside
// string literals do not count.
const char *find_json_object_end(const char *s)
{
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (const char *p = s; *p != '\0'; ++p) {
        if (escaped) {
            escaped = false;
            continue;
        }
        if (in_string && *p == '\\') {
            escaped = true;
            continue;
        }
        if (*p == '"') {
            in_string = !in_string;
            continue;
        }
        if (in_string) {
            continue;
        }
        if (*p == '{') {
            ++depth;
        } else if (*p == '}' && --depth == 0) {
            return p;
        }
    }
    return nullptr;
}

// Extract the "parent" object's id from one entity of the Homebox ?q=
// search response. The entity's own id/name come first in the
// serialization order, so the parent object is found by locating the
// "parent" key and scanning for its "id" from there. Returns false for
// parent:null (unassigned) or a missing parent.
bool extract_parent_id(const char *start, const char *end,
                       char *out, size_t out_size)
{
    for (const char *p = start; p != nullptr && p < end;) {
        p = strstr(p, "\"parent\"");
        if (p == nullptr || p >= end) {
            return false;
        }
        p += strlen("\"parent\"");
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' ||
                           *p == '\r' || *p == ':')) {
            ++p;
        }
        if (p < end && *p == '{') {
            // The parent object's own "id" is the first one in there.
            if (extract_string_field(p, end, "id", out, out_size)) {
                return true;
            }
        }
        // parent was null or lacked an id: keep looking (an entity should
        // only carry one "parent" key, but stay defensive).
        p = (p < end) ? p + 1 : end;
    }
    return false;
}

// Case-insensitive (ASCII) substring test. UTF-8 bytes >= 0x80 compare
// byte-equal under tolower in the C locale, so umlauts match themselves.
bool contains_ci(const char *haystack, const char *needle)
{
    if (needle == nullptr || needle[0] == '\0') {
        return true;
    }
    for (const char *h = haystack; h != nullptr && *h != '\0'; ++h) {
        const char *a = h;
        const char *b = needle;
        while (*a != '\0' && *b != '\0' &&
               std::tolower(static_cast<unsigned char>(*a)) ==
                   std::tolower(static_cast<unsigned char>(*b))) {
            ++a;
            ++b;
        }
        if (*b == '\0') {
            return true;
        }
    }
    return false;
}

// Does a voice-spoken item name match a shopping-list row name? A
// case-insensitive exact match always counts; substring containment in
// either direction only counts when the shorter name is at least 4
// characters long ("Honig" matches "Honig hell", but "Ei" does not match
// every "Eier"-style row).
bool shopping_name_matches(const char *voice, const char *listed)
{
    if (voice == nullptr || listed == nullptr) {
        return false;
    }
    if (!contains_ci(voice, listed) && !contains_ci(listed, voice)) {
        return false;
    }
    const size_t voice_len = std::strlen(voice);
    const size_t listed_len = std::strlen(listed);
    if (voice_len == listed_len) {
        return true;  // equal length + one contains the other: exact match
    }
    const size_t shorter = voice_len < listed_len ? voice_len : listed_len;
    return shorter >= 4;
}

// Server-side stock search shared by the search_inventory and the
// add_to_list actions: query Homebox (the ?q= filter matches name AND
// description, verified 2026-12-21), keep the entities whose parent is
// one of the kitchen containers, collect their ids into
// state.homebox.search_ids (the item view inverts exactly those rows),
// then open the first matching container and scroll its first match to
// the middle of the window. Returns the number of matched entities: 0
// when the kitchen stocks none, -1 when the search or the item fetch
// failed (state rolled back to a coherent view in that case).
static int homebox_search_kitchen_stock(AppState &state, const char *term)
{
    update_homebox_overview(state);
    HomeboxData &hb = state.homebox;
    hb.search_id_count = 0;  // every action collects a fresh match set
    if (!hb.valid || hb.container_count == 0 || term == nullptr ||
        term[0] == '\0') {
        return -1;
    }
    char encoded[512];
    url_encode_component(term, encoded, sizeof(encoded));
    char url[640];
    std::snprintf(url, sizeof(url), "%s/api/v1/entities?q=%s",
                  HOMEBOX_BASE_URL_MACRO, encoded);
    HttpResult result = {};
    const esp_err_t err =
        http_get_json(url, HOMEBOX_TOKEN_MACRO, s_homebox_body,
                      sizeof(s_homebox_body));
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "kitchen stock search failed: %s",
                 esp_err_to_name(err));
        if (result.body != nullptr) {
            free(result.body);
        }
        return -1;
    }

    // Keep only the entities sitting in a kitchen container; the first
    // matching container is the one that gets opened. Ids from other
    // kitchen containers are collected too (harmless — the item view
    // only highlights rows it actually shows).
    int match_container = -1;
    int match_count = 0;
    auto visit_entity = [&](const char *start, const char *end) {
        char parent_id[40];
        if (!extract_parent_id(start, end, parent_id, sizeof(parent_id))) {
            return true;  // unassigned or parentless: not kitchen stock
        }
        for (int c = 0; c < hb.container_count; ++c) {
            if (strcmp(hb.containers[c].id, parent_id) != 0) {
                continue;
            }
            if (match_container < 0) {
                match_container = c;
            }
            ++match_count;
            if (hb.search_id_count < HomeboxData::kMaxSearchIds) {
                char own_id[40];
                if (extract_string_field(start, end, "id", own_id,
                                         sizeof(own_id))) {
                    std::snprintf(hb.search_ids[hb.search_id_count],
                                  sizeof(hb.search_ids[0]), "%s", own_id);
                    ++hb.search_id_count;
                }
            }
            return true;
        }
        return true;
    };
    walk_json_array(s_homebox_body, "\"items\"", visit_entity);
    if (match_container < 0) {
        return 0;
    }

    // Open the container; the highlight follows the collected ids, and
    // the first match lands roughly in the middle of the window.
    hb.selected_container = match_container;
    const esp_err_t items_err = update_homebox_items(state);
    if (items_err != ESP_OK) {
        ESP_LOGW(kTag, "kitchen stock search: item fetch failed: %s",
                 esp_err_to_name(items_err));
        hb.search_id_count = 0;
        hb.selected_container = -1;
        return -1;
    }
    int first_match = -1;
    for (int i = 0; i < hb.item_count && first_match < 0; ++i) {
        for (int k = 0; k < hb.search_id_count; ++k) {
            if (strcmp(hb.items[i].id, hb.search_ids[k]) == 0) {
                first_match = i;
                break;
            }
        }
    }
    if (first_match < 0) {
        // Should not happen — the ids came from this very container.
        // Roll back rather than show an unexplained, unhighlighted view.
        ESP_LOGW(kTag,
                 "kitchen stock search: matched ids not in the fetched list");
        hb.search_id_count = 0;
        hb.selected_container = -1;
        return -1;
    }
    const int visible = homebox_visible_rows();
    int scroll = first_match - visible / 2;
    const int max_scroll =
        hb.item_count > visible ? hb.item_count - visible : 0;
    if (scroll > max_scroll) {
        scroll = max_scroll;
    }
    if (scroll < 0) {
        scroll = 0;
    }
    hb.item_scroll = scroll;
    ESP_LOGI(kTag,
             "kitchen stock search '%s': container '%s', %d match(es), "
             "first row %d of %d",
             term, hb.containers[match_container].name, match_count,
             first_match, hb.item_count);
    return match_count;
}

}  // namespace

// The Koffan side of a voice-driven add (see app_data.h): dedupe against
// completed rows, else create. The caller decides where the screen goes.
// Defined at file scope (outside the anonymous namespace below/above) so
// app.cpp can call it from the stock sheet's Ja band.
bool ai_commit_list_add(AppState &state, const char *name, int quantity)
{
    char item_name[160];
    std::snprintf(item_name, sizeof(item_name), "%s", name);
    trim_ascii_space(item_name);
    if (item_name[0] == '\0') {
        ESP_LOGW(kTag, "list add without a name");
        return false;
    }
    int qty = 1;
    if (quantity > 0) {
        qty = quantity > 999 ? 999 : quantity;
    }

    // Fetch the current list (sorted unticked-first) so completed rows
    // can be deduped against.
    update_shopping_list(state);

    bool unchecked_existing = false;
    if (state.shopping_list.valid) {
        for (int i = 0; i < state.shopping_list.count &&
                      !unchecked_existing; ++i) {
            const ShoppingItem &item = state.shopping_list.items[i];
            if (item.completed &&
                shopping_name_matches(item_name, item.name)) {
                if (koffan_toggle_item(item.id) == ESP_OK) {
                    unchecked_existing = true;
                    ESP_LOGI(kTag,
                             "list add: '%s' matches completed row "
                             "%d — unchecked instead of duplicating",
                             item_name, item.id);
                } else {
                    ESP_LOGW(kTag,
                             "list add: toggling row %d failed, "
                             "falling back to create",
                             item.id);
                }
            }
        }
    }
    if (unchecked_existing) {
        return true;
    }
    if (koffan_create_item(item_name, qty) == ESP_OK) {
        ESP_LOGI(kTag, "list add: '%s' x%d created", item_name, qty);
        return true;
    }
    ESP_LOGW(kTag, "list add: Koffan create failed for '%s'", item_name);
    return false;
}

namespace {

// The add_to_list action. First checks the kitchen inventory: when the
// article is already stocked, the Homebox item view opens exactly like a
// search_inventory call (matched rows highlighted) with a Ja/Nein sheet
// asking whether to put it on the shopping list anyway — the Koffan add
// happens only on the Ja band. When the kitchen does not stock it (or
// the check failed), the item goes straight onto the list, deduped
// against completed rows (a match is unchecked, never duplicated). No
// banner: the highlighted inventory view is the reminder.
void ai_action_add_to_list(AppState &state, const char *name,
                           long quantity, AiActionOutcome &outcome)
{
    outcome.any_action = true;
    char item_name[160];
    std::snprintf(item_name, sizeof(item_name), "%s", name);
    trim_ascii_space(item_name);
    if (item_name[0] == '\0') {
        ESP_LOGW(kTag, "add_to_list action without a name");
        return;
    }
    int qty = 1;
    if (quantity > 0) {
        qty = quantity > 999 ? 999 : static_cast<int>(quantity);
    }

    const int in_stock = homebox_search_kitchen_stock(state, item_name);
    if (in_stock > 0) {
        // Stocked: show the highlighted inventory plus the question
        // sheet; the Koffan add waits for the Ja band (handle_tap in
        // app.cpp commits it).
        HomeboxData &hb = state.homebox;
        hb.overlay_open = false;
        hb.stock_confirm_open = true;
        std::snprintf(hb.stock_confirm_name,
                      sizeof(hb.stock_confirm_name), "%s", item_name);
        hb.stock_confirm_qty = qty;
        state.current_page = PageId::Homebox;
        outcome.navigated = true;
        return;
    }
    if (in_stock < 0) {
        ESP_LOGW(kTag,
                 "add_to_list: kitchen check unavailable for '%s'; "
                 "adding without the reminder",
                 item_name);
    }

    // Not stocked (or the check failed): commit straight away.
    if (!ai_commit_list_add(state, item_name, qty)) {
        return;  // nothing happened; the fallback message covers the screen
    }
    outcome.list_added = true;
    state.current_page = PageId::ShoppingList;
    outcome.navigated = true;
}

// The search_inventory action ("do we have that?"): query Homebox for
// the term and open the matching kitchen container with the matched rows
// highlighted. The highlight predicate is entity-id membership (the
// server's q filter matches name AND description, so a name test would
// reject legitimate hits like a crispbread whose description says
// "Knäckebrot"); the shared search helper collects the ids, opens the
// container, scrolls to the first match, and rolls back when nothing
// really matched.
void ai_action_search_inventory(AppState &state, const char *term,
                                AiActionOutcome &outcome)
{
    outcome.any_action = true;
    outcome.searched = true;
    char query[64];
    std::snprintf(query, sizeof(query), "%s", term);
    trim_ascii_space(query);
    if (query[0] == '\0') {
        ESP_LOGW(kTag, "search_inventory action without a name");
        return;
    }
    const int matches = homebox_search_kitchen_stock(state, query);
    if (matches <= 0) {
        ESP_LOGI(kTag, "search_inventory: '%s' — %d match(es) in the kitchen",
                 query, matches);
        return;
    }
    state.current_page = PageId::Homebox;
    outcome.navigated = true;
    outcome.inventory_found = true;
}

// Scan the LLM answer for action objects and execute them. Malformed or
// unknown objects are logged and skipped; the answer still renders as
// plain text when nothing navigates away.
AiActionOutcome ai_execute_actions(AppState &state, const char *content)
{
    AiActionOutcome outcome;
    if (content == nullptr) {
        return outcome;
    }
    const char *p = content;
    for (int n = 0; n < kMaxActionsPerResponse; ++n) {
        p = strchr(p, '{');
        if (p == nullptr) {
            break;
        }
        const char *end = find_json_object_end(p);
        if (end == nullptr) {
            break;  // truncated JSON: stop scanning
        }
        char action[32];
        char name[160];
        action[0] = '\0';
        name[0] = '\0';
        long quantity = 0;
        const bool has_action =
            extract_string_field(p, end, "action", action, sizeof(action));
        extract_string_field(p, end, "name", name, sizeof(name));
        extract_int_field(p, end, "quantity", quantity);
        if (has_action && strcmp(action, "add_to_list") == 0) {
            ai_action_add_to_list(state, name, quantity, outcome);
        } else if (has_action && strcmp(action, "search_inventory") == 0) {
            ai_action_search_inventory(state, name, outcome);
        } else {
            ESP_LOGW(kTag, "ignoring unknown voice action '%s'",
                     has_action ? action : "(malformed object)");
        }
        p = end + 1;
    }
    return outcome;
}

}  // namespace

void ai_voice_history_clear()
{
    const size_t dropped = s_ai_history_count;
    s_ai_history_count = 0;
    if (dropped > 0) {
        ESP_LOGI(kTag, "AI conversation history cleared (%u message(s))",
                 static_cast<unsigned>(dropped));
    }
}

esp_err_t ai_voice_process(AppState &state, uint8_t *pcm, size_t pcm_len,
                           AiAbortCallback abort_cb, void *abort_ctx)
{
    AiVoiceData &ai = state.ai_voice;
    ai.transcription[0] = '\0';
    ai.response[0] = '\0';
    ai.error = ESP_OK;

    // The caller stops the mic capture and transfers ownership of the PCM
    // buffer here; this function frees it exactly once, on every path
    // including aborts. The abort poll reports a cancelled or superseded
    // session: unwind without touching the UI state — the app layer has
    // already restored the previous view on the main task.
    const auto aborted = [abort_cb, abort_ctx]() {
        return abort_cb != nullptr && abort_cb(abort_ctx);
    };
    if (aborted()) {
        free(pcm);
        return ESP_ERR_INVALID_STATE;
    }

    // 1. Serialize concurrent round trips (shared static buffers + history).
    //    A cancelled session must not queue behind a live one: poll the
    //    abort before taking the mutex and again after acquiring it.
    std::lock_guard<std::mutex> serial(s_ai_mutex);
    if (aborted()) {
        free(pcm);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ESP_OK;
    ESP_LOGI(kTag, "captured %u bytes (%.1f s of audio)",
             static_cast<unsigned>(pcm_len),
             static_cast<double>(pcm_len) / 32000.0);

    // 2. Wrap the PCM in a WAV header for the STT upload.
    const size_t wav_len = 44 + pcm_len;
    uint8_t *wav = static_cast<uint8_t *>(
        heap_caps_malloc(wav_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (wav == nullptr) {
        wav = static_cast<uint8_t *>(malloc(wav_len));
    }
    if (wav == nullptr) {
        free(pcm);
        ai.status = AiVoiceStatus::Error;
        ai.error = ESP_ERR_NO_MEM;
        return ai.error;
    }
    write_wav_header(wav, pcm_len);
    memcpy(wav + 44, pcm, pcm_len);
    log_audio_stats(kTag, pcm, pcm_len);
    dump_audio_base64(wav, wav_len);
    free(pcm);

    // 3. Speech-to-text. The service is an OpenAI-compatible
    //    /v1/audio/transcriptions endpoint (multipart form upload).
    const char *fields[] = {"model=whisper", "language=" STT_LANGUAGE_MACRO};
    HttpResult stt = {};
    err = http_post_multipart(STT_BASE_URL_MACRO "/audio/transcriptions",
                              STT_API_KEY_MACRO, fields,
                              sizeof(fields) / sizeof(fields[0]),
                              "file", "audio.wav", "audio/wav",
                              wav, wav_len, kSttTimeoutMs, &stt);
    free(wav);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "STT upload failed: %s", esp_err_to_name(err));
        if (stt.body != nullptr) free(stt.body);
        ai.status = AiVoiceStatus::Error;
        ai.error = err;
        return err;
    }

    s_ai_stt_text[0] = '\0';
    const bool have_text =
        stt.body != nullptr &&
        extract_string_field(reinterpret_cast<const char *>(stt.body),
                             reinterpret_cast<const char *>(stt.body) +
                                 stt.size,
                             "text", s_ai_stt_text,
                             sizeof(s_ai_stt_text));
    free(stt.body);
    if (!have_text) {
        ESP_LOGE(kTag, "STT response carried no text field");
        ai.status = AiVoiceStatus::Error;
        ai.error = ESP_ERR_INVALID_RESPONSE;
        return ai.error;
    }
    trim_ascii_space(s_ai_stt_text);
    strncpy(ai.transcription, s_ai_stt_text,
            AiVoiceData::kMaxTranscription - 1);
    ESP_LOGI(kTag, "transcribed: %s", ai.transcription);

    if (ai.transcription[0] == '\0') {
        // Whisper answered with empty text: nothing intelligible heard.
        ai.status = AiVoiceStatus::Error;
        ai.error = ESP_ERR_INVALID_RESPONSE;
        return ai.error;
    }

    // Cancelled while the transcription was in flight: drop the request
    // before the (potentially minutes-long) LLM call even starts.
    if (aborted()) {
        return ESP_ERR_INVALID_STATE;
    }

    // 4. LLM completion. Send [system, ...history, user] so follow-up
    //    questions carry the previous turns. The model tag must match the
    //    one already resident on the server so Ollama reuses it instead of
    //    loading a second copy (see References/Ollama API in the vault).
    json_escape_into(ai.transcription, s_ai_user_msg,
                     sizeof(s_ai_user_msg));
    // The system prompt embeds JSON examples with literal quote
    // characters: escape it before splicing it into the request body.
    json_escape_into(kAiSystemPrompt, s_ai_prompt_esc,
                     sizeof(s_ai_prompt_esc));
    size_t off = 0;
    off = append_clamped(s_ai_llm_body, off, sizeof(s_ai_llm_body),
                         "{\"model\":\"%s\",\"stream\":false,"
                         "\"messages\":[",
                         OLLAMA_MODEL_MACRO);
    off = append_clamped(s_ai_llm_body, off, sizeof(s_ai_llm_body),
                         "{\"role\":\"system\",\"content\":\"%s\"},",
                         s_ai_prompt_esc);
    for (size_t i = 0; i < s_ai_history_count; ++i) {
        json_escape_into(s_ai_history[i].content, s_ai_hist_esc,
                         sizeof(s_ai_hist_esc));
        off = append_clamped(s_ai_llm_body, off, sizeof(s_ai_llm_body),
                             "{\"role\":\"%s\",\"content\":\"%s\"},",
                             s_ai_history[i].role, s_ai_hist_esc);
    }
    off = append_clamped(s_ai_llm_body, off, sizeof(s_ai_llm_body),
                         "{\"role\":\"user\",\"content\":\"%s\"}]}",
                         s_ai_user_msg);
    ESP_LOGI(kTag, "llm request: %u history message(s), body %u bytes",
             static_cast<unsigned>(s_ai_history_count),
             static_cast<unsigned>(off));

    HttpResult llm = {};
    err = http_post_timeout(OLLAMA_BASE_URL_MACRO "/api/chat",
                            /*bearer_token=*/nullptr, s_ai_llm_body,
                            kLlmTimeoutMs, &llm);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "LLM request failed: %s", esp_err_to_name(err));
        if (llm.body != nullptr) free(llm.body);
        ai.status = AiVoiceStatus::Error;
        ai.error = err;
        return err;
    }

    // 5. Pull the assistant message out of the /api/chat response.
    s_ai_llm_content[0] = '\0';
    const bool have_content =
        llm.body != nullptr &&
        extract_string_field(reinterpret_cast<const char *>(llm.body),
                             reinterpret_cast<const char *>(llm.body) +
                                 llm.size,
                             "content", s_ai_llm_content,
                             sizeof(s_ai_llm_content));
    free(llm.body);
    if (!have_content || s_ai_llm_content[0] == '\0') {
        ESP_LOGE(kTag, "LLM response carried no message content");
        ai.status = AiVoiceStatus::Error;
        ai.error = ESP_ERR_INVALID_RESPONSE;
        return ai.error;
    }

    strncpy(ai.response, s_ai_llm_content, AiVoiceData::kMaxResponse - 1);
    truncate_utf8(ai.response, kResponseScreenBytes);

    // 6. Remember this turn so follow-up questions carry the context.
    //    Action answers go into the history as-is: the JSON line doubles
    //    as a pattern example for the next turns.
    ai_history_append("user", ai.transcription);
    ai_history_append("assistant", s_ai_llm_content);
    ESP_LOGI(kTag, "history now holds %u message(s)",
              static_cast<unsigned>(s_ai_history_count));

    // 7. Execute any embedded device actions (bounded vocabulary). An
    //    action may set state.current_page to a data page; the app layer
    //    notices the change once this function returns. When an action was
    //    requested but nothing navigated (search miss, API failure), the
    //    raw JSON would be an ugly screen answer — swap in a German note.
    //    A cancelled session stops here: navigating away from the restored
    //    view would fight the app layer's cancel handling.
    if (aborted()) {
        return ESP_ERR_INVALID_STATE;
    }
    const AiActionOutcome actions =
        ai_execute_actions(state, s_ai_llm_content);
    if (actions.any_action && !actions.navigated) {
        if (actions.searched && !actions.inventory_found) {
            std::snprintf(ai.response, sizeof(ai.response),
                          "Nichts im Inventar gefunden.");
        } else {
            std::snprintf(ai.response, sizeof(ai.response),
                          "Aktion fehlgeschlagen — bitte erneut versuchen.");
        }
        ai.status = AiVoiceStatus::Ready;
        return ESP_OK;
    }

    ai.status = AiVoiceStatus::Ready;
    ESP_LOGI(kTag, "AI response ready (%u bytes)",
             static_cast<unsigned>(strlen(ai.response)));
    return ESP_OK;
}