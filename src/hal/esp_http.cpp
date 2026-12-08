#include "hal/esp_http.h"

#if defined(ESP_PLATFORM)

#include <Arduino.h>
#include <NetworkClientSecure.h>
#include <esp_random.h>
#include <esp_task_wdt.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "certs/root_ca.h"

namespace amtis {
namespace {

constexpr uint32_t kIoTimeoutMs = 8000u;
constexpr uint32_t kWriteTimeoutMs = 120000u;
constexpr size_t kMaxHostLen = 128u;
constexpr size_t kMaxPathLen = 192u;
constexpr size_t kMaxResponseBytes = 1024u * 1024u;
constexpr size_t kRequestCap = 1024u;
constexpr size_t kReadLineCap = 192u;
constexpr size_t kStreamChunkCap = 1024u;

struct UrlParts {
    char host[kMaxHostLen];
    uint16_t port;
    char path[kMaxPathLen];
};

bool is_host_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '.' || c == '-' || c == '_';
}

bool parse_https_url(const char* url, UrlParts& out) noexcept {
    if (url == nullptr) {
        return false;
    }
    constexpr char kScheme[] = "https://";
    if (std::strncmp(url, kScheme, sizeof(kScheme) - 1u) != 0) {
        return false;
    }

    const char* p = url + (sizeof(kScheme) - 1u);
    const char* host_start = p;
    while (*p != '\0' && *p != ':' && *p != '/') {
        if (!is_host_char(*p)) {
            return false;
        }
        ++p;
    }
    const size_t host_len = static_cast<size_t>(p - host_start);
    if (host_len == 0u || host_len >= kMaxHostLen) {
        return false;
    }
    std::memcpy(out.host, host_start, host_len);
    out.host[host_len] = '\0';

    out.port = 443u;
    if (*p == ':') {
        ++p;
        if (*p < '0' || *p > '9') {
            return false;
        }
        uint32_t port = 0u;
        size_t digits = 0u;
        while (*p >= '0' && *p <= '9') {
            port = port * 10u + static_cast<uint32_t>(*p - '0');
            ++p;
            ++digits;
            if (digits > 5u || port > 65535u) {
                return false;
            }
        }
        if (port == 0u) {
            return false;
        }
        out.port = static_cast<uint16_t>(port);
    }

    if (*p == '\0') {
        out.path[0] = '/';
        out.path[1] = '\0';
        return true;
    }
    if (*p != '/') {
        return false;
    }
    const size_t path_len = std::strlen(p);
    if (path_len == 0u || path_len >= kMaxPathLen) {
        return false;
    }
    for (size_t i = 0u; i < path_len; ++i) {
        const unsigned char c = static_cast<unsigned char>(p[i]);
        if (c <= 0x20u || c == 0x7Fu) {
            return false;
        }
    }
    std::memcpy(out.path, p, path_len);
    out.path[path_len] = '\0';
    return true;
}

bool starts_with_ci(const char* s, size_t len, const char* prefix) noexcept {
    size_t i = 0u;
    while (prefix[i] != '\0') {
        if (i >= len) {
            return false;
        }
        char a = s[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        char b = prefix[i];
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
        ++i;
    }
    return true;
}

bool contains_ci(const char* s, size_t len, const char* needle) noexcept {
    const size_t nlen = std::strlen(needle);
    if (nlen == 0u || nlen > len) {
        return false;
    }
    for (size_t i = 0u; i + nlen <= len; ++i) {
        if (starts_with_ci(s + i, len - i, needle)) {
            return true;
        }
    }
    return false;
}

bool has_crlf(const char* s) noexcept {
    if (s == nullptr) {
        return false;
    }
    for (const char* p = s; *p != '\0'; ++p) {
        if (*p == '\r' || *p == '\n') {
            return true;
        }
    }
    return false;
}

bool equals_ci(const char* s, size_t len, const char* literal) noexcept {
    if (std::strlen(literal) != len) {
        return false;
    }
    return starts_with_ci(s, len, literal);
}

bool is_header_token(const char* name) noexcept {
    if (name[0] == '\0') {
        return false;
    }
    for (const char* p = name; *p != '\0'; ++p) {
        const char c = *p;
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9');
        if (!alnum && c != '-' && c != '_') {
            return false;
        }
    }
    return true;
}

bool is_reserved_header(const char* name) noexcept {
    const size_t len = std::strlen(name);
    return equals_ci(name, len, "host") || equals_ci(name, len, "content-length") ||
           equals_ci(name, len, "transfer-encoding") ||
           equals_ci(name, len, "connection") || equals_ci(name, len, "content-type") ||
           equals_ci(name, len, "expect");
}

bool append_fmt(char* buf, size_t cap, size_t& off, const char* fmt, ...) noexcept {
    if (off >= cap) {
        return false;
    }
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf + off, cap - off, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return false;
    }
    const size_t written = static_cast<size_t>(n);
    if (written >= cap - off) {
        return false;
    }
    off += written;
    return true;
}

bool write_all(NetworkClientSecure& io, const uint8_t* data, size_t len,
               uint32_t deadline_ms) noexcept {
    size_t off = 0u;
    while (off < len) {
        (void)esp_task_wdt_reset();
        if (static_cast<int32_t>(millis() - deadline_ms) >= 0) {
            return false;
        }
        const size_t n = io.write(data + off, len - off);
        if (n == 0u) {
            if (!io.connected()) {
                return false;
            }
            delay(1);
            continue;
        }
        off += n;
    }
    return true;
}

bool send_request(NetworkClientSecure& io, const UrlParts& url, size_t content_length,
                  const INetworkClient::Header* headers, size_t header_count) noexcept {
    char req[kRequestCap];
    size_t off = 0u;
    if (!append_fmt(req, sizeof(req), off, "POST %s HTTP/1.1\r\n", url.path)) {
        return false;
    }
    if (url.port == 443u) {
        if (!append_fmt(req, sizeof(req), off, "Host: %s\r\n", url.host)) {
            return false;
        }
    } else if (!append_fmt(req, sizeof(req), off, "Host: %s:%u\r\n", url.host,
                           static_cast<unsigned>(url.port))) {
        return false;
    }
    if (!append_fmt(req, sizeof(req), off,
                    "Content-Type: application/octet-stream\r\n"
                    "Content-Length: %llu\r\n"
                    "Connection: close\r\n",
                    static_cast<unsigned long long>(content_length))) {
        return false;
    }

    for (size_t i = 0u; i < header_count; ++i) {
        const char* name = headers[i].name;
        const char* value = headers[i].value;
        if (name == nullptr || value == nullptr || name[0] == '\0') {
            return false;
        }
        if (!is_header_token(name)) {
            return false;
        }
        if (has_crlf(name) || has_crlf(value)) {
            return false;
        }
        if (is_reserved_header(name)) {
            continue;
        }
        if (!append_fmt(req, sizeof(req), off, "%s: %s\r\n", name, value)) {
            return false;
        }
    }
    if (!append_fmt(req, sizeof(req), off, "\r\n")) {
        return false;
    }

    return write_all(io, reinterpret_cast<const uint8_t*>(req), off,
                     millis() + kWriteTimeoutMs);
}

struct HttpReader {
    NetworkClientSecure& io;
    uint8_t buf[256];
    size_t len;
    size_t pos;
    uint32_t deadline_ms;

