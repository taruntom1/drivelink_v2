#pragma once

#include <QObject>
#include <QVariantList>
#include <QVariantMap>

namespace drivelink::gui {

class ReceiverPanel final : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;

    // {state, note, ageUs, channels[{raw, normalized}]}.
    Q_INVOKABLE QVariantMap sample(const QVariantMap &live) const;
    // Ten maps in receiver order. An empty map means no configured readback.
    Q_INVOKABLE QVariantList calibration(const QVariantMap &params) const;
    Q_INVOKABLE QString validate(const QString &minimum,const QString &center,const QString &maximum) const;
};

}
