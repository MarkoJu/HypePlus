#include "cli.h"
#include "deck.h"
#include "renderer.h"
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QRegularExpression>
#include <QSaveFile>
#include <QtConcurrentMap>
#include <cstdio>

namespace {
struct Problem {
    int slide = 0; // 1-based; 0 for the presentation as a whole.
    int line = 1;
    bool error = true;
    QString message;
};
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) {
    fprintf(stdout, "%s", QJsonDocument(object).toJson().constData());
}
int fail(const QString &message) {
    print(stderr, message);
    return 1;
}
int lineAt(const QString &source, int offset) { return source.left(offset).count('\n') + 1; }
// A slide starts on the blank line after its separator; point at its content,
// or at the separator when there is none.
int firstLine(const QString &source, const Slide &slide) {
    int offset = slide.start;
    while (offset < slide.end && source[offset].isSpace())
        ++offset;
    return lineAt(source, offset < slide.end ? offset : qMax(0, slide.start - 1));
}
int lastLine(const QString &source, const Slide &slide) {
    int offset = slide.end;
    while (offset > slide.start && source[offset - 1].isSpace())
        --offset;
    return lineAt(source, offset);
}
QImage paint(const Deck &deck, int index, int width, QString *warning) {
    QImage image(width, width * 9 / 16, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    auto slidePalette = deck.palette();
    slidePalette["slide_role"] =
        index == 0 ? QStringLiteral("first")
                   : (index > 0 && index == deck.count() - 1 ? QStringLiteral("last") : QStringLiteral("middle"));
    paintSlide(&painter, image.rect(), deck.slide(index), deck.baseDir(), slidePalette, warning);
    return image;
}
QList<Problem> slideProblemsAt(const Deck &deck, const ParsedDeck &parsed, int index) {
    QList<Problem> problems;
    const int line = firstLine(deck.source(), parsed.slides[index]);
    for (const auto &message : slideProblems(deck.slide(index), deck.baseDir()))
        problems << Problem{index + 1, line, true, message};
    if (deck.slide(index).trimmed().isEmpty())
        problems << Problem{index + 1, line, false, "Empty slide"};
    return problems;
}
QList<Problem> findProblems(const Deck &deck) {
    const QString source = deck.source();
    const auto parsed = parseDeck(source);
    // Slide boundaries are unreliable past unfinished front matter or a code fence.
    if (!parsed.error.isEmpty())
        return {Problem{0, lineAt(source, parsed.errorOffset), true, parsed.error}};
    QList<Problem> problems;
    auto headerLine = [&](const QString &key) {
        return lineAt(source, qMax(0, parsed.header.indexOf(QRegularExpression(
                                          "^" + key + ":", QRegularExpression::MultilineOption))));
    };
    if (!scalar(parsed.header, "theme").isEmpty() && !deck.themeNames().contains(deck.themeName()) &&
        scalar(parsed.header, "color_background").isEmpty())
        problems << Problem{0, headerLine("theme"), false,
                            "Theme " + deck.themeName() + " is not installed; using the default colors"};
    QList<int> indices;
    for (int i = 0; i < deck.count(); ++i)
        indices << i;
    // Only painting reveals text that had to shrink too far, so lay out every slide.
    std::function<QList<Problem>(int)> inspect = [&](int index) {
        auto found = slideProblemsAt(deck, parsed, index);
        if (found.isEmpty()) {
            QString warning;
            paint(deck, index, 480, &warning);
            if (!warning.isEmpty())
                found << Problem{index + 1, firstLine(source, parsed.slides[index]), false, warning};
        }
        return found;
    };
    deck.palette(); // Fill the palette cache before the workers share it.
    for (const auto &found : QtConcurrent::blockingMapped<QList<QList<Problem>>>(indices, inspect))
        problems << found;
    return problems;
}
QJsonObject toJson(const Problem &problem) {
    return {{"slide", problem.slide ? QJsonValue(problem.slide) : QJsonValue()},
            {"line", problem.line},
            {"severity", problem.error ? "error" : "warning"},
            {"message", problem.message}};
}
QString toText(const QString &path, const Problem &problem) {
    return QString("%1:%2: %3%4: %5")
        .arg(path)
        .arg(problem.line)
        .arg(problem.slide ? QString("slide %1 ").arg(problem.slide) : QString())
        .arg(problem.error ? "error" : "warning", problem.message);
}
// The headline, or else the first line of text, or else of code. Fences close as in parseDeck.
QString slideTitle(const QString &text) {
    static const QRegularExpression fenceRe("^(`{3,}|~{3,})(.*)$");
    QString first, code, fence;
    for (const auto &raw : text.split('\n')) {
        const QString line = raw.trimmed();
        const auto match = fenceRe.match(line);
        const QString run = match.captured(1);
        if (match.hasMatch() && fence.isEmpty())
            fence = run;
        else if (match.hasMatch() && run[0] == fence[0] && run.size() >= fence.size() &&
                 match.captured(2).trimmed().isEmpty())
            fence.clear();
        else if (!fence.isEmpty() && code.isEmpty())
            code = line;
        else if (fence.isEmpty() && line.startsWith('#'))
            return line.mid(line.indexOf(' ') + 1).trimmed();
        else if (fence.isEmpty() && first.isEmpty())
            first = QString(line).remove(QRegularExpression(R"(^(>|[-*+]|\d+\.)\s+|\\$)")).trimmed();
    }
    return first.isEmpty() ? code : first;
}

struct Command {
    QCommandLineParser parser;
    Command(const QString &name, const QString &description, bool presentation = true) {
        parser.setApplicationDescription(description);
        parser.addHelpOption();
        parser.addPositionalArgument(name, description, name);
        if (presentation)
            parser.addPositionalArgument("presentation", "Markdown presentation", "<presentation>");
    }
    void json() { parser.addOption({"json", "Print the result as JSON"}); }
    QString argument(int index) const { return parser.positionalArguments().value(index); }
    // Commands never touch the editor's memory of the last presentation.
    bool load(Deck &deck) const {
        if (argument(1).isEmpty()) {
            print(stderr, "Name a Markdown presentation.");
            return false;
        }
        if (!deck.loadPath(argument(1), false)) {
            print(stderr, argument(1) + ": " + deck.status());
            return false;
        }
        return true;
    }
};

int check(const QStringList &arguments) {
    Command command("check", "Report every problem in a presentation, with its slide and line.");
    command.json();
    command.parser.process(arguments);
    Deck deck;
    if (!command.load(deck))
        return 1;
    const auto problems = findProblems(deck);
    int errors = 0;
    for (const auto &problem : problems)
        errors += problem.error;
    if (command.parser.isSet("json")) {
        QJsonArray list;
        for (const auto &problem : problems)
            list << toJson(problem);
        print({{"ok", errors == 0}, {"slides", deck.count()}, {"problems", list}});
        return errors ? 1 : 0;
    }
    for (const auto &problem : problems)
        print(problem.error ? stderr : stdout, toText(command.argument(1), problem));
    const int warnings = problems.size() - errors;
    print(stdout, QString("%1 slides, %2 errors, %3 warnings").arg(deck.count()).arg(errors).arg(warnings));
    return errors ? 1 : 0;
}

int slides(const QStringList &arguments) {
    Command command("slides", "Outline the slides: number, lines, headline, and media.");
    command.json();
    command.parser.process(arguments);
    Deck deck;
    if (!command.load(deck))
        return 1;
    const auto parsed = parseDeck(deck.source());
    QJsonArray list;
    for (int i = 0; i < parsed.slides.size(); ++i) {
        const auto media = parseMedia(parsed.slides[i].source, deck.baseDir());
        const int first = firstLine(deck.source(), parsed.slides[i]);
        const int last = qMax(first, lastLine(deck.source(), parsed.slides[i]));
        const QString title = slideTitle(media.text);
        list << QJsonObject{{"slide", i + 1}, {"line", first}, {"endLine", last}, {"title", title},
                            {"media", media.file.isEmpty() ? QJsonValue() : QJsonValue(media.file)}};
        if (!command.parser.isSet("json"))
            print(stdout, QString("%1  %2  %3%4")
                              .arg(i + 1, 3)
                              .arg(QString("%1-%2").arg(first).arg(last), -9)
                              .arg(title.isEmpty() ? "(no text)" : title,
                                   media.file.isEmpty() ? QString() : "  [" + media.file + "]"));
    }
    if (command.parser.isSet("json"))
        print({{"title", deck.title()}, {"theme", deck.themeName()}, {"font", deck.fontName()}, {"slides", list}});
    return 0;
}

int render(const QStringList &arguments) {
    Command command("render", "Render one slide to a PNG, or every slide to a directory with slides.json.");
    command.parser.addOption({"slide", "Render only this slide (1-based)", "number"});
    command.parser.addOption({{"o", "output"}, "PNG file for one slide, or directory for all (default: "
                                               "slide-NNN.png, or slides/)", "path"});
    command.parser.addOption({"width", "Image width in pixels (default: 1920)", "pixels", "1920"});
    command.json();
    command.parser.process(arguments);
    Deck deck;
    if (!command.load(deck))
        return 1;
    const int width = command.parser.value("width").toInt();
    if (width < 160 || width > 7680)
        return fail("Width must be between 160 and 7680.");
    const bool json = command.parser.isSet("json");
    QString output = command.parser.value("output");
    if (!command.parser.isSet("slide")) {
        if (output.isEmpty())
            output = "slides";
        if (!deck.renderImages(output, width))
            return fail(deck.status());
        if (json)
            print({{"directory", QFileInfo(output).absoluteFilePath()},
                   {"manifest", QFileInfo(output + "/slides.json").absoluteFilePath()},
                   {"slides", deck.count()}});
        else
            print(stdout, QString("Rendered %1 slides to %2").arg(deck.count()).arg(output));
        return 0;
    }
    const int number = command.parser.value("slide").toInt();
    const auto parsed = parseDeck(deck.source());
    if (!parsed.error.isEmpty())
        return fail(QString("%1:%2: %3").arg(command.argument(1)).arg(lineAt(deck.source(), parsed.errorOffset))
                        .arg(parsed.error));
    if (number < 1 || number > deck.count())
        return fail(QString("Slide %1 does not exist; there are %2 slides.").arg(number).arg(deck.count()));
    const QString name = QString("slide-%1.png").arg(number, 3, 10, QChar('0'));
    if (output.isEmpty())
        output = name;
    else if (QFileInfo(output).isDir())
        output = QDir(output).filePath(name);
    const QString target = QFileInfo(output).canonicalFilePath();
    if (!target.isEmpty() && target == QFileInfo(deck.path()).canonicalFilePath())
        return fail("Choose an output other than the presentation itself.");
    QDir().mkpath(QFileInfo(output).absolutePath());
    // A slide with problems still renders, with the problems on a banner, so it can be looked at.
    const auto problems = slideProblemsAt(deck, parsed, number - 1);
    QString warning;
    const QImage image = paint(deck, number - 1, width, &warning);
    // Written beside and renamed over, so an existing file, or a hard link to the
    // presentation, is replaced rather than overwritten in place.
    QSaveFile file(output);
    if (!file.open(QIODevice::WriteOnly) || !image.save(&file, "PNG") || !file.commit())
        return fail("Could not save " + output);
    int errors = 0;
    QJsonArray list;
    for (const auto &problem : problems) {
        errors += problem.error;
        list << toJson(problem);
        if (!json)
            print(stderr, toText(command.argument(1), problem));
    }
    if (problems.isEmpty() && !warning.isEmpty()) {
        const Problem problem{number, firstLine(deck.source(), parsed.slides[number - 1]), false, warning};
        list << toJson(problem);
        if (!json)
            print(stderr, toText(command.argument(1), problem));
    }
    if (json)
        print({{"slide", number}, {"image", QFileInfo(output).absoluteFilePath()}, {"width", image.width()},
               {"height", image.height()}, {"problems", list}});
    else
        print(stdout, "Rendered " + output);
    return errors ? 1 : 0;
}

int exportDeck(const QStringList &arguments) {
    Command command("export", "Export a presentation as PDF or PowerPoint, chosen by the file extension.");
    command.parser.addPositionalArgument("output", "File ending in .pdf or .pptx", "<output>");
    command.json();
    command.parser.process(arguments);
    const QString output = command.argument(2);
    const QString format = QFileInfo(output).suffix().toLower();
    if (format != "pdf" && format != "pptx")
        return fail("Name an output file ending in .pdf or .pptx.");
    Deck deck;
    if (!command.load(deck))
        return 1;
    QDir().mkpath(QFileInfo(output).absolutePath());
    if (!(format == "pdf" ? deck.exportPdf(output) : deck.exportPptx(output)))
        return fail(deck.status());
    if (command.parser.isSet("json"))
        print({{"output", QFileInfo(output).absoluteFilePath()}, {"format", format}, {"slides", deck.count()}});
    else
        print(stdout, deck.status());
    return 0;
}

int create(const QStringList &arguments) {
    Command command("new", "Start a presentation, with images/ and videos/ beside it.");
    command.parser.addOption({"title", "Presentation title (default: the file name)", "title"});
    command.parser.addOption({"theme", "Installed theme; see hype themes (default: the current Omarchy theme)", "name"});
    command.parser.addOption({"font", "Installed font family (default: JetBrains Mono)", "family"});
    command.json();
    command.parser.process(arguments);
    const QString path = command.argument(1);
    if (path.isEmpty())
        return fail("Name the Markdown file to create.");
    if (QFileInfo::exists(path))
        return fail(path + " already exists.");
    Deck deck;
    const QString theme = command.parser.value("theme");
    if (!theme.isEmpty() && !deck.themeNames().contains(theme))
        return fail("Theme " + theme + " is not installed. Installed: " + deck.themeNames().join(", "));
    const QString font = command.parser.value("font");
    if (!font.isEmpty() && font != deck.fontName() && !deck.fontNames().contains(font))
        return fail("Font " + font + " is not installed.");
    // Choosing a theme also records its colors, so the file renders the same anywhere.
    deck.chooseTheme(theme.isEmpty() ? deck.themeName() : theme);
    if (!font.isEmpty())
        deck.chooseFont(font);
    const QString title = command.parser.isSet("title") ? command.parser.value("title")
                                                        : QFileInfo(path).completeBaseName();
    const auto parsed = parseDeck(deck.source());
    const QString source = setScalar(parsed.header, "title", title) + "\n# " + title + "\n";
    const QDir directory = QFileInfo(path).absoluteDir();
    if (!directory.mkpath("images") || !directory.mkpath("videos"))
        return fail("Could not create " + directory.path());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(source.toUtf8()) < 0 || !file.commit())
        return fail(path + ": " + file.errorString());
    if (command.parser.isSet("json"))
        print({{"presentation", QFileInfo(path).absoluteFilePath()}, {"title", title}, {"theme", deck.themeName()}});
    else
        print(stdout, "Created " + path);
    return 0;
}

