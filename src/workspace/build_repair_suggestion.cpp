#include "workspace/build_repair.h"
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

namespace BuildRepair {
namespace {
QString diagnostic(Issue::Cause cause)
{
    switch (cause) {
    case Issue::Cause::Syntax: return "syntax or missing punctuation";
    case Issue::Cause::Name: return "unknown symbol or member";
    case Issue::Cause::Type: return "type or argument mismatch";
    case Issue::Cause::MissingHeader: return "missing include file";
    default: return "C++ compilation error";
    }
}

template<typename Substitute>
QString transformLine(const QString &line, Substitute substitute)
{
    // Do not try to recognize secrets by prefix. The request is built from a
    // small allowlist of C++ syntax; all user identifiers and values stay local.
    if (line.trimmed().isEmpty() || line.trimmed().startsWith('#')
        || line.contains('\n') || line.contains('\r')
        || line.contains("/*") || line.contains("*/") || line.contains("//")
        || line.contains("R\"") || line.endsWith('\\')) return {};
    static const QSet<QString> keywords{
        "auto", "bool", "break", "case", "char", "class", "const", "constexpr", "continue",
        "default", "delete", "double", "else", "enum", "false", "float", "for", "if", "int",
        "long", "new", "nullptr", "return", "short", "signed", "sizeof", "static", "struct",
        "switch", "this", "throw", "true", "unsigned", "using", "void", "while"
    };
    static const QRegularExpression token(QStringLiteral(
        R"cpp(\s+|(?:u8|[uLU])?(?:"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*')(?:[A-Za-z_][A-Za-z_0-9]*)?)cpp"
        R"cpp(|[A-Za-z_][A-Za-z_0-9]*|\d[\w.]*|[!%&()*+,\-./:;<=>?\[\]^{|}~])cpp"));
    QString code;
    for (qsizetype offset = 0; offset < line.size();) {
        auto match = token.match(line, offset, QRegularExpression::NormalMatch,
                                 QRegularExpression::AnchorAtOffsetMatchOption);
        if (!match.hasMatch()) return {};
        offset = match.capturedEnd();
        const auto word = match.captured();
        const auto first = word.front();
        if (first.isSpace()) code += ' ';
        else if (keywords.contains(word)) code += word;
        else if (first.isLetterOrNumber() || first == '_' || first == '"' || first == '\'') {
            // A prefixed or suffixed literal is one token. Reject adjacent
            // tokens that would merge into an undecodable alias in the prompt.
            if (!code.isEmpty() && (code.back().isLetterOrNumber() || code.back() == '_')) return {};
            const auto replacement = substitute(word);
            if (replacement.isEmpty()) return {};
            code += replacement;
        } else code += word;
    }
    return code.trimmed();
}
} // namespace

Suggestion Suggestion::prepare(Issue::Cause cause, const QString &line)
{
    if (line.size() > 1024 || !Source::displayable(line)) return {};
    Suggestion out;
    QMap<QString, QString> aliases;
    const auto code = transformLine(line, [&](const QString &word) {
        if (!aliases.contains(word)) {
            const auto first = word.front();
            const QString tag = word.contains('"') || word.contains('\'') ? "STR"
                : first.isDigit() ? "NUM" : "ID";
            const auto alias = tag + '_' + QString::number(aliases.size() + 1);
            aliases.insert(word, alias);
            out.symbols.insert(alias, word);
        }
        const auto alias = aliases.value(word);
        ++out.occurrences[alias];
        return alias;
    });
    if (code.isEmpty()) return {};
    for (const auto character : line) {
        if (character != ' ' && character != '\t') break;
        out.indentation += character;
    }
    const auto input = QJsonDocument(QJsonObject{{"diagnostic", diagnostic(cause)}, {"line", code}})
                           .toJson(QJsonDocument::Compact);
    out.prompt = QStringLiteral(
        "Suggest a minimal C++17 / Qt 6 correction for the selected line. "
        "ID_n, NUM_n and STR_n are opaque local tokens. Keep each exactly as often as in the input. "
        "Use only the original placeholders, C++ keywords and punctuation. No new names, literals or comments. "
        "Return only JSON with two strings: explanation (brief reason) and replacement "
        "(the corrected line, or the unchanged input line if uncertain).\n")
        + QString::fromUtf8(input);
    return out;
}

bool Suggestion::decode(const QByteArray &response, QString &explanation, QString &replacement) const
{
    if (prompt.isEmpty() || response.size() > 16384) return false;
    const auto object = QJsonDocument::fromJson(response).object();
    if (object.size() != 2 || !object.value("explanation").isString()
        || !object.value("replacement").isString()) return false;
    const auto why = object.value("explanation").toString().trimmed();
    const auto code = object.value("replacement").toString();

    if (why.isEmpty() || why.size() > 320 || code.trimmed().isEmpty() || code.size() > 4096
        || !Source::displayable(why) || why.contains('\n') || !Source::displayable(code)) return false;
    // Use the same allowlist in both directions. Substitute exactly once:
    // a local identifier may itself look like another alias.
    auto remaining = occurrences;
    const auto result = transformLine(code, [&](const QString &alias) {
        if (--remaining[alias] < 0) return QString();
        return symbols.value(alias);
    });
    if (result.isEmpty() || indentation.size() + result.size() > 8192) return false;
    for (const auto count : std::as_const(remaining))
        if (count != 0) return false;
    explanation = why;
    replacement = indentation + result;
    return true;
}
} // namespace BuildRepair
