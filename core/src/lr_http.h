#pragma once
// Keep cpp-httplib's inline transport definitions identical in every image.
#include "lr_win_poll.h"
#include <httplib.h>
#if defined(_WIN32)
#undef WSAPoll
#undef shutdown
#undef closesocket
#endif

// With redirects disabled both errors precede the HTTP request. Keep
// certificate/hostname failures and ambiguous write/read failures terminal.
namespace gale::detail {
inline bool retryBeforeRequest(httplib::Error error) {
    return error == httplib::Error::Connection || error == httplib::Error::SSLConnection;
}
} // namespace gale::detail