    explicit HttpReader(NetworkClientSecure& stream) noexcept
        : io(stream), len(0u), pos(0u), deadline_ms(0u) {}

    void reset(uint32_t deadline) noexcept {
        len = 0u;
        pos = 0u;
        deadline_ms = deadline;
    }

    int next() noexcept {
        for (;;) {
            if (pos < len) {
                return buf[pos++];
            }
            if (static_cast<int32_t>(millis() - deadline_ms) >= 0) {
                return -1;
            }
            const int avail = io.available();
            if (avail > 0) {
                const int n = io.read(buf, sizeof(buf));
                if (n > 0) {
                    pos = 0u;
                    len = static_cast<size_t>(n);
                    continue;
                }
            } else if (!io.connected()) {
                return -1;
            }
            (void)esp_task_wdt_reset();
            delay(1);
        }
    }

    bool read_line(char* out, size_t cap, size_t& out_len) noexcept {
        size_t n = 0u;
        for (;;) {
            const int c = next();
            if (c < 0) {
                return false;
            }
            if (c == '\n') {
                if (n > 0u && out[n - 1u] == '\r') {
                    --n;
                }
                out_len = n;
                out[n < cap ? n : cap - 1u] = '\0';
                return true;
            }
            if (n + 1u < cap) {
                out[n] = static_cast<char>(c);
                ++n;
            }
        }
    }
};

struct StopGuard {
    NetworkClientSecure& io;
    explicit StopGuard(NetworkClientSecure& stream) noexcept : io(stream) {}
    ~StopGuard() noexcept { io.stop(); }
};

bool parse_status_code(const char* line, size_t len, int32_t& out) noexcept {
    if (!starts_with_ci(line, len, "HTTP/")) {
        return false;
    }
    size_t i = 4u;
    while (i < len && line[i] != ' ') {
        ++i;
    }
    while (i < len && line[i] == ' ') {
        ++i;
    }
    if (i + 3u > len) {
        return false;
    }
    int32_t code = 0;
    for (size_t k = 0u; k < 3u; ++k) {
        const char c = line[i + k];
        if (c < '0' || c > '9') {
            return false;
        }
        code = code * 10 + static_cast<int32_t>(c - '0');
    }
    out = code;
    return true;
}

struct ResponseMeta {
    int32_t status;
    bool chunked;
    bool has_content_length;
    size_t content_length;
};

bool parse_size_value(const char* val, size_t len, size_t& out) noexcept {
    size_t i = 0u;
    while (i < len && (val[i] == ' ' || val[i] == '\t')) {
        ++i;
    }
    if (i >= len) {
        return false;
    }
    size_t value = 0u;
    size_t digits = 0u;
    while (i < len && val[i] >= '0' && val[i] <= '9') {
        value = value * 10u + static_cast<size_t>(val[i] - '0');
        ++i;
        ++digits;
        if (value > kMaxResponseBytes) {
            return false;
        }
    }
    if (digits == 0u) {
        return false;
    }
    out = value;
    return true;
}

bool read_response_headers(HttpReader& reader, ResponseMeta& meta) noexcept {
    char line[kReadLineCap];
    for (size_t attempts = 0u; attempts < 5u; ++attempts) {
        size_t len = 0u;
        if (!reader.read_line(line, sizeof(line), len)) {
            return false;
        }
        if (len == 0u) {
            continue;
        }
        int32_t status = 0;
        if (!parse_status_code(line, len, status)) {
            return false;
        }

        meta.status = status;
        meta.chunked = false;
        meta.has_content_length = false;
        meta.content_length = 0u;
        bool te_present = false;

        for (;;) {
            if (!reader.read_line(line, sizeof(line), len)) {
                return false;
            }
            if (len == 0u) {
                break;
            }
            size_t colon = 0u;
            while (colon < len && line[colon] != ':') {
                ++colon;
            }
            if (colon >= len) {
                continue;
            }
            const size_t name_len = colon;
            const char* value = line + colon + 1u;
            size_t value_len = len - colon - 1u;
            if (equals_ci(line, name_len, "content-length")) {
                size_t parsed = 0u;
                if (!parse_size_value(value, value_len, parsed)) {
                    return false;
                }
                meta.has_content_length = true;
                meta.content_length = parsed;
            } else if (equals_ci(line, name_len, "transfer-encoding")) {
                te_present = true;
                meta.chunked = contains_ci(value, value_len, "chunked");
            }
        }

        if (te_present && meta.has_content_length) {
            return false;
        }
        if (te_present && !meta.chunked) {
            return false;
        }
        if (status >= 100 && status < 200) {
            continue;
        }
        return true;
    }
    return false;
}

bool read_fixed_body(HttpReader& reader, size_t count, uint8_t* dst, size_t cap,
                     size_t& copied, bool& overflow) noexcept {
    for (size_t i = 0u; i < count; ++i) {
        const int c = reader.next();
        if (c < 0) {
            return false;
        }
        if (copied < cap) {
            dst[copied] = static_cast<uint8_t>(c);
            ++copied;
        } else {
            overflow = true;
        }
    }
    return true;
}

bool parse_chunk_size(const char* line, size_t len, size_t& out) noexcept {
    size_t i = 0u;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) {
        ++i;
    }
    size_t value = 0u;
    size_t digits = 0u;
    for (; i < len; ++i) {
        const char c = line[i];
        uint32_t nibble = 0u;
        if (c >= '0' && c <= '9') {
            nibble = static_cast<uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            nibble = static_cast<uint32_t>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            nibble = static_cast<uint32_t>(c - 'A' + 10);
        } else {
            break;
        }
        if (value > (kMaxResponseBytes / 16u)) {
            return false;
        }
        value = value * 16u + static_cast<size_t>(nibble);
        ++digits;
    }
    if (digits == 0u || value > kMaxResponseBytes) {
        return false;
    }
    out = value;
    return true;
}