int themes(const QStringList &arguments) {
    Command command("themes", "List the installed themes.", false);
    command.json();
    command.parser.process(arguments);
    const Deck deck;
    if (command.parser.isSet("json"))
        print({{"themes", QJsonArray::fromStringList(deck.themeNames())}, {"default", deck.themeName()}});
    else
        for (const auto &name : deck.themeNames())
            print(stdout, name);
    return 0;
}

static QJsonObject themeDetailsJson(const Deck &deck, const QString &name) {
    const QString target = name.isEmpty() ? deck.themeName() : name;
    const QVariantMap map = deck.themeColors(target);
    QJsonObject colorsObj;
    for (const QString &key : {QStringLiteral("background"), QStringLiteral("foreground"),
                               QStringLiteral("accent"), QStringLiteral("cyan"),
                               QStringLiteral("magenta"), QStringLiteral("yellow"),
                               QStringLiteral("green"), QStringLiteral("red"),
                               QStringLiteral("dark_foreground"), QStringLiteral("accent_bar")}) {
        colorsObj[key] = map.value(key).toString();
    }
    return {
        {"theme", target},
        {"installed", deck.themeNames().contains(target)},
        {"colors", colorsObj},
        {"first_slide_background", map.value("first_slide_background").toString()},
        {"middle_slides_background", map.value("middle_slides_background").toString()},
        {"last_slide_background", map.value("last_slide_background").toString()},
        {"heading_emphasis", map.value("heading_emphasis").toString()}
    };
}

