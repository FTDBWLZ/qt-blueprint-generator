#pragma once

#include <QString>
#include <array>

// Only these IDs identify Qt modules. Never infer roles from an untrusted
// suffix or display name. Keep the table in sync with QT_PIPELINES.
namespace QtPipeline {
enum class Role { Unknown, Source, Transform, Page };
struct Family {
    QString source, transform, page, field, type;
};

inline const std::array<Family, 5> &families()
{
    static const std::array<Family, 5> types{{
        {"org.blueprint.qt/logic-module", "org.blueprint.qt/transform", "org.blueprint.qt/ui-page", "count", "int"},
        {"org.blueprint.qt/value-source", "org.blueprint.qt/value-transform", "org.blueprint.qt/value-page", "value", "double"},
        {"org.blueprint.qt/list-source", "org.blueprint.qt/list-transform", "org.blueprint.qt/list-page", "items", "QStringList"},
        {"org.blueprint.qt/bytes-source", "org.blueprint.qt/bytes-transform", "org.blueprint.qt/bytes-page", "bytes", "QByteArray"},
        {"org.blueprint.qt/record-source", "org.blueprint.qt/record-transform", "org.blueprint.qt/record-page", "record", "QVariantMap"},
    }};
    return types;
}

inline Role role(const QString &id)
{
    for (const auto &family : families()) {
        if (id == family.source) return Role::Source;
        if (id == family.transform) return Role::Transform;
        if (id == family.page) return Role::Page;
    }
    return Role::Unknown;
}

inline const Family *typedFamily(const QString &id)
{
    // The two original IDs also occur in independent trusted 0.1 projects
    // with different port sets. They retain the existing runtime contract.
    if (id == "org.blueprint.qt/logic-module" || id == "org.blueprint.qt/ui-page") return nullptr;
    for (const auto &family : families())
        if (id == family.source || id == family.transform || id == family.page) return &family;
    return nullptr;
}

inline bool logic(const QString &id)
{
    const auto kind = role(id);
    return kind == Role::Source || kind == Role::Transform;
}

inline bool page(const QString &id) { return role(id) == Role::Page; }
}
