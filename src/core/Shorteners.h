#pragma once
#include "Error.h"
#include <QList>

namespace putgd::shorteners {
struct Result {
    QString url;
    Error error;
    bool unknown = false;
    QString deletionId{};
};
enum class Auth { None, Bearer, ApiKey, Signature };
struct Service {
    QString id, name, base;
    Auth auth;
    bool customBase = false;
    bool domain = false;
};
const QList<Service>& services();
const Service* service(const QString& id);
bool retiredHost(const QJsonObject& definition);
bool validKey(const QString& key);
bool valid(const QJsonObject& definition);
bool eligible(const QJsonObject& profile);
QJsonObject find(const QJsonObject& document, const QString& id);
QJsonObject reference(const QJsonObject& definition);
QString targetId(const QString& url);
QString preferred(const QJsonObject& shortening, const QString& original);
}