int themeCommand(const QStringList &arguments) {
    Command command("theme", "Inspect, create, or edit a theme (colors, First/Middle/Last slide backgrounds, heading emphasis).", false);
    command.parser.addPositionalArgument("action", "show [name] or save <name>", "[show|save]");
    command.parser.addPositionalArgument("name", "Theme name", "[name]");
    command.parser.addOption({"from", "Base theme to copy initial colors and backgrounds from", "theme"});
    command.parser.addOption({"background", "Slide background hex color (#rrggbb)", "hex"});
    command.parser.addOption({"foreground", "Body text hex color (#rrggbb)", "hex"});
    command.parser.addOption({"accent", "Headings & bold hex color (#rrggbb)", "hex"});
    command.parser.addOption({"cyan", "Subheadings & symbols hex color (#rrggbb)", "hex"});
    command.parser.addOption({"magenta", "Code keywords hex color (#rrggbb)", "hex"});
    command.parser.addOption({"yellow", "Code types & classes hex color (#rrggbb)", "hex"});
    command.parser.addOption({"green", "Code strings hex color (#rrggbb)", "hex"});
    command.parser.addOption({"red", "Numbers & variables hex color (#rrggbb)", "hex"});
    command.parser.addOption({"dark-foreground", "Code comments & captions hex color (#rrggbb)", "hex"});
    command.parser.addOption({"first-bg", "First slide background directive (or 'none' to clear)", "directive"});
    command.parser.addOption({"middle-bg", "Middle slides background directive (or 'none' to clear)", "directive"});
    command.parser.addOption({"last-bg", "Last slide background directive (or 'none' to clear)", "directive"});
    command.parser.addOption({"heading-emphasis", "Comma-separated heading prefixes for accent bar (or 'none')", "prefixes"});
    command.parser.addOption({"accent-bar", "Heading emphasis bar hex color (#rrggbb)", "hex"});
    command.parser.addOption({"apply", "Apply the saved theme to this presentation file", "presentation"});
    command.json();
    command.parser.process(arguments);

    Deck deck;
    const QString arg1 = command.argument(1);
    const QString arg2 = command.argument(2);
    const bool json = command.parser.isSet("json");

    if (arg1.isEmpty() || arg1 == "show") {
        const QString target = arg1 == "show" ? (arg2.isEmpty() ? deck.themeName() : arg2) : deck.themeName();
        const QJsonObject info = themeDetailsJson(deck, target);
        if (json) {
            print(info);
        } else {
            const QJsonObject c = info["colors"].toObject();
            print(stdout, QString("theme: %1 (%2)").arg(info["theme"].toString(),
                                                        info["installed"].toBool() ? "installed" : "default fallback"));
            for (const QString &k : {"background", "foreground", "accent", "cyan", "magenta",
                                     "yellow", "green", "red", "dark_foreground", "accent_bar"})
                print(stdout, QString("  %1 = \"%2\"").arg(k, c[k].toString()));
            print(stdout, QString("  first_slide_background = \"%1\"").arg(info["first_slide_background"].toString()));
            print(stdout, QString("  middle_slides_background = \"%1\"").arg(info["middle_slides_background"].toString()));
            print(stdout, QString("  last_slide_background = \"%1\"").arg(info["last_slide_background"].toString()));
            print(stdout, QString("  heading_emphasis = \"%1\"").arg(info["heading_emphasis"].toString()));
        }
        return 0;
    }

    if (arg1 != "save") {
        // Shorthand: `hype theme <name> [--json]` shows `<name>`.
        const QJsonObject info = themeDetailsJson(deck, arg1);
        if (json) {
            print(info);
        } else {
            const QJsonObject c = info["colors"].toObject();
            print(stdout, QString("theme: %1 (%2)").arg(info["theme"].toString(),
                                                        info["installed"].toBool() ? "installed" : "default fallback"));
            for (const QString &k : {"background", "foreground", "accent", "cyan", "magenta",
                                     "yellow", "green", "red", "dark_foreground", "accent_bar"})
                print(stdout, QString("  %1 = \"%2\"").arg(k, c[k].toString()));
            print(stdout, QString("  first_slide_background = \"%1\"").arg(info["first_slide_background"].toString()));
            print(stdout, QString("  middle_slides_background = \"%1\"").arg(info["middle_slides_background"].toString()));
            print(stdout, QString("  last_slide_background = \"%1\"").arg(info["last_slide_background"].toString()));
            print(stdout, QString("  heading_emphasis = \"%1\"").arg(info["heading_emphasis"].toString()));
        }
        return 0;
    }

    const QString targetName = arg2.trimmed().toLower();
    if (targetName.isEmpty())
        return fail("Name the theme to save: hype theme save <name> [options]");
    const QString baseTheme = command.parser.isSet("from")
                                  ? command.parser.value("from")
                                  : (deck.themeNames().contains(targetName) ? targetName : deck.themeName());
    QVariantMap colors = deck.themeColors(baseTheme);
    const QList<QPair<QString, QString>> colorFlags{
        {"background", "background"},           {"foreground", "foreground"},
        {"accent", "accent"},                   {"cyan", "cyan"},
        {"magenta", "magenta"},                 {"yellow", "yellow"},
        {"green", "green"},                     {"red", "red"},
        {"dark-foreground", "dark_foreground"}, {"accent-bar", "accent_bar"}};
    for (const auto &[flag, key] : colorFlags) {
        if (command.parser.isSet(flag))
            colors[key] = command.parser.value(flag);
    }
    auto cleanSpec = [](const QString &v) {
        return v.trimmed().toLower() == "none" ? QString() : v.trimmed();
    };
    if (command.parser.isSet("first-bg"))
        colors["first_slide_background"] = cleanSpec(command.parser.value("first-bg"));
    if (command.parser.isSet("middle-bg"))
        colors["middle_slides_background"] = cleanSpec(command.parser.value("middle-bg"));
    if (command.parser.isSet("last-bg"))
        colors["last_slide_background"] = cleanSpec(command.parser.value("last-bg"));
    if (command.parser.isSet("heading-emphasis"))
        colors["heading_emphasis"] = cleanSpec(command.parser.value("heading-emphasis"));

    const QString err = deck.saveTheme(targetName, colors);
    if (!err.isEmpty())
        return fail(err);

    QString appliedPath;
    if (command.parser.isSet("apply")) {
        const QString presPath = command.parser.value("apply");
        Deck targetDeck;
        if (!targetDeck.loadPath(presPath, false))
            return fail(presPath + ": " + targetDeck.status());
        targetDeck.chooseTheme(targetName);
        if (!targetDeck.savePath(presPath))
            return fail(presPath + ": " + targetDeck.status());
        appliedPath = QFileInfo(presPath).absoluteFilePath();
    }

    QJsonObject result = themeDetailsJson(deck, targetName);
    result["ok"] = true;
    if (!appliedPath.isEmpty())
        result["applied_to"] = appliedPath;
    if (json)
        print(result);
    else
        print(stdout, "Saved theme " + targetName + (appliedPath.isEmpty() ? QString() : " and applied to " + appliedPath));
    return 0;
}

