#pragma once
#include <array>
#include <atomic>
#include <charconv>
#include <string_view>
#include <Windows.h>
#include <winhttp.h>

namespace updates {
constexpr unsigned installed = 1003000; // 1.3.0, three decimal digits per component
inline std::atomic<unsigned> available{};

inline unsigned parse(std::string_view text) {
    while (!text.empty() && (text.back()=='\n' || text.back()=='\r')) text.remove_suffix(1);
    unsigned version=0;
    for (int i=0;i<3;++i) {
        if (text.empty()) return 0;
        unsigned value=0;
        auto [p,ec]=std::from_chars(text.data(),text.data()+text.size(),value);
        if (ec!=std::errc{} || p-text.data()>3 || (p-text.data()>1 && text.front()=='0')) return 0;
        version=version*1000+value;
        text.remove_prefix(p-text.data());
        if (i<2) {
            if (!text.starts_with('.')) return 0;
            text.remove_prefix(1);
        }
    }
    return text.empty() ? version : 0;
}

struct Handle {
    HINTERNET h;
    ~Handle() { if (h) WinHttpCloseHandle(h); }
};

inline void CALLBACK check(PTP_CALLBACK_INSTANCE,void*) noexcept {
    Handle session{WinHttpOpen(L"connectyourpro",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0)};
    if (!session.h || !WinHttpSetTimeouts(session.h,2500,2500,2500,3500)) return;
    Handle host{WinHttpConnect(session.h,L"connectyour.pro",INTERNET_DEFAULT_HTTPS_PORT,0)};
    if (!host.h) return;
    Handle req{WinHttpOpenRequest(host.h,L"GET",L"/version.txt",nullptr,nullptr,nullptr,
                                  WINHTTP_FLAG_SECURE|WINHTTP_FLAG_REFRESH)};
    DWORD disable=WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_COOKIES;
    if (!req.h || !WinHttpSetOption(req.h,WINHTTP_OPTION_DISABLE_FEATURE,&disable,sizeof(disable)) ||
        !WinHttpSendRequest(req.h,nullptr,0,nullptr,0,0,0) || !WinHttpReceiveResponse(req.h,nullptr)) return;
    DWORD status=0,size=sizeof(status);
    if (!WinHttpQueryHeaders(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
                             nullptr,&status,&size,nullptr) || status!=200) return;
    char body[32]{};
    DWORD used=0,n=0;
    while (used<sizeof(body)) {
        if (!WinHttpReadData(req.h,body+used,DWORD(sizeof(body))-used,&n)) return;
        if (!n) {
            const auto v=parse({body,used});
            if (v>installed) available=v;
            return;
        }
        used+=n;
    }
}
}
