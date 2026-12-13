#include "core/sync_protocol.h"

#include <cstdio>
#include <cstring>

namespace amtis {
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

constexpr char kHexLower[] = "0123456789abcdef";
constexpr char kHexUpper[] = "0123456789ABCDEF";

inline uint32_t rotr(uint32_t x, uint32_t n) noexcept {
    return (x >> n) | (x << (32u - n));
}

void sha256_compress(uint32_t h[8], const uint8_t block[64]) noexcept {
    uint32_t w[64];
    for (size_t i = 0; i < 16u; ++i) {
        w[i] = (static_cast<uint32_t>(block[i * 4u]) << 24) |
               (static_cast<uint32_t>(block[i * 4u + 1u]) << 16) |
               (static_cast<uint32_t>(block[i * 4u + 2u]) << 8) |
               static_cast<uint32_t>(block[i * 4u + 3u]);
    }
    for (size_t i = 16u; i < 64u; ++i) {
        const uint32_t s0 = rotr(w[i - 15u], 7u) ^ rotr(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
        const uint32_t s1 = rotr(w[i - 2u], 17u) ^ rotr(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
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

    for (size_t i = 0; i < 64u; ++i) {
        const uint32_t s1 = rotr(e, 6u) ^ rotr(e, 11u) ^ rotr(e, 25u);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = hh + s1 + ch + kSha256K[i] + w[i];
        const uint32_t s0 = rotr(a, 2u) ^ rotr(a, 13u) ^ rotr(a, 22u);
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

void to_hex_lower(const uint8_t* src, size_t len, char* out) noexcept {
    for (size_t i = 0; i < len; ++i) {
        out[i * 2u] = kHexLower[src[i] >> 4];
        out[i * 2u + 1u] = kHexLower[src[i] & 0x0Fu];
    }
    out[len * 2u] = '\0';
}

bool is_lower_hex(const char* s, size_t len) noexcept {
    for (size_t i = 0; i < len; ++i) {
        const char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

bool is_upper_hex_char(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F');
}

bool is_canonical_device_id(const char* id) noexcept {
    if (id == nullptr || std::strlen(id) != 17u) {
        return false;
    }
    for (size_t i = 0; i < 17u; ++i) {
        if ((i % 3u) == 2u) {
            if (id[i] != ':') {
                return false;
            }
        } else if (!is_upper_hex_char(id[i])) {
            return false;
        }
    }
    return true;
}

bool joint_url(const char* base, const char* suffix, char* out, size_t cap) noexcept {
    if (base == nullptr || suffix == nullptr || out == nullptr) {
        return false;
    }
    size_t blen = std::strlen(base);
    while (blen > 0u && base[blen - 1u] == '/') {
        --blen;
    }
    const size_t slen = std::strlen(suffix);
    if (blen + slen + 1u > cap) {
        return false;
    }
    std::memcpy(out, base, blen);
    std::memcpy(out + blen, suffix, slen + 1u);
    return true;
}

void sha256_hex(ICryptoProvider& crypto, const uint8_t* data, size_t len,
                char out[65]) noexcept {
    Sha256State st;
    crypto.sha256_init(st);
    crypto.sha256_update(st, data, len);
    uint8_t digest[32];
    crypto.sha256_final(st, digest);
    to_hex_lower(digest, sizeof(digest), out);
}

bool is_json_space(uint8_t c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool json_find_string(const uint8_t* resp, size_t len, const char* quoted_key,
                      const uint8_t*& val, size_t& val_len) noexcept {
    const size_t klen = std::strlen(quoted_key);
    if (klen == 0u || len < klen) {
        return false;
    }
    for (size_t i = 0; i + klen <= len; ++i) {
        if (std::memcmp(resp + i, quoted_key, klen) != 0) {
            continue;
        }
        size_t j = i + klen;
        while (j < len && is_json_space(resp[j])) {
            ++j;
        }
        if (j >= len || resp[j] != ':') {
            continue;
        }
        ++j;
        while (j < len && is_json_space(resp[j])) {
            ++j;
        }
        if (j >= len || resp[j] != '"') {
            return false;
        }
        ++j;
        const size_t start = j;
        while (j < len && resp[j] != '"') {
            ++j;
        }
        if (j >= len) {
            return false;
        }
        val = resp + start;
        val_len = j - start;
        return true;
    }
    return false;
}

bool json_find_uint(const uint8_t* resp, size_t len, const char* quoted_key,
                    uint32_t& out) noexcept {
    const size_t klen = std::strlen(quoted_key);
    if (klen == 0u || len < klen) {
        return false;
    }
    for (size_t i = 0; i + klen <= len; ++i) {
        if (std::memcmp(resp + i, quoted_key, klen) != 0) {
            continue;
        }
        size_t j = i + klen;
        while (j < len && is_json_space(resp[j])) {
            ++j;
        }
        if (j >= len || resp[j] != ':') {
            continue;
        }
        ++j;
        while (j < len && is_json_space(resp[j])) {
            ++j;
        }
        uint64_t value = 0u;
        size_t digits = 0u;
        while (j < len && resp[j] >= '0' && resp[j] <= '9') {
            value = value * 10u + static_cast<uint64_t>(resp[j] - '0');
            if (value > 0xFFFFFFFFu) {
                return false;
            }
            ++digits;
            ++j;
        }
        if (digits == 0u) {
            return false;
        }
        if (j < len && !is_json_space(resp[j]) && resp[j] != ',' && resp[j] != '}') {
            return false;
        }
        out = static_cast<uint32_t>(value);
        return true;
    }
    return false;
}

bool string_equals(const uint8_t* val, size_t val_len, const char* expected) noexcept {
    const size_t elen = std::strlen(expected);
    return val_len == elen && std::memcmp(val, expected, elen) == 0;
}

bool has_suffix(const char* s, const char* suffix) noexcept {
    const size_t slen = std::strlen(s);
    const size_t xlen = std::strlen(suffix);
    if (xlen > slen) {
        return false;
    }
    return std::memcmp(s + (slen - xlen), suffix, xlen) == 0;
}

bool promote_synced(IBlockStorage& fs, const char* path) noexcept {
    const size_t plen = std::strlen(path);
    if (plen < 4u || !has_suffix(path, ".bin")) {
        return false;
    }
    char target[192];
    if (plen + 4u > sizeof(target)) {
        return false;
    }
    std::memcpy(target, path, plen - 4u);
    std::memcpy(target + (plen - 4u), ".synced", 8u);
    return fs.rename(path, target);
}

struct StreamCtx {
    IBlockStorage* fs;
    size_t remaining;
    bool failed;
};

bool stream_read_chunk(void* ctx, uint8_t* dst, size_t cap, size_t& out_len) noexcept {
    StreamCtx* state = static_cast<StreamCtx*>(ctx);
    out_len = 0u;
    if (state == nullptr || dst == nullptr) {
        return false;
    }
    if (state->remaining == 0u) {
        return true;
    }
    const size_t want = (cap < state->remaining) ? cap : state->remaining;
    size_t got = 0u;
    while (got < want) {
        const size_t n = state->fs->read(dst + got, want - got);
        if (n == 0u) {
            state->failed = true;
            return false;
        }
        got += n;
    }
    out_len = got;
    state->remaining -= got;
    return true;
}

} // namespace

SoftwareCryptoProvider::SoftwareCryptoProvider() noexcept
    : random_fn_(nullptr), random_ctx_(nullptr), prng_(0x9E3779B97F4A7C15ull) {}

SoftwareCryptoProvider::SoftwareCryptoProvider(RandomBytesFn fn, void* ctx) noexcept
    : random_fn_(fn), random_ctx_(ctx), prng_(0x9E3779B97F4A7C15ull) {}

void SoftwareCryptoProvider::set_random_source(RandomBytesFn fn, void* ctx) noexcept {
    random_fn_ = fn;
    random_ctx_ = ctx;
}

void SoftwareCryptoProvider::sha256_init(Sha256State& st) noexcept {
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

void SoftwareCryptoProvider::sha256_update(Sha256State& st, const uint8_t* data,
                                           size_t len) noexcept {
    st.total_len += static_cast<uint64_t>(len);
    if (len == 0u) {
        return;
    }
    if (st.buf_len > 0u) {
        const size_t room = 64u - st.buf_len;
        const size_t take = (len < room) ? len : room;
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

void SoftwareCryptoProvider::sha256_final(Sha256State& st, uint8_t out[32]) noexcept {
    const uint64_t bits = st.total_len * 8u;
    st.buf[st.buf_len] = 0x80u;
    ++st.buf_len;
    if (st.buf_len > 56u) {
        std::memset(st.buf + st.buf_len, 0, 64u - st.buf_len);
        sha256_compress(st.h, st.buf);
        st.buf_len = 0u;
    }
    std::memset(st.buf + st.buf_len, 0, 56u - st.buf_len);
    for (size_t i = 0; i < 8u; ++i) {
        st.buf[56u + i] = static_cast<uint8_t>(bits >> (56u - 8u * static_cast<unsigned>(i)));
    }
    sha256_compress(st.h, st.buf);
    for (size_t i = 0; i < 8u; ++i) {
        out[i * 4u] = static_cast<uint8_t>(st.h[i] >> 24);
        out[i * 4u + 1u] = static_cast<uint8_t>(st.h[i] >> 16);
        out[i * 4u + 2u] = static_cast<uint8_t>(st.h[i] >> 8);
        out[i * 4u + 3u] = static_cast<uint8_t>(st.h[i]);
    }
}

bool SoftwareCryptoProvider::hmac_sha256(const uint8_t* key, size_t key_len,
                                         const uint8_t* data, size_t data_len,
                                         uint8_t out[32]) noexcept {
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
    for (size_t i = 0; i < 64u; ++i) {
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

bool SoftwareCryptoProvider::fallback_random(void* ctx, uint8_t* dst,
                                             size_t len) noexcept {
#if defined(UNIT_TEST)
    SoftwareCryptoProvider* self = static_cast<SoftwareCryptoProvider*>(ctx);
    if (self == nullptr || (dst == nullptr && len != 0u)) {
        return false;
    }
    size_t offset = 0u;
    while (offset < len) {
        uint64_t x = self->prng_;
        x ^= x >> 12u;
        x ^= x << 25u;
        x ^= x >> 27u;
        self->prng_ = x;
        const uint64_t r = x * 2685821657736338717ull;
        const size_t n = (len - offset < 8u) ? (len - offset) : 8u;
        for (size_t j = 0; j < n; ++j) {
            dst[offset + j] = static_cast<uint8_t>(r >> (8u * static_cast<unsigned>(j)));
        }
        offset += n;
    }
    return true;
#else
    (void)ctx;
    (void)dst;
    (void)len;
    return false;
#endif
}

bool SoftwareCryptoProvider::random_bytes(uint8_t* dst, size_t len) noexcept {
    if (dst == nullptr && len != 0u) {
        return false;
    }
    if (random_fn_ != nullptr) {
        return random_fn_(random_ctx_, dst, len);
    }
#if defined(UNIT_TEST)
    return fallback_random(this, dst, len);
#else
    return false;
#endif
}

bool format_device_id(const uint8_t mac[6], char out[18]) noexcept {
    if (mac == nullptr || out == nullptr) {
        return false;
    }
    size_t pos = 0u;
    for (size_t i = 0; i < 6u; ++i) {
        if (i != 0u) {
            out[pos] = ':';
            ++pos;
        }
        out[pos] = kHexUpper[mac[i] >> 4];
        ++pos;
        out[pos] = kHexUpper[mac[i] & 0x0Fu];
        ++pos;
    }
    out[pos] = '\0';
    return true;
}

bool is_valid_ride_filename(const char* name) noexcept {
    if (name == nullptr) {
        return false;
    }
    const size_t len = std::strlen(name);
    if (len == 0u || len > 64u) {
        return false;
    }
    if (std::memcmp(name, "RID_", 4u) != 0) {
        return false;
    }
    const char* p = name + 4;
    const char* first = p;
    while (*p >= '0' && *p <= '9') {
        ++p;
    }
    if (p == first || *p != '_') {
        return false;
    }
    ++p;
    const char* second = p;
    while (*p >= '0' && *p <= '9') {
        ++p;
    }
    if (p == second) {
        return false;
    }
    return std::strcmp(p, ".bin") == 0;
}

bool build_canonical_string(const char* method, const char* path, const char* device_id,
                            uint64_t timestamp_s, const char nonce_hex[33],
                            size_t content_len, const char sha256_hex[65], char* out,
                            size_t cap, size_t& out_len) noexcept {
    if (method == nullptr || path == nullptr || device_id == nullptr ||
        nonce_hex == nullptr || sha256_hex == nullptr || out == nullptr || cap == 0u) {
        return false;
    }
    if (method[0] == '\0' || path[0] == '\0' || !is_canonical_device_id(device_id)) {
        return false;
    }
    if (std::strlen(nonce_hex) != 32u || !is_lower_hex(nonce_hex, 32u)) {
        return false;
    }
    if (std::strlen(sha256_hex) != 64u || !is_lower_hex(sha256_hex, 64u)) {
        return false;
    }

    const int n = std::snprintf(
        out, cap, "%s\n%s\n%s\n%llu\n%s\n%llu\n%s", method, path, device_id,
        static_cast<unsigned long long>(timestamp_s), nonce_hex,
        static_cast<unsigned long long>(content_len), sha256_hex);
    if (n < 0 || static_cast<size_t>(n) >= cap) {
        return false;
    }
    out_len = static_cast<size_t>(n);
    return true;
}

bool sign_request(ICryptoProvider& crypto, const uint8_t key[32], const char* method,
                  const char* path, const char* device_id, uint64_t timestamp_s,
                  size_t content_len, const char sha256_hex[65],
                  SignedHeaders& out) noexcept {
    std::memset(&out, 0, sizeof(out));
    if (key == nullptr || method == nullptr || path == nullptr || device_id == nullptr ||
        sha256_hex == nullptr) {
        return false;
    }
    if (std::strlen(sha256_hex) != 64u || !is_lower_hex(sha256_hex, 64u) ||
        !is_canonical_device_id(device_id)) {
        return false;
    }

    uint8_t nonce[kNonceBytes];
    if (!crypto.random_bytes(nonce, sizeof(nonce))) {
        return false;
    }
    to_hex_lower(nonce, sizeof(nonce), out.nonce);

    const int ts_n = std::snprintf(out.timestamp, sizeof(out.timestamp), "%llu",
                                   static_cast<unsigned long long>(timestamp_s));
    if (ts_n <= 0 || static_cast<size_t>(ts_n) >= sizeof(out.timestamp)) {
        return false;
    }

    std::memcpy(out.device_id, device_id, 18u);
    std::memcpy(out.content_sha256, sha256_hex, 65u);

    char canonical[256];
    size_t canonical_len = 0u;
    if (!build_canonical_string(method, path, device_id, timestamp_s, out.nonce,
                                content_len, sha256_hex, canonical, sizeof(canonical),
                                canonical_len)) {
        return false;
    }

    uint8_t sig[32];
    if (!crypto.hmac_sha256(key, 32u, reinterpret_cast<const uint8_t*>(canonical),
                            canonical_len, sig)) {
        return false;
    }
    to_hex_lower(sig, sizeof(sig), out.hmac_sig);
    return true;
}

bool verify_upload_ack(int32_t http_status, const uint8_t* resp, size_t len,
                       const char expected_sha256[65],
                       uint32_t expected_record_count) noexcept {
    if (resp == nullptr || len == 0u || expected_sha256 == nullptr) {
        return false;
    }
    if (std::strlen(expected_sha256) != 64u) {
        return false;
    }

    const char* expected_status = nullptr;
    if (http_status == 201) {
        expected_status = "ACCEPTED";
    } else if (http_status == 200) {
        expected_status = "DUPLICATE";
    } else {
        return false;
    }

    const uint8_t* val = nullptr;
    size_t val_len = 0u;
    if (!json_find_string(resp, len, "\"status\"", val, val_len) ||
        !string_equals(val, val_len, expected_status)) {
        return false;
    }

    if (!json_find_string(resp, len, "\"file_sha256\"", val, val_len)) {
        return false;
    }
    if (val_len != 64u || std::memcmp(val, expected_sha256, 64u) != 0) {
        return false;
    }

    uint32_t record_count = 0u;
    if (!json_find_uint(resp, len, "\"record_count\"", record_count)) {
        return false;
    }
    return record_count == expected_record_count;
}

bool upload_ride_file(IBlockStorage& fs, INetworkClient& net, ICryptoProvider& crypto,
                      const UploadConfig& cfg, const char* path, const char* ride_filename,
                      uint64_t now_unix_s, int32_t* out_http_status) noexcept {
    if (out_http_status != nullptr) {
        *out_http_status = 0;
    }
    if (cfg.base_url == nullptr || cfg.root_ca_pem == nullptr || path == nullptr ||
        ride_filename == nullptr) {
        return false;
    }
    if (!is_valid_ride_filename(ride_filename)) {
        return false;
    }

    const size_t file_size = fs.file_size(path);
    if (file_size < 32u || file_size > kUploadMaxBytes || (file_size % 32u) != 0u) {
        return false;
    }
    const uint64_t count64 = (static_cast<uint64_t>(file_size) / 32u) - 1u;
    const uint32_t record_count = static_cast<uint32_t>(count64);

    char sha_hex[65];
    uint8_t header[32] = {0u};
    {
        Sha256State st;
        crypto.sha256_init(st);
        if (!fs.open_read(path)) {
            return false;
        }
        uint8_t buf[1024] = {0u};
        size_t total = 0u;
        bool ok = true;
        while (total < file_size) {
            const size_t want =
                (file_size - total < sizeof(buf)) ? (file_size - total) : sizeof(buf);
            size_t got = 0u;
            while (got < want) {
                const size_t n = fs.read(buf + got, want - got);
                if (n == 0u) {
                    ok = false;
                    break;
                }
                got += n;
            }
            if (!ok) {
                break;
            }
            if (total == 0u && got >= sizeof(header)) {
                memcpy(header, buf, sizeof(header));
            }
            crypto.sha256_update(st, buf, got);
            total += got;
        }
        fs.close();
        if (!ok || total != file_size) {
            return false;
        }
        uint8_t digest[32];
        crypto.sha256_final(st, digest);
        to_hex_lower(digest, sizeof(digest), sha_hex);
    }

    char url[256];
    if (!joint_url(cfg.base_url, "/api/v1/telemetry/upload", url, sizeof(url))) {
        return false;
    }

    char device_id[18];
    if (is_canonical_device_id(cfg.device_id)) {
        memcpy(device_id, cfg.device_id, sizeof(device_id));
    } else {
        uint8_t mac[6] = {0u};
        if (memcmp(header, "AMTS", 4u) == 0 && header[4] == 2u && header[5] == 32u) {
            memcpy(mac, header + 6, sizeof(mac));
        } else {
            memcpy(mac, cfg.device_mac, sizeof(mac));
        }
        if (!format_device_id(mac, device_id)) {
            return false;
        }
    }

    SignedHeaders signed_headers;
    if (!sign_request(crypto, cfg.device_key, "POST", "/api/v1/telemetry/upload",
                      device_id, now_unix_s, file_size, sha_hex, signed_headers)) {
        return false;
    }

    const INetworkClient::Header headers[7] = {
        {"X-Device-ID", signed_headers.device_id},
        {"X-Timestamp", signed_headers.timestamp},
        {"X-Nonce", signed_headers.nonce},
        {"X-Content-SHA256", signed_headers.content_sha256},
        {"X-HMAC-Signature", signed_headers.hmac_sig},
        {"X-Ride-Filename", ride_filename},
        {"Content-Type", "application/octet-stream"},
    };

    if (!fs.open_read(path)) {
        return false;
    }
    StreamCtx ctx{&fs, file_size, false};
    uint8_t resp[1024];
    size_t resp_len = 0u;
    int32_t status = 0;
    const bool transport_ok = net.http_post_stream(
        url, cfg.root_ca_pem, headers, 7u, file_size, &stream_read_chunk, &ctx, status, resp,
        sizeof(resp), resp_len);
    fs.close();
    if (out_http_status != nullptr) {
        *out_http_status = status;
    }

    if (!transport_ok || ctx.failed || ctx.remaining != 0u) {
        return false;
    }
    if (!verify_upload_ack(status, resp, resp_len, sha_hex, record_count)) {
        return false;
    }
    return promote_synced(fs, path);
}

bool post_health_snapshot(INetworkClient& net, ICryptoProvider& crypto,
                          const UploadConfig& cfg, const HealthSnapshot& snap,
                          uint64_t now_unix_s, int32_t* out_http_status) noexcept {
    if (out_http_status != nullptr) {
        *out_http_status = 0;
    }
    if (cfg.base_url == nullptr || cfg.root_ca_pem == nullptr) {
        return false;
    }

    constexpr size_t kHealthBodyCap = 3072u;
    static_assert(kHealthBodyCap <= kHealthJsonCap,
                  "health body cap must fit protocol cap");
    static char body[kHealthBodyCap];
    size_t body_len = 0u;
    if (!format_health_json(snap, body, sizeof(body), body_len)) {
        return false;
    }

    char sha_hex[65];
    sha256_hex(crypto, reinterpret_cast<const uint8_t*>(body), body_len, sha_hex);

    char url[256];
    if (!joint_url(cfg.base_url, "/api/v1/devices/health", url, sizeof(url))) {
        return false;
    }

    char device_id[18];
    if (is_canonical_device_id(snap.device_id)) {
        memcpy(device_id, snap.device_id, sizeof(device_id));
    } else if (is_canonical_device_id(cfg.device_id)) {
        memcpy(device_id, cfg.device_id, sizeof(device_id));
    } else if (!format_device_id(cfg.device_mac, device_id)) {
        return false;
    }

    SignedHeaders signed_headers;
    if (!sign_request(crypto, cfg.device_key, "POST", "/api/v1/devices/health",
                      device_id, now_unix_s, body_len, sha_hex,
                      signed_headers)) {
        return false;
    }

    const INetworkClient::Header headers[6] = {
        {"X-Device-ID", signed_headers.device_id},
        {"X-Timestamp", signed_headers.timestamp},
        {"X-Nonce", signed_headers.nonce},
        {"X-Content-SHA256", signed_headers.content_sha256},
        {"X-HMAC-Signature", signed_headers.hmac_sig},
        {"Content-Type", "application/json"},
    };

    uint8_t resp[1024];
    size_t resp_len = 0u;
    int32_t status = 0;
    const bool transport_ok = net.http_post(
        url, cfg.root_ca_pem, headers, 6u, reinterpret_cast<const uint8_t*>(body), body_len,
        status, resp, sizeof(resp), resp_len);
    if (out_http_status != nullptr) {
        *out_http_status = status;
    }
    return transport_ok && status == 200;
}

} // namespace amtis