static QJsonArray mcpToolDefinitions() {
    auto prop = [](const QString &type, const QString &desc) {
        return QJsonObject{{"type", type}, {"description", desc}};
    };
    return QJsonArray{
        QJsonObject{
            {"name", "hype_format_guide"},
            {"description", "Return the complete Hype+ Markdown presentation and Theme Studio format guide."},
            {"inputSchema", QJsonObject{{"type", "object"}, {"properties", QJsonObject{}}}}
        },
        QJsonObject{
            {"name", "hype_list_themes"},
            {"description", "List all installed Hype+ themes and the default theme, optionally including full color and background details."},
            {"inputSchema", QJsonObject{
                {"type", "object"},
                {"properties", QJsonObject{
                    {"include_details", prop("boolean", "Include full color and background settings for each theme")}
                }}
            }}
        },
        QJsonObject{
            {"name", "hype_get_theme"},
            {"description", "Inspect all 9 semantic color roles, First/Middle/Last slide backgrounds, and Heading Emphasis Bar settings for a theme."},
            {"inputSchema", QJsonObject{
                {"type", "object"},
                {"properties", QJsonObject{
                    {"name", prop("string", "Theme name (e.g. 'lecture', 'tokyo-night')")}
                }}
            }}
        },
        QJsonObject{
            {"name", "hype_save_theme"},
            {"description", "Create a new Hype+ theme or edit an existing theme in place, including all 9 semantic color roles, First/Middle/Last slide automatic backgrounds (images and/or footer/header text), and Heading Emphasis Bar prefixes."},
            {"inputSchema", QJsonObject{
                {"type", "object"},
                {"required", QJsonArray{"name"}},
                {"properties", QJsonObject{
                    {"name", prop("string", "Lowercase theme name (letters, numbers, hyphens, underscores)")},
                    {"base_theme", prop("string", "Optional existing theme name to inherit unspecified colors/backgrounds from")},
                    {"background", prop("string", "Slide background hex color (#rrggbb)")},
                    {"foreground", prop("string", "Body text hex color (#rrggbb)")},
                    {"accent", prop("string", "Headings (# H1) & bold text hex color (#rrggbb)")},
                    {"cyan", prop("string", "Subheadings (## H2-H6) & code symbols hex color (#rrggbb)")},
                    {"magenta", prop("string", "Code keywords hex color (#rrggbb)")},
                    {"yellow", prop("string", "Code types & classes hex color (#rrggbb)")},
                    {"green", prop("string", "Code strings hex color (#rrggbb)")},
                    {"red", prop("string", "Numbers & variables hex color (#rrggbb)")},
                    {"dark_foreground", prop("string", "Code comments & muted captions hex color (#rrggbb)")},
                    {"first_slide_background", prop("string", "Slide 1 automatic background directive, e.g. '![position=top size=20%](logos.png) | ![position=top-left size=6%](orange-bar.png)', or 'none' to clear")},
                    {"middle_slides_background", prop("string", "Slides 2..N-1 automatic background directive, e.g. '[position=bottom-left size=20px] Footer text' or '![position=top-right size=8%](logo.png)', or 'none' to clear")},
                    {"last_slide_background", prop("string", "Last slide automatic background directive, or 'none' to clear")},
                    {"heading_emphasis", prop("string", "Comma-separated heading prefixes that get an accent bar above them (e.g. '### PART, ### SUPPLEMENT'), or 'none' to disable")},
                    {"accent_bar", prop("string", "Heading emphasis bar hex color (#rrggbb), e.g. '#e89005'")},
                    {"apply_to_presentation", prop("string", "Optional path to a .md presentation file to immediately apply the saved theme to")}
                }}
            }}
        },
        QJsonObject{
            {"name", "hype_create_presentation"},
            {"description", "Create a new Hype+ Markdown presentation with images/ and videos/ directories beside it."},
            {"inputSchema", QJsonObject{
                {"type", "object"},
                {"required", QJsonArray{"presentation"}},
                {"properties", QJsonObject{
                    {"presentation", prop("string", "Path to the new .md presentation file")},
                    {"title", prop("string", "Presentation title")},
                    {"theme", prop("string", "Installed theme name (e.g. 'lecture', 'tokyo-night')")},
                    {"font", prop("string", "Installed font family")}
                }}
            }}
        },
        QJsonObject{
            {"name", "hype_apply_theme"},
            {"description", "Apply an installed theme (and optional title, font, or per-presentation background overrides) to an existing presentation .md file."},
            {"inputSchema", QJsonObject{
                {"type", "object"},
                {"required", QJsonArray{"presentation", "theme"}},
                {"properties", QJsonObject{
                    {"presentation", prop("string", "Path to the .md presentation file")},
                    {"theme", prop("string", "Installed theme name to apply")},
                    {"title", prop("string", "Optional new presentation title")},
                    {"font", prop("string", "Optional installed font family")},
                    {"first_slide_background", prop("string", "Optional front-matter override for Slide 1 background")},
                    {"middle_slides_background", prop("string", "Optional front-matter override for Slides 2..N-1 background")},
                    {"last_slide_background", prop("string", "Optional front-matter override for Last Slide background")},
                    {"heading_emphasis", prop("string", "Optional front-matter override for heading emphasis prefixes")}
                }}
            }}
        },
        QJsonObject{
            {"name", "hype_outline_slides"},
            {"description", "Outline all slides in a presentation with 1-based slide numbers, start/end lines, headlines, and media files."},
            {"inputSchema", QJsonObject{
                {"type", "object"},
                {"required", QJsonArray{"presentation"}},
                {"properties", QJsonObject{
                    {"presentation", prop("string", "Path to the .md presentation file")}
                }}
            }}
        },
        QJsonObject{
            {"name", "hype_get_slide"},
            {"description", "Read the Markdown source, speaker notes, headline, and media info for a 1-based slide number."},
            {"inputSchema", QJsonObject{
                {"type", "object"},
                {"required", QJsonArray{"presentation", "slide"}},
                {"properties", QJsonObject{
                    {"presentation", prop("string", "Path to the .md presentation file")},
                    {"slide", prop("integer", "1-based slide number")}
                }}
            }}
        },
        QJsonObject{
            {"name", "hype_edit_slide"},
            {"description", "Replace, insert before/after, append, or delete a slide by 1-based slide number in a presentation .md file."},
            {"inputSchema", QJsonObject{
                {"type", "object"},
                {"required", QJsonArray{"presentation", "action"}},
                {"properties", QJsonObject{
                    {"presentation", prop("string", "Path to the .md presentation file")},
                    {"action", prop("string", "One of: 'replace', 'insert_after', 'insert_before', 'append', 'delete'")},
                    {"slide", prop("integer", "1-based target slide number (required for replace, insert_after, insert_before, delete)")},
                    {"markdown", prop("string", "Markdown content for the slide (required for replace, insert_after, insert_before, append)")}
                }}
            }}
        },
        QJsonObject{
            {"name", "hype_check_presentation"},
            {"description", "Validate a presentation and lay out every slide to report missing media, directive errors, unclosed fences, or cramped text (<24px)."},
            {"inputSchema", QJsonObject{
                {"type", "object"},
                {"required", QJsonArray{"presentation"}},
                {"properties", QJsonObject{
                    {"presentation", prop("string", "Path to the .md presentation file")}
                }}
            }}
        },
        QJsonObject{
            {"name", "hype_render_slide"},
            {"description", "Render one slide (or all slides) of a presentation to PNG so you can visually inspect the layout."},
            {"inputSchema", QJsonObject{
                {"type", "object"},
                {"required", QJsonArray{"presentation"}},
                {"properties", QJsonObject{
                    {"presentation", prop("string", "Path to the .md presentation file")},
                    {"slide", prop("integer", "Optional 1-based slide number to render; omit to render all slides")},
                    {"output", prop("string", "Output PNG file path (for one slide) or directory (for all slides)")},
                    {"width", prop("integer", "Image width in pixels (160..7680, default 1920)")}
                }}
            }}
        },
        QJsonObject{
            {"name", "hype_export_presentation"},
            {"description", "Export a presentation to PDF (.pdf) or PowerPoint (.pptx)."},
            {"inputSchema", QJsonObject{
                {"type", "object"},
                {"required", QJsonArray{"presentation", "output"}},
                {"properties", QJsonObject{
                    {"presentation", prop("string", "Path to the .md presentation file")},
                    {"output", prop("string", "Output file path ending in .pdf or .pptx")}
                }}
            }}
        }
    };
}

