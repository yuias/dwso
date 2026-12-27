#include "contract/snapshot.h"

#include "model/task.h"

namespace dwso {

DownloadStatus Row::shownStatus() const { return waiting ? DownloadStatus::Pending : status; }

}  // namespace dwso
