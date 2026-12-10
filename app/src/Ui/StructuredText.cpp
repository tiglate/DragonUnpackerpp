// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "Ui/StructuredText.h"

#include <QEvent>
#include <QJsonDocument>
#include <QPalette>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QStringConverter>
#include <QXmlStreamReader>

#include <vector>

namespace Dup::Ui
{
namespace
{
constexpr qsizetype MaxFormattedLength = 4 * 1024 * 1024;
constexpr qsizetype MaxDepth = 64;

auto DecodeText(std::string_view bytes) -> QString
{
    const QByteArrayView data(bytes.data(), static_cast<qsizetype>(bytes.size()));
    const auto encoding = QStringConverter::encodingForData(data).value_or(QStringConverter::Utf8);
    return QStringDecoder(encoding)(data);
}

// Retain the spelling and order of every token, including JSON numbers and repeated keys.
auto FormatFlow(const QString &text, bool yaml) -> QString
{
    static const QRegularExpression jsonTokens(
        QStringLiteral(R"re("(?:[^"\\]++|\\.)*+"|[{}\[\],:]|[^\s{}\[\],:"]+)re"));
    static const QRegularExpression yamlTokens(
        QStringLiteral(R"re("(?:[^"\\]++|\\.)*+"|'(?:[^']++|'')*+'|[{}\[\],]|[^{}\[\],"'#]+)re"));
    auto matches = (yaml ? yamlTokens : jsonTokens).globalMatch(text);
    QString output;
    QString closes;
    qsizetype end = 0;
    bool newLine = false;
    while (matches.hasNext())
    {
        const auto match = matches.next();
        if (!QStringView(text).sliced(end, match.capturedStart() - end).trimmed().isEmpty())
            return text;
        end = match.capturedEnd();
        const auto raw = match.capturedView();
        const auto token = raw.trimmed();
        if (token.isEmpty())
            continue;
        const bool wasNewLine = newLine;
        if (closes.isEmpty() && !output.isEmpty())
            return text;
        if (token == u"}" || token == u"]")
        {
            if (closes.isEmpty() || token.front() != closes.back())
                return text;
            closes.chop(1);
            if (!output.endsWith(u'{') && !output.endsWith(u'['))
                output += u'\n' + QString(closes.size() * 2, u' ');
            newLine = false;
        }
        else if (token != u",")
        {
            if (newLine)
                output += u'\n' + QString(closes.size() * 2, u' ');
            newLine = false;
            if (token == u"{" || token == u"[")
            {
                if (closes.size() == MaxDepth)
                    return text;
                closes += token == u"{" ? u'}' : u']';
                newLine = true;
            }
        }
        if (yaml && raw != token && token != u"," && token != u"}" && token != u"]")
            output += wasNewLine ? raw.sliced(raw.indexOf(token.front())) : raw;
        else
            output += token;
        if (token == u":" && !yaml)
            output += u' ';
        else if (token == u",")
            newLine = true;
        if (output.size() > MaxFormattedLength)
            return text;
    }
    if (!closes.isEmpty() || !QStringView(text).sliced(end).trimmed().isEmpty())
        return text;
    return output;
}

struct XmlElement
{
    bool HasText{false};
    bool HasMarkup{false};
};

enum class XmlLayout { Invalid, Preserve, Indent };

// Indenting XML adds whitespace text nodes. Keep the source layout around mixed
// content, CDATA, DTDs and explicit whitespace preservation.
auto GetXmlLayout(const QString &text) -> XmlLayout
{
    if (text.contains(QStringLiteral("<!DOCTYPE")))
        return XmlLayout::Preserve;
    QXmlStreamReader reader(text);
    std::vector<XmlElement> elements;
    bool seenRoot = false;
    bool preserve = text.contains(QStringLiteral("xml:space"));
    while (!reader.atEnd())
    {
        switch (reader.readNext())
        {
        case QXmlStreamReader::StartElement:
            if (elements.size() == MaxDepth)
                return XmlLayout::Preserve;
            if (!elements.empty())
                elements.back().HasMarkup = true;
            elements.emplace_back();
            seenRoot = true;
            break;
        case QXmlStreamReader::EndElement:
            preserve |= elements.back().HasText && elements.back().HasMarkup;
            elements.pop_back();
            break;
        case QXmlStreamReader::Characters:
            preserve |= reader.isCDATA();
            if (!reader.isWhitespace() && !elements.empty())
                elements.back().HasText = true;
            break;
        case QXmlStreamReader::Comment:
        case QXmlStreamReader::ProcessingInstruction:
            if (!elements.empty())
                elements.back().HasMarkup = true;
            break;
        default:
            break;
        }
    }
    if (!seenRoot || reader.hasError())
        return XmlLayout::Invalid;
    return preserve ? XmlLayout::Preserve : XmlLayout::Indent;
}

auto FormatXml(const QString &text) -> QString
{
    static const QRegularExpression markup(
        QStringLiteral(R"re(<!--[\s\S]*?-->|<\?[\s\S]*?\?>|</?(?:"[^"]*"|'[^']*'|[^<>"']++)+>)re"));
    auto matches = markup.globalMatch(text);
    QString output;
    qsizetype end = 0;
    qsizetype depth = 0;
    bool opening = false;
    while (matches.hasNext())
    {
        const auto match = matches.next();
        const auto token = match.capturedView();
        const auto gap = QStringView(text).sliced(end, match.capturedStart() - end);
        const bool closing = token.startsWith(u"</");
        if (closing && depth > 0)
            --depth;
        if ((closing && opening) || !gap.trimmed().isEmpty())
            output += gap;
        else if (!output.isEmpty())
            output += u'\n' + QString(depth * 2, u' ');
        output += token;
        opening = !closing && !token.startsWith(u"<!") && !token.startsWith(u"<?") && !token.endsWith(u"/>");
        if (opening)
            ++depth;
        end = match.capturedEnd();
        if (output.size() > MaxFormattedLength)
            return text;
    }
    if (end == 0 || depth != 0)
        return text;
    output += QStringView(text).sliced(end);
    return output;
}

auto LooksLikeYamlHeader(QStringView start) -> bool
{
    return start.startsWith(u"%YAML ") || start == u"---" ||
           start.startsWith(u"---\n") || start.startsWith(u"---\r") || start.startsWith(u"--- ");
}

enum ColorRole { Key, String, Constant, Punctuation, Comment };
} // namespace

StructuredText::StructuredText(QPlainTextEdit *editor) : QSyntaxHighlighter(editor->document()), _editor(editor)
{
    _editor->installEventFilter(this);
}

auto StructuredText::eventFilter(QObject *object, QEvent *event) -> bool
{
    if (event->type() == QEvent::PaletteChange && _language != Language::Plain)
        rehighlight();
    return QSyntaxHighlighter::eventFilter(object, event);
}

void StructuredText::ShowPlain(const QString &text)
{
    _language = Language::Plain;
    _editor->setPlainText(text);
    _editor->setLineWrapMode(QPlainTextEdit::NoWrap);
    rehighlight();
}

void StructuredText::Show(std::string_view bytes, std::string_view extension, bool truncated)
{
    QString text = DecodeText(bytes);
    const auto start = QStringView(text).trimmed();
    const bool flow = start.startsWith(u'{') || start.startsWith(u'[');
    const bool canFormat = !truncated && text.size() <= MaxFormattedLength;
    const bool yaml = extension == "yaml" || extension == "yml" || LooksLikeYamlHeader(start);
    const bool validJson = !yaml && extension != "xml" && canFormat && flow &&
                           !QJsonDocument::fromJson(text.toUtf8()).isNull();
    const auto xmlLayout = canFormat && start.startsWith(u'<') ? GetXmlLayout(text) : XmlLayout::Invalid;

    if (yaml)
    {
        _language = Language::Yaml;
        // Block YAML already has meaningful indentation. Only expand a complete
        // one-line flow collection; leave block scalars and comments intact.
        if (canFormat && flow && !start.contains(u'\n') && !start.contains(u'\r'))
            text = FormatFlow(start.toString(), true);
    }
    else if (extension == "json" || validJson)
    {
        _language = Language::Json;
        if (validJson)
            text = FormatFlow(text, false);
    }
    else if (extension == "xml" || start.startsWith(u"<?xml") || xmlLayout != XmlLayout::Invalid)
    {
        _language = Language::Xml;
        if (xmlLayout == XmlLayout::Indent)
            text = FormatXml(text);
    }
    else
    {
        ShowPlain(text);
        return;
    }
    _editor->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    _editor->setPlainText(text);
    rehighlight();
}

void StructuredText::highlightBlock(const QString &text)
{
    if (_language == Language::Plain)
        return;

    const bool dark = _editor->palette().color(QPalette::Base).lightness() < 128;
    const QColor colors[] = {
        dark ? QColor(0x8bd5ff) : QColor(0x005587),
        dark ? QColor(0xbadd96) : QColor(0x326219),
        dark ? QColor(0xf6bb8a) : QColor(0x98420f),
        dark ? QColor(0xc3b1f0) : QColor(0x634494),
        dark ? QColor(0xa7adb9) : QColor(0x596169)
    };
    const auto paint = [this, &colors](qsizetype at, qsizetype count, ColorRole role) {
        setFormat(static_cast<int>(at), static_cast<int>(count), colors[role]);
    };

    if (_language == Language::Json)
    {
        static const QRegularExpression tokens(
            QStringLiteral(R"re(("(?:[^"\\]++|\\.)*+")\s*(?=:)|("(?:[^"\\]++|\\.)*+")|(-?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?|\b(?:true|false|null)\b)|([{}\[\],:]))re"));
        auto matches = tokens.globalMatch(text);
        while (matches.hasNext())
        {
            const auto match = matches.next();
            const int group = match.lastCapturedIndex();
            paint(match.capturedStart(group), match.capturedLength(group), static_cast<ColorRole>(group - 1));
        }
        return;
    }

    if (_language == Language::Xml)
    {
        static const QRegularExpression tokens(
            QStringLiteral(R"re((</?[\w:.-]+|<\?[\w:.-]+)|("[^"]*"|'[^']*')|(&[\w#]+;)|([\w:.-]+(?=\s*=)|/?>|\?>|=))re"));
        auto matches = tokens.globalMatch(text);
        while (matches.hasNext())
        {
            const auto match = matches.next();
            const int group = match.lastCapturedIndex();
            paint(match.capturedStart(group), match.capturedLength(group), static_cast<ColorRole>(group - 1));
        }

        // Apply comments and CDATA after the other rules and carry their state across lines.
        static const QRegularExpression opaque(QStringLiteral(R"(<!--|<!\[CDATA\[)"));
        int state = previousBlockState();
        qsizetype from = 0;
        while (from < text.size())
        {
            auto begin = from;
            if (state <= 0)
            {
                const auto match = opaque.match(text, from);
                if (!match.hasMatch())
                    break;
                begin = match.capturedStart();
                from = match.capturedEnd();
                state = match.capturedView() == u"<!--" ? 1 : 2;
            }
            const auto close = text.indexOf(state == 1 ? QStringLiteral("-->") : QStringLiteral("]]>"), from);
            const auto end = close < 0 ? text.size() : close + 3;
            paint(begin, end - begin, state == 1 ? Comment : String);
            if (close < 0)
                break;
            state = 0;
            from = end;
        }
        setCurrentBlockState(state);
        return;
    }

    static const QRegularExpression yamlTokens(QStringLiteral(
        R"re(("(?:[^"\\]++|\\.)*+"|'(?:[^']++|'')*+'|[\w.-]+)\s*(?=:\s|:$)|("(?:[^"\\]++|\\.)*+"|'(?:[^']++|'')*+')|((?<![\w#])(?:true|false|null|-?\d+(?:\.\d+)?)(?![\w.])|[&*!][\w.-]+)|([{}\[\],:]|^\s*-(?=\s)|^---|^\.\.\.)|((?<!\S)#.*$))re"));
    static const QRegularExpression blockScalar(QStringLiteral(R"((?:^|:\s|^\s*-\s+)[ \t]*[|>][1-9+-]{0,2}\s*(?:#.*)?$)"));
    auto indent = qsizetype{0};
    while (indent < text.size() && text[indent] == u' ')
        ++indent;
    const int previous = previousBlockState();
    if (previous > 0 && (indent == text.size() || indent >= previous))
    {
        paint(0, text.size(), String);
        setCurrentBlockState(previous);
        return;
    }
    auto matches = yamlTokens.globalMatch(text);
    while (matches.hasNext())
    {
        const auto match = matches.next();
        const int group = match.lastCapturedIndex();
        paint(match.capturedStart(group), match.capturedLength(group), static_cast<ColorRole>(group - 1));
    }
    const auto scalar = blockScalar.match(text);
    if (scalar.hasMatch() && !text.left(scalar.capturedStart()).contains(u'#'))
        setCurrentBlockState(static_cast<int>(indent + 1));
    else
        setCurrentBlockState(0);
}
} // namespace Dup::Ui
