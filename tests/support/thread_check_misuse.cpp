// Uses a ThreadCheck on a thread that it does not belong to. With thread checks that ends the program.

#include <cstdlib>
#include <thread>

#include "base/thread_check.h"

int main() {
    // abort() would show a dialog and write an error report, which nobody is there to close.
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    const dwso::ThreadCheck check;
    check.check();
    std::thread([&] { check.check(); }).join();
    return 0;
}
