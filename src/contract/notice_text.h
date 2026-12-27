#ifndef DWSO_CONTRACT_NOTICE_TEXT_H_
#define DWSO_CONTRACT_NOTICE_TEXT_H_

#include <string>

#include "contract/notice.h"
#include "contract/translator.h"

namespace dwso {

// One line for the status bar. The findings of one action are joined with "; ".
std::string noticeText(const Translator& translator, const Notice& notice);

}  // namespace dwso

#endif  // DWSO_CONTRACT_NOTICE_TEXT_H_