static QJsonObject mcpToolCall(const QString &name, const QJsonObject &args) {
    auto reply = [](const QJsonObject &payload, bool isError = false) {
        const QString text = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Indented));
        return QJsonObject{
            {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}},
            {"structuredContent", payload},
            {"isError", isError}
        };
    };
    auto failReply = [&](const QString &msg) {
        return reply(QJsonObject{{"ok", false}, {"error", msg}}, true);
    };

    if (name == "hype_format_guide") {
        QFile guide(":/format.md");
        if (!guide.open(QIODevice::ReadOnly))
            return failReply("Could not read bundled format.md");
        const QString text = QString::fromUtf8(guide.readAll());
        return QJsonObject{
            {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}},
            {"isError", false}
        };
    }

    if (name == "hype_list_themes") {
        Deck deck;
        QJsonObject out{
            {"themes", QJsonArray::fromStringList(deck.themeNames())},
            {"default", deck.themeName()}
        };
        if (args.value("include_details").toBool()) {
            QJsonObject details;
            for (const QString &t : deck.themeNames())
                details[t] = themeDetailsJson(deck, t);
            out["details"] = details;
        }
        return reply(out);
    }

    if (name == "hype_get_theme") {
        Deck deck;
        return reply(themeDetailsJson(deck, args.value("name").toString()));
    }

    if (name == "hype_save_theme") {
        Deck deck;
        const QString targetName = args.value("name").toString().trimmed().toLower();
        if (targetName.isEmpty())
            return failReply("Theme 'name' is required.");
        const QString baseTheme = args.contains("base_theme") && !args.value("base_theme").toString().isEmpty()
                                      ? args.value("base_theme").toString()
                                      : (deck.themeNames().contains(targetName) ? targetName : deck.themeName());
        QVariantMap colors = deck.themeColors(baseTheme);
        for (const QString &key : {QStringLiteral("background"), QStringLiteral("foreground"),
                                   QStringLiteral("accent"), QStringLiteral("cyan"),
                                   QStringLiteral("magenta"), QStringLiteral("yellow"),
                                   QStringLiteral("green"), QStringLiteral("red"),
                                   QStringLiteral("dark_foreground"), QStringLiteral("accent_bar")}) {
            if (args.contains(key) && !args.value(key).toString().trimmed().isEmpty())
                colors[key] = args.value(key).toString().trimmed();
        }
        for (const QString &bgKey : {QStringLiteral("first_slide_background"),
                                     QStringLiteral("middle_slides_background"),
                                     QStringLiteral("last_slide_background"),
                                     QStringLiteral("heading_emphasis")}) {
            if (args.contains(bgKey)) {
                const QString v = args.value(bgKey).toString().trimmed();
                colors[bgKey] = v.toLower() == "none" ? QString() : v;
            }
        }
        const QString err = deck.saveTheme(targetName, colors);
        if (!err.isEmpty())
            return failReply(err);

        QJsonObject res = themeDetailsJson(deck, targetName);
        res["ok"] = true;
        const QString applyPath = args.value("apply_to_presentation").toString().trimmed();
        if (!applyPath.isEmpty()) {
            Deck targetDeck;
            if (!targetDeck.loadPath(applyPath, false))
                return failReply(applyPath + ": " + targetDeck.status());
            targetDeck.chooseTheme(targetName);
            if (!targetDeck.savePath(applyPath))
                return failReply(applyPath + ": " + targetDeck.status());
            res["applied_to"] = QFileInfo(applyPath).absoluteFilePath();
        }
        return reply(res);
    }

    if (name == "hype_create_presentation") {
        const QString path = args.value("presentation").toString().trimmed();
        if (path.isEmpty())
            return failReply("'presentation' path is required.");
        if (QFileInfo::exists(path))
            return failReply(path + " already exists.");
        Deck deck;
        const QString theme = args.value("theme").toString().trimmed();
        if (!theme.isEmpty() && !deck.themeNames().contains(theme))
            return failReply("Theme " + theme + " is not installed. Installed: " + deck.themeNames().join(", "));
        const QString font = args.value("font").toString().trimmed();
        if (!font.isEmpty() && font != deck.fontName() && !deck.fontNames().contains(font))
            return failReply("Font " + font + " is not installed.");
        deck.chooseTheme(theme.isEmpty() ? deck.themeName() : theme);
        if (!font.isEmpty())
            deck.chooseFont(font);
        const QString title = args.contains("title") && !args.value("title").toString().isEmpty()
                                  ? args.value("title").toString()
                                  : QFileInfo(path).completeBaseName();
        const auto parsed = parseDeck(deck.source());
        const QString source = setScalar(parsed.header, "title", title) + "\n# " + title + "\n";
        const QDir directory = QFileInfo(path).absoluteDir();
        if (!directory.mkpath("images") || !directory.mkpath("videos"))
            return failReply("Could not create " + directory.path());
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(source.toUtf8()) < 0 || !file.commit())
            return failReply(path + ": " + file.errorString());
        return reply({{"ok", true},
                      {"presentation", QFileInfo(path).absoluteFilePath()},
                      {"title", title},
                      {"theme", deck.themeName()}});
    }

    if (name == "hype_apply_theme") {
        const QString path = args.value("presentation").toString().trimmed();
        const QString theme = args.value("theme").toString().trimmed();
        if (path.isEmpty() || theme.isEmpty())
            return failReply("Both 'presentation' and 'theme' are required.");
        Deck deck;
        if (!deck.loadPath(path, false))
            return failReply(path + ": " + deck.status());
        if (!deck.themeNames().contains(theme))
            return failReply("Theme " + theme + " is not installed. Installed: " + deck.themeNames().join(", "));
        deck.chooseTheme(theme);
        const QString font = args.value("font").toString().trimmed();
        if (!font.isEmpty()) {
            if (!deck.fontNames().contains(font))
                return failReply("Font " + font + " is not installed.");
            deck.chooseFont(font);
        }
        auto parsed = parseDeck(deck.source());
        QString header = parsed.header;
        if (args.contains("title") && !args.value("title").toString().isEmpty())
            header = setScalar(header, "title", args.value("title").toString());
        for (const QString &k : {QStringLiteral("first_slide_background"),
                                 QStringLiteral("middle_slides_background"),
                                 QStringLiteral("last_slide_background"),
                                 QStringLiteral("heading_emphasis")}) {
            if (args.contains(k))
                header = setScalar(header, k, args.value(k).toString());
        }
        if (header != parsed.header)
            deck.editSource(header + deck.source().mid(parsed.header.size()));
        if (!deck.savePath(path))
            return failReply(path + ": " + deck.status());
        return reply({{"ok", true},
                      {"presentation", QFileInfo(path).absoluteFilePath()},
                      {"theme", deck.themeName()},
                      {"title", deck.title()},
                      {"font", deck.fontName()}});
    }

    if (name == "hype_outline_slides") {
        const QString path = args.value("presentation").toString().trimmed();
        Deck deck;
        if (path.isEmpty() || !deck.loadPath(path, false))
            return failReply(path.isEmpty() ? "Name a Markdown presentation." : (path + ": " + deck.status()));
        const auto parsed = parseDeck(deck.source());
        QJsonArray list;
        for (int i = 0; i < parsed.slides.size(); ++i) {
            const auto media = parseMedia(parsed.slides[i].source, deck.baseDir());
            const int first = firstLine(deck.source(), parsed.slides[i]);
            const int last = qMax(first, lastLine(deck.source(), parsed.slides[i]));
            list << QJsonObject{{"slide", i + 1},
                                {"line", first},
                                {"endLine", last},
                                {"title", slideTitle(media.text)},
                                {"media", media.file.isEmpty() ? QJsonValue() : QJsonValue(media.file)}};
        }
        return reply({{"title", deck.title()},
                      {"theme", deck.themeName()},
                      {"font", deck.fontName()},
                      {"count", deck.count()},
                      {"slides", list}});
    }

    if (name == "hype_get_slide") {
        const QString path = args.value("presentation").toString().trimmed();
        const int number = args.value("slide").toInt();
        Deck deck;
        if (path.isEmpty() || !deck.loadPath(path, false))
            return failReply(path.isEmpty() ? "Name a Markdown presentation." : (path + ": " + deck.status()));
        if (number < 1 || number > deck.count())
            return failReply(QString("Slide %1 does not exist; there are %2 slides.").arg(number).arg(deck.count()));
        const auto parsed = parseDeck(deck.source());
        const auto &s = parsed.slides[number - 1];
        const auto media = parseMedia(s.source, deck.baseDir());
        deck.select(number - 1);
        return reply({{"slide", number},
                      {"count", deck.count()},
                      {"line", firstLine(deck.source(), s)},
                      {"endLine", qMax(firstLine(deck.source(), s), lastLine(deck.source(), s))},
                      {"title", slideTitle(media.text)},
                      {"markdown", deck.slideText()},
                      {"speakerNotes", deck.speakerNotes()},
                      {"media", media.file.isEmpty() ? QJsonValue() : QJsonValue(media.file)}});
    }

    if (name == "hype_edit_slide") {
        const QString path = args.value("presentation").toString().trimmed();
        const QString action = args.value("action").toString().trimmed().toLower();
        const int number = args.value("slide").toInt();
        const QString markdown = args.value("markdown").toString();
        Deck deck;
        if (path.isEmpty() || !deck.loadPath(path, false))
            return failReply(path.isEmpty() ? "Name a Markdown presentation." : (path + ": " + deck.status()));
        int targetSlide = number;
        if (action == "replace") {
            if (number < 1 || number > deck.count())
                return failReply(QString("Slide %1 does not exist; there are %2 slides.").arg(number).arg(deck.count()));
            deck.select(number - 1);
            deck.editSlide(markdown);
        } else if (action == "insert_after") {
            if (number < 1 || number > deck.count())
                return failReply(QString("Slide %1 does not exist; there are %2 slides.").arg(number).arg(deck.count()));
            deck.select(number - 1);
            deck.addSlide();
            deck.editSlide(markdown);
            targetSlide = number + 1;
        } else if (action == "insert_before") {
            if (number < 1 || number > deck.count())
                return failReply(QString("Slide %1 does not exist; there are %2 slides.").arg(number).arg(deck.count()));
            deck.select(number - 1);
            deck.addSlide();
            deck.moveSlide(number, number - 1);
            deck.select(number - 1);
            deck.editSlide(markdown);
            targetSlide = number;
        } else if (action == "append") {
            deck.select(deck.count() - 1);
            deck.addSlide();
            deck.editSlide(markdown);
            targetSlide = deck.count();
        } else if (action == "delete") {
            if (number < 1 || number > deck.count())
                return failReply(QString("Slide %1 does not exist; there are %2 slides.").arg(number).arg(deck.count()));
            deck.select(number - 1);
            deck.deleteSlide();
            targetSlide = qMin(number, deck.count());
        } else {
            return failReply("Unknown action '" + action + "'. Use replace, insert_after, insert_before, append, or delete.");
        }
        if (!deck.savePath(path))
            return failReply(path + ": " + deck.status());
        const auto problems = findProblems(deck);
        QJsonArray problemList;
        for (const auto &p : problems)
            problemList << toJson(p);
        return reply({{"ok", true},
                      {"action", action},
                      {"slide", targetSlide},
                      {"slides", deck.count()},
                      {"problems", problemList}});
    }

    if (name == "hype_check_presentation") {
        const QString path = args.value("presentation").toString().trimmed();
        Deck deck;
        if (path.isEmpty() || !deck.loadPath(path, false))
            return failReply(path.isEmpty() ? "Name a Markdown presentation." : (path + ": " + deck.status()));
        const auto problems = findProblems(deck);
        int errors = 0;
        QJsonArray list;
        for (const auto &p : problems) {
            errors += p.error;
            list << toJson(p);
        }
        return reply({{"ok", errors == 0}, {"slides", deck.count()}, {"problems", list}});
    }

    if (name == "hype_render_slide") {
        const QString path = args.value("presentation").toString().trimmed();
        Deck deck;
        if (path.isEmpty() || !deck.loadPath(path, false))
            return failReply(path.isEmpty() ? "Name a Markdown presentation." : (path + ": " + deck.status()));
        const int width = args.contains("width") ? args.value("width").toInt(1920) : 1920;
        if (width < 160 || width > 7680)
            return failReply("Width must be between 160 and 7680.");
        QString output = args.value("output").toString().trimmed();
        if (!args.contains("slide") || args.value("slide").isNull()) {
            if (output.isEmpty())
                output = QFileInfo(path).absoluteDir().filePath("slides");
            if (!deck.renderImages(output, width))
                return failReply(deck.status());
            return reply({{"ok", true},
                          {"directory", QFileInfo(output).absoluteFilePath()},
                          {"manifest", QFileInfo(output + "/slides.json").absoluteFilePath()},
                          {"slides", deck.count()}});
        }
        const int number = args.value("slide").toInt();
        const auto parsed = parseDeck(deck.source());
        if (!parsed.error.isEmpty())
            return failReply(parsed.error);
        if (number < 1 || number > deck.count())
            return failReply(QString("Slide %1 does not exist; there are %2 slides.").arg(number).arg(deck.count()));
        const QString fileName = QString("slide-%1.png").arg(number, 3, 10, QChar('0'));
        if (output.isEmpty())
            output = QDir::temp().filePath("hype-" + fileName);
        else if (QFileInfo(output).isDir())
            output = QDir(output).filePath(fileName);
        QDir().mkpath(QFileInfo(output).absolutePath());
        const auto problems = slideProblemsAt(deck, parsed, number - 1);
        QString warning;
        const QImage image = paint(deck, number - 1, width, &warning);
        QSaveFile file(output);
        if (!file.open(QIODevice::WriteOnly) || !image.save(&file, "PNG") || !file.commit())
            return failReply("Could not save " + output);
        QJsonArray list;
        int errors = 0;
        for (const auto &p : problems) {
            errors += p.error;
            list << toJson(p);
        }
        if (problems.isEmpty() && !warning.isEmpty())
            list << toJson(Problem{number, firstLine(deck.source(), parsed.slides[number - 1]), false, warning});
        return reply({{"ok", errors == 0},
                      {"slide", number},
                      {"image", QFileInfo(output).absoluteFilePath()},
                      {"width", image.width()},
                      {"height", image.height()},
                      {"problems", list}},
                     errors > 0);
    }

    if (name == "hype_export_presentation") {
        const QString path = args.value("presentation").toString().trimmed();
        const QString output = args.value("output").toString().trimmed();
        const QString format = QFileInfo(output).suffix().toLower();
        if (format != "pdf" && format != "pptx")
            return failReply("Name an output file ending in .pdf or .pptx.");
        Deck deck;
        if (path.isEmpty() || !deck.loadPath(path, false))
            return failReply(path.isEmpty() ? "Name a Markdown presentation." : (path + ": " + deck.status()));
        QDir().mkpath(QFileInfo(output).absolutePath());
        if (!(format == "pdf" ? deck.exportPdf(output) : deck.exportPptx(output)))
            return failReply(deck.status());
        return reply({{"ok", true},
                      {"output", QFileInfo(output).absoluteFilePath()},
                      {"format", format},
                      {"slides", deck.count()}});
    }

    return failReply("Unknown MCP tool: " + name);
}