bool read_chunked_body(HttpReader& reader, uint8_t* dst, size_t cap, size_t& copied,
                       bool& overflow) noexcept {
    char line[kReadLineCap];
    size_t total = 0u;
    for (;;) {
        size_t len = 0u;
        if (!reader.read_line(line, sizeof(line), len)) {
            return false;
        }
        size_t chunk = 0u;
        if (!parse_chunk_size(line, len, chunk)) {
            return false;
        }
        if (chunk == 0u) {
            for (;;) {
                if (!reader.read_line(line, sizeof(line), len)) {
                    return false;
                }
                if (len == 0u) {
                    return true;
                }
            }
        }
        if (total > kMaxResponseBytes - chunk) {
            return false;
        }
        total += chunk;
        if (!read_fixed_body(reader, chunk, dst, cap, copied, overflow)) {
            return false;
        }
        const int cr = reader.next();
        const int lf = reader.next();
        if (cr != '\r' || lf != '\n') {
            return false;
        }
    }
}

bool read_until_close(HttpReader& reader, uint8_t* dst, size_t cap, size_t& copied,
                      bool& overflow) noexcept {
    size_t total = 0u;
    for (;;) {
        const int c = reader.next();
        if (c < 0) {
            return true;
        }
        if (total >= kMaxResponseBytes) {
            return false;
        }
        ++total;
        if (copied < cap) {
            dst[copied] = static_cast<uint8_t>(c);
            ++copied;
        } else {
            overflow = true;
        }
    }
}

