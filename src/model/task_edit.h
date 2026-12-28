#ifndef DWSO_MODEL_TASK_EDIT_H_
#define DWSO_MODEL_TASK_EDIT_H_

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "base/time.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/task.h"

// What is done with the record of one download.

namespace dwso {

// A pending task with the defaults of its folder. Headers and User-Agent of the folder are copied, so that later
// changes of the folder do not reach the task. An unknown folder gives the default directory and no headers. The name
// comes from the URL and is sanitised.
DownloadTask newTask(std::string url, std::string folder_id, const Config& config, Timestamp now);

// Replaces a header of the same name, compared without ASCII case, and takes the name as it is given here.
void setHeader(DownloadTask& task, std::string_view name, std::string_view value);
// Removes every header of this name, compared without ASCII case. A record can have several spellings of one name after
// a change of folder, and one that stayed would still be sent. False when there is none.
bool removeHeader(DownloadTask& task, std::string_view name);
// Makes the headers of the task those of `wanted`, as a script leaves them: one that is missing there is removed, and
// one that is new or changed replaces every other spelling of its name, so that the value of the script is the one
// that is sent.
void replaceHeaders(DownloadTask& task, const std::map<std::string, std::string>& wanted);
// The headers to set, then the referrer, then the headers to remove, so that the referrer wins over a `Referer` among
// the headers, and a removal over everything.
void applyHeaderEdit(DownloadTask& task, const HeaderEdit& edit);

// The name is sanitised, so that it cannot leave the directory of the download.
void setUserFilename(DownloadTask& task, std::string_view name);
// Whether nothing has been written and no name has been taken for the task. A name can be chosen only then.
bool neverStarted(const DownloadTask& task);

void addLog(DownloadTask& task, LogLevel level, std::string message, Timestamp now);

// What is shown as the retries. The record counts the failed attempts, the first one too, and the one that ended a
// download in Error had no retry after it. A file can also have such a record without any attempt.
uint32_t retriesMade(const DownloadTask& task);

// Ends the tie between the task and a partial file: the task has no file then, and nothing that describes one.
void forgetPart(DownloadTask& task);

}  // namespace dwso

#endif  // DWSO_MODEL_TASK_EDIT_H_
