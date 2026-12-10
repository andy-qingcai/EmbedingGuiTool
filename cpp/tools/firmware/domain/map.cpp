#include "tools/firmware/domain/map.h"

#include "tools/firmware/domain/errors.h"

#include <QSet>
#include <QStringList>

#include <algorithm>
#include <optional>

namespace egt::firmware {
namespace {

const QString kMemoryMarker = QStringLiteral("Memory Configuration");
const QString kMapMarker = QStringLiteral("Linker script and memory map");

/// Python's str.splitlines(): \r\n, \n and \r all end a line, and a trailing
/// terminator does not create an extra empty line.
QStringList splitLines(const QString &text)
{
    QStringList lines;
    QString current;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r')) {
            if (ch == QLatin1Char('\r') && i + 1 < text.size()
                && text.at(i + 1) == QLatin1Char('\n')) {
                ++i;
            }
            lines.append(current);
            current.clear();
        } else {
            current.append(ch);
        }
    }
    if (!current.isEmpty()) {
        lines.append(current);
    }
    return lines;
}

bool isSpace(QChar ch)
{
    return ch == QLatin1Char(' ') || ch == QLatin1Char('\t');
}

/// Read one whitespace-delimited token starting at `position`; skips leading
/// spaces/tabs. Returns false when the line ends first.
bool readToken(const QString &line, qsizetype &position, QString *token)
{
    while (position < line.size() && isSpace(line.at(position))) {
        ++position;
    }
    if (position >= line.size()) {
        return false;
    }
    const qsizetype start = position;
    while (position < line.size() && !isSpace(line.at(position))) {
        ++position;
    }
    *token = line.mid(start, position - start);
    return true;
}

bool isHexText(const QString &text)
{
    if (text.size() < 3 || !text.startsWith(QLatin1String("0x"))) {
        return false;
    }
    for (qsizetype i = 2; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        const bool digit = (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))
            || (ch >= QLatin1Char('a') && ch <= QLatin1Char('f'))
            || (ch >= QLatin1Char('A') && ch <= QLatin1Char('F'));
        if (!digit) {
            return false;
        }
    }
    return true;
}

bool isDecimalText(const QString &text)
{
    if (text.isEmpty()) {
        return false;
    }
    for (const QChar ch : text) {
        if (ch < QLatin1Char('0') || ch > QLatin1Char('9')) {
            return false;
        }
    }
    return true;
}

/// `0x`-prefixed hex only where a regex demanded it (map sections/symbols).
bool parseHex(const QString &text, quint64 *value)
{
    if (!isHexText(text)) {
        return false;
    }
    bool ok = false;
    const quint64 parsed = text.mid(2).toULongLong(&ok, 16);
    if (!ok) {
        return false;
    }
    *value = parsed;
    return true;
}

/// Regions accept either `0x...` or decimal, like the Python reader.
bool parseMapInt(const QString &text, quint64 *value)
{
    if (text.startsWith(QLatin1String("0x"))) {
        return parseHex(text, value);
    }
    if (!isDecimalText(text)) {
        return false;
    }
    bool ok = false;
    const quint64 parsed = text.toULongLong(&ok, 10);
    if (!ok) {
        return false;
    }
    *value = parsed;
    return true;
}

