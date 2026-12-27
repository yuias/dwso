#ifndef DWSO_FRONT_PROGRAM_INFO_H_
#define DWSO_FRONT_PROGRAM_INFO_H_

#include <string>

namespace dwso {

// What a front end tells about the program.
struct ProgramInfo {
    std::string version{};  // with the commit
    std::string pipe{};     // of the control pipe
};

}  // namespace dwso

#endif  // DWSO_FRONT_PROGRAM_INFO_H_