int mcpCommand(const QStringList &arguments) {
    Command command("mcp", "Run the built-in Hype+ Model Context Protocol (MCP) stdio server.", false);
    command.parser.addOption({"tools", "List all MCP tools exposed by Hype+ and exit"});
    command.json();
    command.parser.process(arguments);

    const QJsonArray tools = mcpToolDefinitions();
    if (command.parser.isSet("tools")) {
        if (command.parser.isSet("json")) {
            print(QJsonObject{{"tools", tools}});
        } else {
            for (const auto &v : tools) {
                const QJsonObject t = v.toObject();
                print(stdout, QString("%1  —  %2").arg(t["name"].toString(), -26).arg(t["description"].toString()));
            }
        }
        return 0;
    }

    QFile in;
    if (!in.open(stdin, QIODevice::ReadOnly))
        return 1;
    auto writeMessage = [](const QJsonObject &msg, bool framed) {
        const QByteArray payload = QJsonDocument(msg).toJson(QJsonDocument::Compact);
        if (framed)
            fprintf(stdout, "Content-Length: %lld\r\n\r\n", static_cast<long long>(payload.size()));
        fwrite(payload.constData(), 1, size_t(payload.size()), stdout);
        if (!framed)
            fputc('\n', stdout);
        fflush(stdout);
    };

    while (!in.atEnd()) {
        QByteArray rawLine = in.readLine();
        if (rawLine.isEmpty())
            break;
        const QByteArray trimmed = rawLine.trimmed();
        if (trimmed.isEmpty())
            continue;
        bool framed = false;
        QByteArray body;
        if (trimmed.toLower().startsWith("content-length:")) {
            framed = true;
            const int len = trimmed.mid(15).trimmed().toInt();
            while (!in.atEnd()) {
                const QByteArray hdr = in.readLine().trimmed();
                if (hdr.isEmpty())
                    break;
            }
            if (len > 0)
                body = in.read(len);
        } else {
            body = trimmed;
        }
        if (body.isEmpty())
            continue;
        QJsonParseError parseErr;
        const QJsonDocument doc = QJsonDocument::fromJson(body, &parseErr);
        if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
            continue;
        const QJsonObject req = doc.object();
        const QString method = req.value("method").toString();
        const bool hasId = req.contains("id");
        const QJsonValue id = req.value("id");
        const QJsonObject params = req.value("params").toObject();

        auto sendResult = [&](const QJsonObject &result) {
            if (hasId)
                writeMessage({{"jsonrpc", "2.0"}, {"id", id}, {"result", result}}, framed);
        };
        auto sendError = [&](int code, const QString &message) {
            if (hasId)
                writeMessage({{"jsonrpc", "2.0"},
                              {"id", id},
                              {"error", QJsonObject{{"code", code}, {"message", message}}}},
                             framed);
        };

        if (method == "initialize") {
            const QString clientProto = params.value("protocolVersion").toString("2024-11-05");
            sendResult({
                {"protocolVersion", clientProto.isEmpty() ? QStringLiteral("2024-11-05") : clientProto},
                {"capabilities", QJsonObject{
                    {"tools", QJsonObject{{"listChanged", false}}},
                    {"resources", QJsonObject{{"listChanged", false}}}
                }},
                {"serverInfo", QJsonObject{
                    {"name", "hype-plus"},
                    {"version", QCoreApplication::applicationVersion()}
                }}
            });
        } else if (method == "notifications/initialized" || method.startsWith("notifications/")) {
            // Notification: no response.
        } else if (method == "ping") {
            sendResult(QJsonObject{});
        } else if (method == "tools/list") {
            sendResult(QJsonObject{{"tools", tools}});
        } else if (method == "tools/call") {
            const QString toolName = params.value("name").toString();
            const QJsonObject toolArgs = params.value("arguments").toObject();
            sendResult(mcpToolCall(toolName, toolArgs));
        } else if (method == "resources/list") {
            sendResult(QJsonObject{
                {"resources", QJsonArray{
                    QJsonObject{
                        {"uri", "hype://format"},
                        {"name", "Hype+ Markdown & Theme Format Guide"},
                        {"mimeType", "text/markdown"},
                        {"description", "Complete guide to Hype+ Markdown presentations, front matter, directives, and Theme Studio"}
                    },
                    QJsonObject{
                        {"uri", "hype://skill"},
                        {"name", "Hype+ Coding Agent Skill"},
                        {"mimeType", "text/markdown"},
                        {"description", "Agent workflow instructions for creating, checking, rendering, and exporting Hype+ presentations"}
                    }
                }}
            });
        } else if (method == "resources/read") {
            const QString uri = params.value("uri").toString();
            const QString qrcPath = uri == "hype://format" ? ":/format.md" : (uri == "hype://skill" ? ":/skill.md" : "");
            QFile resFile(qrcPath);
            if (qrcPath.isEmpty() || !resFile.open(QIODevice::ReadOnly)) {
                sendError(-32602, "Unknown resource URI: " + uri);
            } else {
                sendResult(QJsonObject{
                    {"contents", QJsonArray{
                        QJsonObject{
                            {"uri", uri},
                            {"mimeType", "text/markdown"},
                            {"text", QString::fromUtf8(resFile.readAll())}
                        }
                    }}
                });
            }
        } else if (hasId) {
            sendError(-32601, "Method not found: " + method);
        }
    }
    return 0;
}

