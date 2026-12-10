// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#define DOCTEST_CONFIG_IMPLEMENT
#include "ThirdParty/doctest.h"
#include "Ui/StructuredText.h"

#include <QApplication>
#include <QPlainTextEdit>
#include <QTextBlock>

namespace
{
auto ColorAt(const QPlainTextEdit &editor, int position) -> QColor
{
    const auto block = editor.document()->findBlock(position);
    const int inBlock = position - block.position();
    for (const auto &range : block.layout()->formats())
    {
        if (inBlock >= range.start && inBlock - range.start < range.length)
            return range.format.foreground().color();
    }
    return {};
}
} // namespace

TEST_CASE("JSON preview keeps spelling, order and duplicate keys")
{
    QPlainTextEdit editor;
    Dup::Ui::StructuredText viewer(&editor);
    viewer.Show(R"json({"z":9007199254740993,"z":-1.10e+02,"a":["\\","}",true]})json", "bin", false);
    const auto text = editor.toPlainText();
    CHECK(text == QStringLiteral("{\n  \"z\": 9007199254740993,\n  \"z\": -1.10e+02,\n  \"a\": [\n    \"\\\\\",\n    \"}\",\n    true\n  ]\n}"));
    CHECK(ColorAt(editor, text.indexOf(u'"')).isValid());
    CHECK(ColorAt(editor, text.indexOf(u'"')) != ColorAt(editor, text.indexOf(u'9')));
    viewer.Show(R"({"key": [1,)", "json", true);
    CHECK(editor.toPlainText() == QStringLiteral(R"({"key": [1,)"));
    CHECK(ColorAt(editor, 1).isValid());
    viewer.ShowPlain(QStringLiteral("unchanged"));
    CHECK_FALSE(ColorAt(editor, 0).isValid());

    const auto longString = std::string(30000, '{');
    viewer.Show("{\"long\":\"" + longString + "\",\"end\":true}", "dat", false);
    CHECK(editor.toPlainText().endsWith(QStringLiteral("\",\n  \"end\": true\n}")));
    CHECK(ColorAt(editor, 20000).isValid());
}

TEST_CASE("XML preview indents nested tags and keeps significant text")
{
    QPlainTextEdit editor;
    Dup::Ui::StructuredText viewer(&editor);
    viewer.Show(R"xml(<?xml version="1.0"?><root a=">"><leaf>  text &amp; more </leaf><!-- note --><empty/></root>)xml", "xml", false);
    const auto text = editor.toPlainText();
    CHECK(text == QStringLiteral("<?xml version=\"1.0\"?>\n<root a=\">\">\n  <leaf>  text &amp; more </leaf>\n  <!-- note -->\n  <empty/>\n</root>"));
    CHECK(ColorAt(editor, text.indexOf(QStringLiteral("<leaf"))).isValid());
    CHECK(ColorAt(editor, text.indexOf(QStringLiteral("<leaf"))) != ColorAt(editor, text.indexOf(QStringLiteral("<!--"))));
    viewer.Show("<p> before <b>bold</b> after </p>", "bin", false);
    CHECK(editor.toPlainText() == QStringLiteral("<p> before <b>bold</b> after </p>"));
    CHECK(ColorAt(editor, 0).isValid());
    viewer.Show("<root xml:space=\"preserve\"><a/><b/></root>", "xml", false);
    CHECK(editor.toPlainText() == QStringLiteral("<root xml:space=\"preserve\"><a/><b/></root>"));
}

TEST_CASE("YAML preview retains block scalar indentation and expands a compact flow collection")
{
    QPlainTextEdit editor;
    Dup::Ui::StructuredText viewer(&editor);
    const std::string_view block = "title: \"# text\" # comment\nnotes: |\n  # part of the value\n  {also: text}\nnext: true";
    viewer.Show(block, "yml", false);
    const auto text = editor.toPlainText();
    CHECK(text == QString::fromUtf8(block.data(), static_cast<qsizetype>(block.size())));
    CHECK(ColorAt(editor, text.indexOf(QStringLiteral("# text"))) == ColorAt(editor, text.indexOf(QStringLiteral("# part"))));
    CHECK(ColorAt(editor, text.indexOf(QStringLiteral("# text"))) != ColorAt(editor, text.indexOf(QStringLiteral("# comment"))));
    viewer.Show(R"yml({name: 'a,b', values: ["x", 2], link: https://example.com})yml", "yaml", false);
    CHECK(editor.toPlainText() == QStringLiteral("{\n  name: 'a,b',\n  values: [\n    \"x\",\n    2\n  ],\n  link: https://example.com\n}"));
}

int main(int argc, char **argv)
{
    QApplication application(argc, argv);
    return doctest::Context(argc, argv).run();
}
