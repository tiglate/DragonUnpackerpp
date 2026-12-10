// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <QSyntaxHighlighter>

#include <string_view>

class QPlainTextEdit;

namespace Dup::Ui
{
class StructuredText : public QSyntaxHighlighter
{
  public:
    explicit StructuredText(QPlainTextEdit *editor);
    void Show(std::string_view bytes, std::string_view extension, bool truncated);
    void ShowPlain(const QString &text);

  private:
    auto eventFilter(QObject *object, QEvent *event) -> bool override;
    void highlightBlock(const QString &text) override;

    enum class Language
    {
        Plain,
        Json,
        Xml,
        Yaml
    };

    QPlainTextEdit *_editor;
    Language _language{Language::Plain};
};
} // namespace Dup::Ui
