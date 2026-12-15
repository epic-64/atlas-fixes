#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Small blocking HTTPS client (WinHTTP). Never call it on the game or render thread.
namespace af::http {

struct Request {
    std::string method = "POST";
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;  // may hold keys: never log them
    std::string body;
};

struct Response {
    int status = 0;     // 0: no answer, see `error`
    std::string body;   // empty if `onData` took it
    std::string error;  // why there was no (complete) answer
    bool Ok() const { return status >= 200 && status < 300 && error.empty(); }
};

// `onData` gets a successful answer's body piece by piece as it arrives. `cancelled` is asked
// between pieces. Redirects aren't followed, so keys only ever go to the address given.
Response Send(const Request& request, const std::function<void(std::string_view)>& onData = {},
              const std::function<bool()>& cancelled = {});

}  // namespace af::http
