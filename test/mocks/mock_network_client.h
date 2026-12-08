#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "hal/hal_interfaces.h"

namespace amtis {
namespace test {

class MockNetworkClient final : public INetworkClient {
public:
    bool begin() noexcept override {
        begun_ = true;
        return true;
    }

    bool connect(const char* ssid, const char* psk, uint32_t timeout_ms) noexcept override {
        (void)psk;
        last_ssid_ = (ssid == nullptr) ? std::string() : std::string(ssid);
        last_timeout_ms_ = timeout_ms;
        ++connect_calls_;
        connected_ = connect_result_;
        return connect_result_;
    }

    void disconnect() noexcept override { connected_ = false; }

    bool is_connected() noexcept override { return connected_; }

    bool rssi_dbm(int8_t& out) noexcept override {
        if (!connected_) {
            return false;
        }
        out = rssi_dbm_;
        return true;
    }

    bool http_post(const char* url, const char* root_ca_pem, const Header* headers,
                   size_t header_count, const uint8_t* body, size_t body_len,
                   int32_t& out_status, uint8_t* resp_buf, size_t resp_cap,
                   size_t& out_resp_len) noexcept override {
        if (root_ca_pem == nullptr || (body == nullptr && body_len != 0u)) {
            return false;
        }
        capture_request(url, root_ca_pem, headers, header_count);
        captured_body_.assign(body, body + body_len);
        last_content_length_ = body_len;
        ++post_calls_;
        return deliver(out_status, resp_buf, resp_cap, out_resp_len);
    }

    bool http_post_stream(const char* url, const char* root_ca_pem, const Header* headers,
                          size_t header_count, size_t content_length,
                          bool (*read_chunk)(void* ctx, uint8_t* dst, size_t cap,
                                             size_t& out_len),
                          void* ctx, int32_t& out_status, uint8_t* resp_buf, size_t resp_cap,
                          size_t& out_resp_len) noexcept override {
        capture_request(url, root_ca_pem, headers, header_count);
        last_content_length_ = content_length;
        captured_body_.clear();
        ++stream_calls_;
        if (read_chunk == nullptr) {
            return false;
        }
        if (root_ca_pem == nullptr) {
            return false;
        }
        uint8_t chunk[256];
        for (uint32_t guard = 0u; guard < 100000u; ++guard) {
            size_t got = 0u;
            if (!read_chunk(ctx, chunk, sizeof(chunk), got)) {
                return false;
            }
            if (got == 0u) {
                break;
            }
            for (size_t i = 0; i < got; ++i) {
                captured_body_.push_back(chunk[i]);
            }
        }
        return deliver(out_status, resp_buf, resp_cap, out_resp_len);
    }

    void set_connect_result(bool result) noexcept { connect_result_ = result; }
    void set_rssi(int8_t value) noexcept { rssi_dbm_ = value; }
    void set_canned_response(int32_t status, const std::string& body) noexcept {
        canned_status_ = status;
        canned_response_ = body;
    }
    void set_transport_failure(bool fail) noexcept { transport_failure_ = fail; }
    void fail_before_connect(bool fail) noexcept {
        connect_result_ = !fail;
    }
    void clear_capture() noexcept {
        captured_headers_.clear();
        captured_body_.clear();
        last_url_.clear();
        last_ca_.clear();
        last_content_length_ = 0u;
    }

    bool connected() const noexcept { return connected_; }
    bool begun() const noexcept { return begun_; }
    uint32_t connect_calls() const noexcept { return connect_calls_; }
    uint32_t stream_calls() const noexcept { return stream_calls_; }
    uint32_t post_calls() const noexcept { return post_calls_; }
    const std::string& last_ssid() const noexcept { return last_ssid_; }
    uint32_t last_timeout_ms() const noexcept { return last_timeout_ms_; }
    const std::string& last_url() const noexcept { return last_url_; }
    const std::string& last_ca() const noexcept { return last_ca_; }
    size_t last_content_length() const noexcept { return last_content_length_; }
    const std::vector<std::pair<std::string, std::string>>& captured_headers() const noexcept {
        return captured_headers_;
    }
    const std::vector<uint8_t>& captured_body() const noexcept { return captured_body_; }

private:
    void capture_request(const char* url, const char* root_ca_pem, const Header* headers,
                         size_t header_count) noexcept {
        last_url_ = (url == nullptr) ? std::string() : std::string(url);
        last_ca_ = (root_ca_pem == nullptr) ? std::string() : std::string(root_ca_pem);
        captured_headers_.clear();
        for (size_t i = 0; i < header_count; ++i) {
            const std::string name = (headers[i].name == nullptr) ? std::string()
                                                                  : std::string(headers[i].name);
            const std::string value = (headers[i].value == nullptr) ? std::string()
                                                                    : std::string(headers[i].value);
            captured_headers_.emplace_back(name, value);
        }
    }

    bool deliver(int32_t& out_status, uint8_t* resp_buf, size_t resp_cap,
                 size_t& out_resp_len) noexcept {
        if (transport_failure_) {
            return false;
        }
        out_status = canned_status_;
        if (resp_buf == nullptr || resp_cap < canned_response_.size()) {
            return false;
        }
        for (size_t i = 0; i < canned_response_.size(); ++i) {
            resp_buf[i] = static_cast<uint8_t>(canned_response_[i]);
        }
        out_resp_len = canned_response_.size();
        return true;
    }

    bool begun_ = false;
    bool connected_ = false;
    bool connect_result_ = true;
    bool transport_failure_ = false;
    int8_t rssi_dbm_ = -57;
    uint32_t connect_calls_ = 0u;
    uint32_t stream_calls_ = 0u;
    uint32_t post_calls_ = 0u;
    uint32_t last_timeout_ms_ = 0u;
    int32_t canned_status_ = 201;
    std::string canned_response_ = "ACCEPTED";
    std::string last_ssid_;
    std::string last_url_;
    std::string last_ca_;
    size_t last_content_length_ = 0u;
    std::vector<std::pair<std::string, std::string>> captured_headers_;
    std::vector<uint8_t> captured_body_;
};

} // namespace test
} // namespace amtis