// As the hey and basecamp tools do: one shared copy, linked into Claude Code, found directly by Codex.
int skill(const QStringList &arguments) {
    Command command("skill", "Print the agent skill, or install it for your coding agents with: skill install.", false);
    command.parser.addPositionalArgument("install", "Copy to ~/.agents/skills/hype and link into ~/.claude/skills", "[install]");
    command.parser.process(arguments);
    QFile bundled(":/skill.md");
    if (!bundled.open(QIODevice::ReadOnly))
        return 1;
    const QByteArray text = bundled.readAll();
    if (command.argument(1).isEmpty()) {
        fputs(text.constData(), stdout);
        return 0;
    }
    if (command.argument(1) != "install")
        return fail("Use hype skill to print the skill, or hype skill install.");
    const QDir home = QDir::home();
    const QString directory = home.filePath(".agents/skills/hype");
    QSaveFile file(directory + "/SKILL.md");
    if (!QDir().mkpath(directory) || !file.open(QIODevice::WriteOnly) || file.write(text) < 0 || !file.commit())
        return fail("Could not write " + file.fileName());
    print(stdout, "Installed " + file.fileName());
    if (!home.exists(".claude"))
        return 0;
    const QString link = home.filePath(".claude/skills/hype");
    const QFileInfo existing(link);
    if (existing.isSymLink())
        QFile::remove(link);
    else if (existing.exists())
        return fail(link + " exists and is not a link; leaving it alone.");
    if (!home.mkpath(".claude/skills") || !QFile::link("../../.agents/skills/hype", link))
        return fail("Could not link " + link);
    print(stdout, "Linked " + link);
    return 0;
}

