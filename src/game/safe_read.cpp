#include "game/safe_read.h"

#include <windows.h>

#include <cstring>

namespace af {

bool SafeCopy(void* dst, const void* src, size_t size) {
    __try {
        std::memcpy(dst, src, size);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER
                                                                  : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

}  // namespace af
