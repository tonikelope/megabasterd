#pragma once

#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <string>

namespace mb2::desktop {

// Remote names must stay single local path components, including on Windows.
inline QString safeName(const std::string& raw, QSet<QString>& used)
{
    static const QRegularExpression unsafe{QStringLiteral(R"rx([\\/:*?"<>|\x00-\x1f])rx")};
    static const QRegularExpression device{QStringLiteral(R"(^(?:con|prn|aux|nul|conin\$|conout\$|clock\$|com[0-9¹²³]|lpt[0-9¹²³]) *(?:\.|$))"),
                                           QRegularExpression::CaseInsensitiveOption};
    auto base = QString::fromStdString(raw).normalized(QString::NormalizationForm_C).trimmed();
    base.replace(unsafe, QStringLiteral("_"));
    while (base.endsWith('.') || base.endsWith(' ')) base.chop(1);
    if (base.isEmpty() || device.match(base).hasMatch()) base.prepend('_');
    const auto dot = base.lastIndexOf('.');
    const auto suffix = dot > 0 && base.size() - dot <= 24 ? base.mid(dot) : QString{};
    base.chop(suffix.size());
    base.truncate(210);
    while (!base.isEmpty() && (base.back().isHighSurrogate() || base.toUtf8().size() > 210)) base.chop(1);
    auto name = base + suffix;
    for (int n = 2; used.contains(name.toCaseFolded()); ++n)
        name = base + QStringLiteral(" (%1)").arg(n) + suffix;
    used.insert(name.toCaseFolded());
    return name;
}

} // namespace mb2::desktop