bool isAsciiIdentifierStart(QChar ch)
{
    return (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z'))
        || (ch >= QLatin1Char('a') && ch <= QLatin1Char('z')) || ch == QLatin1Char('_')
        || ch == QLatin1Char('$');
}

bool isIdentifier(const QString &text)
{
    if (text.isEmpty() || !isAsciiIdentifierStart(text.front())) {
        return false;
    }
    for (qsizetype i = 1; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (!(ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('.')
              || ch == QLatin1Char('$') || ch == QLatin1Char('@'))) {
            return false;
        }
    }
    return true;
}

bool hasWhitespace(const QString &text)
{
    for (const QChar ch : text) {
        if (ch.isSpace()) {
            return true;
        }
    }
    return false;
}

struct ParsedSymbol {
    QString name;
    std::optional<QString> expression;
    bool provides = false;
    std::optional<quint64> size;
};

/// `(name, expression, provides, size)` for a symbol line, or false to skip.
bool parseSymbolRest(const QString &raw, ParsedSymbol *out)
{
    QString rest = raw.trimmed();
    // Python: rest.strip().rstrip(";").strip() — strip only at the very end,
    // without re-trimming between removed semicolons.
    while (rest.endsWith(QLatin1Char(';'))) {
        rest.chop(1);
    }
    rest = rest.trimmed();
    if (rest.isEmpty()) {
        return false;
    }

    // A symbol the linker printed with a size: ``0x10 0x8 name``. An input
    // section contribution has the same shape but is followed by an object
    // file (``0x10 0x8 build/foo.o``); the suffix check keeps those out.
    if (rest.startsWith(QLatin1String("0x"))) {
        qsizetype position = 0;
        QString first;
        QString tail;
        if (readToken(rest, position, &first) && isHexText(first)) {
            tail = rest.mid(position).trimmed();
            if (!tail.isEmpty() && !hasWhitespace(tail) && isIdentifier(tail)) {
                const QString lower = tail.toLower();
                if (lower.endsWith(QLatin1String(".o")) || lower.endsWith(QLatin1String(".obj"))
                    || lower.endsWith(QLatin1String(".a")) || lower.endsWith(QLatin1String(".lib"))) {
                    return false;
                }
                quint64 size = 0;
                if (!parseHex(first, &size)) {
                    return false;
                }
                out->name = tail;
                out->expression.reset();
                out->provides = false;
                out->size = size;
                return true;
            }
        }
        // ``. = ALIGN(4)`` / an input-section contribution: nothing to list.
        return false;
    }

    // The location counter, not a symbol worth listing.
    if (rest.startsWith(QLatin1Char('.'))) {
        return false;
    }

    int provideLength = 0;
    static const QString kProvideHidden = QStringLiteral("PROVIDE_HIDDEN");
    static const QString kProvide = QStringLiteral("PROVIDE");
    if (rest.startsWith(kProvideHidden)) {
        provideLength = static_cast<int>(kProvideHidden.size());
    } else if (rest.startsWith(kProvide)) {
        provideLength = static_cast<int>(kProvide.size());
    }
    if (provideLength > 0) {
        const QString inside = rest.mid(provideLength).trimmed();
        if (inside.startsWith(QLatin1Char('(')) && inside.endsWith(QLatin1Char(')'))) {
            const QString inner = inside.mid(1, inside.size() - 2).trimmed();
            if (inner.isEmpty()) {
                return false;
            }
            QString name;
            QString expression;
            const qsizetype comma = inner.indexOf(QLatin1Char(','));
            if (comma >= 0) {
                name = inner.left(comma);
                expression = inner.mid(comma + 1);
            } else {
                const qsizetype equals = inner.indexOf(QLatin1Char('='));
                if (equals < 0) {
                    return false;
                }
                name = inner.left(equals);
                expression = inner.mid(equals + 1);
            }
            name = name.trimmed();
            if (!isIdentifier(name)) {
                return false;
            }
            out->name = name;
            out->expression = expression.trimmed().isEmpty()
                ? std::nullopt
                : std::optional<QString>(expression.trimmed());
            out->provides = true;
            out->size.reset();
            return true;
        }
        // Not a PROVIDE form: fall through to the assignment parser, which
        // will reject the trailing parenthesis just like the Python regex.
    }

    const qsizetype equals = rest.indexOf(QLatin1Char('='));
    QString name;
    std::optional<QString> expression;
    if (equals >= 0) {
        name = rest.left(equals).trimmed();
        const QString tail = rest.mid(equals + 1).trimmed();
        if (!tail.isEmpty()) {
            expression = tail;
        }
    } else {
        name = rest;
    }
    if (!isIdentifier(name)) {
        return false;
    }
    out->name = name;
    out->expression = expression;
    out->provides = false;
    out->size.reset();
    return true;
}

/// The `Memory Configuration` header row: four exact words.
bool isMemoryHeader(const QString &line)
{
    const QStringList tokens = line.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    return tokens.size() == 4 && tokens.at(0) == QLatin1String("Name")
        && tokens.at(1) == QLatin1String("Origin") && tokens.at(2) == QLatin1String("Length")
        && tokens.at(3) == QLatin1String("Attributes");
}

/// `Name Origin Length [Attributes]` with numeric origin/length.
bool parseRegion(const QString &line,
                 QString *name,
                 quint64 *origin,
                 quint64 *length,
                 QString *attributes)
{
    qsizetype position = 0;
    QString nameToken;
    QString originToken;
    QString lengthToken;
    if (!readToken(line, position, &nameToken) || !readToken(line, position, &originToken)
        || !readToken(line, position, &lengthToken)) {
        return false;
    }
    if (!parseMapInt(originToken, origin) || !parseMapInt(lengthToken, length)) {
        return false;
    }
    *name = nameToken;
    *attributes = line.mid(position).trimmed();
    return true;
}

/// Output sections start at column 0 and carry two `0x` fields.
bool parseSectionLine(const QString &line, QString *name, quint64 *address, quint64 *size)
{
    if (line.isEmpty() || isSpace(line.front())) {
        return false;
    }
    qsizetype position = 0;
    QString nameToken;
    QString addressToken;
    QString sizeToken;
    if (!readToken(line, position, &nameToken) || !readToken(line, position, &addressToken)
        || !readToken(line, position, &sizeToken)) {
        return false;
    }
    if (!parseHex(addressToken, address) || !parseHex(sizeToken, size)) {
        return false;
    }
    *name = nameToken;
    return true;
}

/// Symbol lines are indented and start with a `0x` address.
bool parseSymbolLine(const QString &line, quint64 *address, QString *rest)
{
    if (line.isEmpty() || !isSpace(line.front())) {
        return false;
    }
    const QString trimmed = line.trimmed();
    qsizetype position = 0;
    QString addressToken;
    if (!readToken(trimmed, position, &addressToken) || !isHexText(addressToken)) {
        return false;
    }
    const QString tail = trimmed.mid(position).trimmed();
    if (tail.isEmpty()) {
        return false;
    }
    if (!parseHex(addressToken, address)) {
        return false;
    }
    *rest = tail;
    return true;
}

const QSet<QString> &notSections()
{
    static const QSet<QString> names{QStringLiteral("LOAD"),
                                     QStringLiteral("OUTPUT"),
                                     QStringLiteral("GROUP"),
                                     QStringLiteral("INPUT"),
                                     QStringLiteral("START"),
                                     QStringLiteral("SEARCH_DIR")};
    return names;
}

} // namespace

