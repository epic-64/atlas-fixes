#include "core/http.h"

#include <windows.h>

#include <winhttp.h>

#include <format>
#include <memory>

namespace af::http {
namespace {

struct Closer {
    void operator()(void* h) const { WinHttpCloseHandle(h); }
};
using Handle = std::unique_ptr<void, Closer>;

constexpr size_t kMaxBody = 8u << 20;  // of an answer that's kept in memory

std::wstring Widen(std::string_view s) {
    std::wstring out(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), int(out.size()));
    return out;
}

std::string Why(const char* step) {
    const DWORD code = GetLastError();
    switch (code) {
        case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        case ERROR_WINHTTP_CANNOT_CONNECT: return "no connection";
        case ERROR_WINHTTP_TIMEOUT: return "no answer in time";
        default: return std::format("{} failed ({})", step, code);
    }
}

}  // namespace

Response Send(const Request& request, const std::function<void(std::string_view)>& onData,
              const std::function<bool()>& cancelled) {
    Response out;
    const std::wstring url = Widen(request.url);
    URL_COMPONENTS parts{sizeof(parts)};
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) return out.error = Why("reading the address"), out;
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    const std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength + parts.dwExtraInfoLength);

    // One session for good: WinHTTP keeps its connections open, which saves a handshake per call.
    static HINTERNET session = [] {
        HINTERNET s = WinHttpOpen(L"atlas-fixes", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
        if (s) WinHttpSetTimeouts(s, 8000, 8000, 30000, 60000);
        return s;
    }();
    if (!session) return out.error = "networking unavailable", out;

    Handle connection(WinHttpConnect(session, host.c_str(), parts.nPort, 0));
    if (!connection) return out.error = Why("connecting"), out;
    Handle call(WinHttpOpenRequest(connection.get(), Widen(request.method).c_str(), path.c_str(), nullptr, nullptr, nullptr,
                                   parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0));
    if (!call) return out.error = Why("opening the request"), out;
    DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(call.get(), WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof(never));

    std::wstring headers;
    for (const auto& [name, value] : request.headers) headers += Widen(name) + L": " + Widen(value) + L"\r\n";
    void* body = request.body.empty() ? nullptr : const_cast<char*>(request.body.data());
    if (!WinHttpSendRequest(call.get(), headers.c_str(), DWORD(headers.size()), body, DWORD(request.body.size()),
                            DWORD(request.body.size()), 0) ||
        !WinHttpReceiveResponse(call.get(), nullptr))
        return out.error = Why("sending"), out;

    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(call.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
    out.status = int(status);

    std::string piece(16384, '\0');
    for (;;) {
        if (cancelled && cancelled()) return out.error = "cancelled", out;
        DWORD got = 0;
        if (!WinHttpReadData(call.get(), piece.data(), DWORD(piece.size()), &got)) return out.error = Why("receiving"), out;
        if (!got) return out;
        if (onData && status >= 200 && status < 300)
            onData(std::string_view(piece.data(), got));
        else if (out.body.size() + got <= kMaxBody)
            out.body.append(piece.data(), got);
        else
            return out.error = "the answer is too long", out;
    }
}

}  // namespace af::http
