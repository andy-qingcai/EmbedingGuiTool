#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

namespace egt::crc {

struct CrcModel {
    QString name;
    int width = 8;
    quint64 poly = 0;
    quint64 init = 0;
    bool refin = false;
    bool refout = false;
    quint64 xorout = 0;
};

const QVector<CrcModel> &catalog();
bool findModel(const QString &name, CrcModel *model);
quint64 compute(const CrcModel &model, const QByteArray &data);
QString formatResult(quint64 value, int width);

} // namespace egt::crc