MapReport parseMap(const QByteArray &data, const QString &path)
{
    const int probe = std::min<int>(static_cast<int>(data.size()), 4096);
    if (data.left(probe).contains('\0')) {
        throw MapError(QStringLiteral("不是文本 MAP 文件：内容里出现了 NUL 字节（像是二进制文件）"),
                       std::optional<int>(1));
    }
    return parseMap(QString::fromUtf8(data), path);
}

MapReport parseMap(const QString &input, const QString &path)
{
    QString text = input;
    while (text.startsWith(QChar(0xFEFF))) {
        text.remove(0, 1);
    }
    const QStringList lines = splitLines(text);
    bool hasText = false;
    for (const QString &line : lines) {
        if (!line.trimmed().isEmpty()) {
            hasText = true;
            break;
        }
    }
    if (!hasText) {
        throw MapError(QStringLiteral("MAP 文件是空的"), std::optional<int>(1));
    }

    QList<MemoryRegion> regions;
    QList<MapSection> sections;
    QList<MapSymbol> symbols;
    bool inMemory = false;
    bool inMap = false;
    bool memoryHeaderSeen = false;
    std::optional<QString> currentSection;

    for (qsizetype index = 0; index < lines.size(); ++index) {
        const QString &line = lines.at(index);
        const int lineno = static_cast<int>(index) + 1;
        const QString stripped = line.trimmed();
        if (stripped.isEmpty()) {
            // Blank lines separate the header from its rows, so they do not
            // end the memory table; the next marker does.
            continue;
        }
        if (stripped == kMemoryMarker) {
            inMemory = true;
            inMap = false;
            memoryHeaderSeen = false;
            continue;
        }
        if (stripped.startsWith(kMapMarker)) {
            inMemory = false;
            inMap = true;
            currentSection.reset();
            continue;
        }

        if (inMemory) {
            if (isMemoryHeader(line)) {
                memoryHeaderSeen = true;
                continue;
            }
            if (!memoryHeaderSeen) {
                continue;
            }
            quint64 origin = 0;
            quint64 length = 0;
            QString attributes;
            QString regionName;
            if (!parseRegion(line, &regionName, &origin, &length, &attributes)) {
                continue;
            }
            MemoryRegion region;
            region.name = regionName;
            region.origin = origin;
            region.length = length;
            region.attributes = attributes;
            region.line = lineno;
            regions.append(region);
            continue;
        }

        if (!inMap) {
            continue;
        }

        QString sectionName;
        quint64 address = 0;
        quint64 size = 0;
        if (parseSectionLine(line, &sectionName, &address, &size)) {
            if (notSections().contains(sectionName) || sectionName.startsWith(QLatin1String("0x"))) {
                continue;
            }
            MapSection section;
            section.name = sectionName;
            section.address = address;
            section.size = size;
            section.line = lineno;
            sections.append(section);
            currentSection = sectionName;
            continue;
        }

        quint64 symbolAddress = 0;
        QString rest;
        if (!parseSymbolLine(line, &symbolAddress, &rest)) {
            continue;
        }
        ParsedSymbol parsed;
        if (!parseSymbolRest(rest, &parsed)) {
            continue;
        }
        MapSymbol symbol;
        symbol.name = parsed.name;
        symbol.address = symbolAddress;
        symbol.size = parsed.size;
        symbol.section = currentSection;
        symbol.expression = parsed.expression;
        symbol.provides = parsed.provides;
        symbol.line = lineno;
        symbols.append(symbol);
    }

    if (regions.isEmpty() && sections.isEmpty() && symbols.isEmpty()) {
        int first = 1;
        for (qsizetype index = 0; index < lines.size(); ++index) {
            if (!lines.at(index).trimmed().isEmpty()) {
                first = static_cast<int>(index) + 1;
                break;
            }
        }
        throw MapError(QStringLiteral("无法识别的 MAP 文件：没有找到 Memory Configuration、"
                                      "Linker script and memory map 或任何段/符号"),
                       std::optional<int>(first));
    }

    QList<MapSymbol> sized;
    for (const MapSymbol &symbol : symbols) {
        if (symbol.size && *symbol.size != 0) {
            sized.append(symbol);
        }
    }
    QList<MapSymbol> topSymbols;
    if (!sized.isEmpty()) {
        std::stable_sort(sized.begin(), sized.end(), [](const MapSymbol &a, const MapSymbol &b) {
            const quint64 aSize = a.size.value_or(0);
            const quint64 bSize = b.size.value_or(0);
            if (aSize != bSize) {
                return aSize > bSize;
            }
            return a.name < b.name;
        });
        topSymbols = sized.mid(0, kTopSymbols);
    } else {
        topSymbols = symbols.mid(0, kTopSymbols);
    }

    quint64 totalSectionSize = 0;
    for (const MapSection &section : sections) {
        totalSectionSize += section.size;
    }

    MapReport report;
    report.path = path;
    report.regions = regions;
    report.sections = sections;
    report.symbols = symbols;
    report.topSymbols = topSymbols;
    report.totalSectionSize = totalSectionSize;
    return report;
}

} // namespace egt::firmware