int help(const QStringList &arguments) {
    const QString topic = arguments.value(2);
    if (topic == "format") {
        QFile guide(":/format.md");
        if (!guide.open(QIODevice::ReadOnly))
            return 1;
        fputs(guide.readAll().constData(), stdout);
        return 0;
    }
    if (isCliCommand(topic) && topic != "help")
        return runCli({arguments[0], topic, "--help"});
    print(stdout, "Usage: hype <command> [options]\n\n" + cliSummary());
    return 0;
}
} // namespace

QString cliSummary() {
    return "Editor:\n"
           "  open [presentation]             Open the editor, on the last presentation by default\n\n"
           "Commands that need no display (hype help <command> for options):\n"
           "  new <presentation>              Start a presentation\n"
           "  check <presentation>            Report every problem, with slide and line\n"
           "  slides <presentation>           Outline the slides\n"
           "  render <presentation>           Render one slide or all of them to PNG\n"
           "  export <presentation> <output>  Export PDF or PowerPoint\n"
           "  themes                          List installed themes\n"
           "  theme [show|save] <name>        Inspect, create, or edit a theme\n"
           "  mcp [--tools]                   Run the Hype+ MCP server over stdio\n"
           "  help format                     How to write a presentation\n"
           "  skill [install]                 Print the skill for coding agents, or install it";
}
bool isCliCommand(const QString &word) {
    return QStringList{"new", "check", "slides", "render", "export", "themes", "theme", "mcp", "skill", "help"}.contains(word);
}
int runCli(const QStringList &arguments) {
    const QString command = arguments.value(1);
    return command == "new"      ? create(arguments)
           : command == "check"  ? check(arguments)
           : command == "slides" ? slides(arguments)
           : command == "render" ? render(arguments)
           : command == "export" ? exportDeck(arguments)
           : command == "themes" ? themes(arguments)
           : command == "theme"  ? themeCommand(arguments)
           : command == "mcp"    ? mcpCommand(arguments)
           : command == "skill"  ? skill(arguments)
                                 : help(arguments);
}