bool receive_response(NetworkClientSecure& io, int32_t& out_status, uint8_t* resp_buf,
                      size_t resp_cap, size_t& out_resp_len) noexcept {
    const size_t cap = resp_buf != nullptr ? resp_cap : 0u;
    out_resp_len = 0u;

    HttpReader reader(io);
    reader.reset(millis() + kIoTimeoutMs);

    ResponseMeta meta;
    if (!read_response_headers(reader, meta)) {
        return false;
    }
    out_status = meta.status;

    size_t copied = 0u;
    bool overflow = false;
    bool ok = false;
    if (meta.chunked) {
        ok = read_chunked_body(reader, resp_buf, cap, copied, overflow);
    } else if (meta.has_content_length) {
        if (meta.content_length > kMaxResponseBytes) {
            return false;
        }
        ok = read_fixed_body(reader, meta.content_length, resp_buf, cap, copied, overflow);
    } else {
        ok = read_until_close(reader, resp_buf, cap, copied, overflow);
    }
    out_resp_len = copied;
    return ok && !overflow;
}

const char* resolve_ca(const char* root_ca_pem) noexcept {
    if (root_ca_pem != nullptr && root_ca_pem[0] != '\0') {
        return root_ca_pem;
    }
    return kRootCaPem;
}

}  // namespace

bool EspHttpClient::begin() noexcept {
    radio_started_ = wifi_.begin();
    return radio_started_;
}

bool EspHttpClient::connect(const char* ssid, const char* psk, uint32_t timeout_ms) noexcept {
    if (ssid == nullptr || psk == nullptr) {
        return false;
    }
    if (!radio_started_) {
        radio_started_ = wifi_.begin();
        if (!radio_started_) {
            return false;
        }
    }
    return wifi_.connect(ssid, psk, timeout_ms);
}

void EspHttpClient::disconnect() noexcept {
    wifi_.disconnect();
}

bool EspHttpClient::is_connected() noexcept {
    return wifi_.is_connected();
}

bool EspHttpClient::rssi_dbm(int8_t& out) noexcept {
    return wifi_.rssi_dbm(out);
}

