#ifndef DWSO_CONTRACT_TRANSLATOR_H_
#define DWSO_CONTRACT_TRANSLATOR_H_

#include <functional>
#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dwso {

// The texts of `<config>/locales/en.toml` and `ja.toml`, with which a user replaces single messages. Empty: no file.
struct LocaleOverrides {
    std::string en{};
    std::string ja{};
};

// The messages of one language, from locales/ with the overrides over them. A message that the language does not have
// is given in English. A message is a text in which `{{.name}}` stands for an argument.
class Translator {
public:
    using Argument = std::pair<std::string_view, std::string_view>;  // name and value

    // `language` is "en" or "ja"; case and blanks around it do not count. Any other gives English and a problem.
    Translator(std::string_view language, const LocaleOverrides& overrides);

    // `[missing: <id>]` when there is no such message. A placeholder without an argument stays as written.
    std::string text(std::string_view id, std::initializer_list<Argument> arguments = {}) const;

    // What was left out: an unknown language, and an override file that is no flat table of texts, as a whole.
    const std::vector<std::string>& problems() const { return problems_; }

private:
    using Messages = std::map<std::string, std::string, std::less<>>;

    void addOverride(std::string_view file, std::string_view text, Messages& into);

    Messages primary_{};  // of the language; empty when it is English
    Messages english_{};
    std::vector<std::string> problems_{};
};

}  // namespace dwso

#endif  // DWSO_CONTRACT_TRANSLATOR_H_