bool EspHttpClient::http_post(const char* url, const char* root_ca_pem, const Header* headers,
                              size_t header_count, const uint8_t* body, size_t body_len,
                              int32_t& out_status, uint8_t* resp_buf, size_t resp_cap,
                              size_t& out_resp_len) noexcept {
    out_status = 0;
    out_resp_len = 0u;

    if (body == nullptr && body_len != 0u) {
        return false;
    }
    if (headers == nullptr && header_count != 0u) {
        return false;
    }

    UrlParts url_parts;
    if (!parse_https_url(url, url_parts)) {
        return false;
    }

    tls_.stop();
    (void)tls_.setCACert(resolve_ca(root_ca_pem));
    (void)tls_.setTimeout(kIoTimeoutMs);
    (void)esp_task_wdt_reset();
    if (tls_.connect(url_parts.host, url_parts.port) != 1) {
        (void)esp_task_wdt_reset();
        tls_.stop();
        return false;
    }
    (void)esp_task_wdt_reset();
    StopGuard guard(tls_);

    if (!send_request(tls_, url_parts, body_len, headers, header_count)) {
        return false;
    }
    if (body_len != 0u && !write_all(tls_, body, body_len, millis() + kWriteTimeoutMs)) {
        return false;
    }
    return receive_response(tls_, out_status, resp_buf, resp_cap, out_resp_len);
}

bool EspHttpClient::http_post_stream(const char* url, const char* root_ca_pem,
                                     const Header* headers, size_t header_count,
                                     size_t content_length,
                                     bool (*read_chunk)(void* ctx, uint8_t* dst, size_t cap,
                                                        size_t& out_len),
                                     void* ctx, int32_t& out_status, uint8_t* resp_buf,
                                     size_t resp_cap, size_t& out_resp_len) noexcept {
    out_status = 0;
    out_resp_len = 0u;

    if (read_chunk == nullptr) {
        return false;
    }
    if (headers == nullptr && header_count != 0u) {
        return false;
    }

    UrlParts url_parts;
    if (!parse_https_url(url, url_parts)) {
        return false;
    }

    tls_.stop();
    (void)tls_.setCACert(resolve_ca(root_ca_pem));
    (void)tls_.setTimeout(kIoTimeoutMs);
    (void)esp_task_wdt_reset();
    if (tls_.connect(url_parts.host, url_parts.port) != 1) {
        (void)esp_task_wdt_reset();
        tls_.stop();
        return false;
    }
    (void)esp_task_wdt_reset();
    StopGuard guard(tls_);

    if (!send_request(tls_, url_parts, content_length, headers, header_count)) {
        return false;
    }

    uint8_t chunk[kStreamChunkCap];
    size_t remaining = content_length;
    while (remaining > 0u) {
        size_t got = 0u;
        if (!read_chunk(ctx, chunk, sizeof(chunk), got)) {
            return false;
        }
        if (got == 0u || got > remaining || got > sizeof(chunk)) {
            return false;
        }
        if (!write_all(tls_, chunk, got, millis() + kWriteTimeoutMs)) {
            return false;
        }
        remaining -= got;
    }

    return receive_response(tls_, out_status, resp_buf, resp_cap, out_resp_len);
}

namespace {

constexpr uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

inline uint32_t rotr32(uint32_t x, uint32_t n) noexcept {
    return (x >> n) | (x << (32u - n));
}

void sha256_compress(uint32_t h[8], const uint8_t block[64]) noexcept {
    uint32_t w[64];
    for (size_t i = 0u; i < 16u; ++i) {
        w[i] = (static_cast<uint32_t>(block[i * 4u]) << 24) |
               (static_cast<uint32_t>(block[i * 4u + 1u]) << 16) |
               (static_cast<uint32_t>(block[i * 4u + 2u]) << 8) |
               static_cast<uint32_t>(block[i * 4u + 3u]);
    }
    for (size_t i = 16u; i < 64u; ++i) {
        const uint32_t s0 = rotr32(w[i - 15u], 7u) ^ rotr32(w[i - 15u], 18u) ^
                            (w[i - 15u] >> 3u);
        const uint32_t s1 = rotr32(w[i - 2u], 17u) ^ rotr32(w[i - 2u], 19u) ^
                            (w[i - 2u] >> 10u);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    uint32_t a = h[0];
    uint32_t b = h[1];
    uint32_t c = h[2];
    uint32_t d = h[3];
    uint32_t e = h[4];
    uint32_t f = h[5];
    uint32_t g = h[6];
    uint32_t hh = h[7];

    for (size_t i = 0u; i < 64u; ++i) {
        const uint32_t s1 = rotr32(e, 6u) ^ rotr32(e, 11u) ^ rotr32(e, 25u);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = hh + s1 + ch + kSha256K[i] + w[i];
        const uint32_t s0 = rotr32(a, 2u) ^ rotr32(a, 13u) ^ rotr32(a, 22u);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = s0 + maj;
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
}

}  // namespace

void EspCryptoProvider::sha256_init(Sha256State& st) noexcept {
    st.h[0] = 0x6a09e667u;
    st.h[1] = 0xbb67ae85u;
    st.h[2] = 0x3c6ef372u;
    st.h[3] = 0xa54ff53au;
    st.h[4] = 0x510e527fu;
    st.h[5] = 0x9b05688cu;
    st.h[6] = 0x1f83d9abu;
    st.h[7] = 0x5be0cd19u;
    st.total_len = 0u;
    st.buf_len = 0u;
}

void EspCryptoProvider::sha256_update(Sha256State& st, const uint8_t* data,
                                      size_t len) noexcept {
    st.total_len += static_cast<uint64_t>(len);
    if (len == 0u) {
        return;
    }
    if (st.buf_len > 0u) {
        const size_t room = 64u - st.buf_len;
        const size_t take = len < room ? len : room;
        std::memcpy(st.buf + st.buf_len, data, take);
        st.buf_len += take;
        data += take;
        len -= take;
        if (st.buf_len == 64u) {
            sha256_compress(st.h, st.buf);
            st.buf_len = 0u;
        }
    }
    while (len >= 64u) {
        sha256_compress(st.h, data);
        data += 64u;
        len -= 64u;
    }
    if (len > 0u) {
        std::memcpy(st.buf, data, len);
        st.buf_len = len;
    }
}

void EspCryptoProvider::sha256_final(Sha256State& st, uint8_t out[32]) noexcept {
    const uint64_t bits = st.total_len * 8u;
    st.buf[st.buf_len] = 0x80u;
    ++st.buf_len;
    if (st.buf_len > 56u) {
        std::memset(st.buf + st.buf_len, 0, 64u - st.buf_len);
        sha256_compress(st.h, st.buf);
        st.buf_len = 0u;
    }
    std::memset(st.buf + st.buf_len, 0, 56u - st.buf_len);
    for (size_t i = 0u; i < 8u; ++i) {
        st.buf[56u + i] =
            static_cast<uint8_t>(bits >> (56u - 8u * static_cast<unsigned>(i)));
    }
    sha256_compress(st.h, st.buf);
    for (size_t i = 0u; i < 8u; ++i) {
        out[i * 4u] = static_cast<uint8_t>(st.h[i] >> 24);
        out[i * 4u + 1u] = static_cast<uint8_t>(st.h[i] >> 16);
        out[i * 4u + 2u] = static_cast<uint8_t>(st.h[i] >> 8);
        out[i * 4u + 3u] = static_cast<uint8_t>(st.h[i]);
    }
}

bool EspCryptoProvider::hmac_sha256(const uint8_t* key, size_t key_len, const uint8_t* data,
                                    size_t data_len, uint8_t out[32]) noexcept {
    if ((key == nullptr && key_len != 0u) || (data == nullptr && data_len != 0u) ||
        out == nullptr) {
        return false;
    }

    uint8_t block[64];
    std::memset(block, 0, sizeof(block));
    if (key_len > 64u) {
        uint8_t digest[32];
        Sha256State st;
        sha256_init(st);
        sha256_update(st, key, key_len);
        sha256_final(st, digest);
        std::memcpy(block, digest, sizeof(digest));
    } else if (key_len > 0u) {
        std::memcpy(block, key, key_len);
    }

    uint8_t ipad[64];
    uint8_t opad[64];
    for (size_t i = 0u; i < 64u; ++i) {
        ipad[i] = static_cast<uint8_t>(block[i] ^ 0x36u);
        opad[i] = static_cast<uint8_t>(block[i] ^ 0x5Cu);
    }

    uint8_t inner[32];
    Sha256State st;
    sha256_init(st);
    sha256_update(st, ipad, sizeof(ipad));
    sha256_update(st, data, data_len);
    sha256_final(st, inner);

    sha256_init(st);
    sha256_update(st, opad, sizeof(opad));
    sha256_update(st, inner, sizeof(inner));
    sha256_final(st, out);
    return true;
}

bool EspCryptoProvider::random_bytes(uint8_t* dst, size_t len) noexcept {
    if (dst == nullptr && len != 0u) {
        return false;
    }
    if (len == 0u) {
        return true;
    }
    esp_fill_random(dst, len);
    return true;
}

}  // namespace amtis

#endif