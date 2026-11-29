#include "receiver_panel.hpp"

#include <QHash>
#include <cmath>
#include <limits>
#include <optional>

namespace drivelink::gui {
namespace {
constexpr int kChannelCount=10;
constexpr int kMaxCount=4095;
constexpr auto kNoSample=std::numeric_limits<quint32>::max();

QString prefix(int channel) {return QStringLiteral("ch%1.").arg(channel);}

struct Endpoints {
    int minimum,center,maximum;
};

bool ordered(const Endpoints &e) {return e.minimum<e.center && e.center<e.maximum;}
bool validRange(const Endpoints &e) {
    return e.center>=0 && e.center<=kMaxCount &&
        qint64(e.center)-e.minimum<=kMaxCount && qint64(e.maximum)-e.center<=kMaxCount;
}

std::optional<int> count(const QVariant &value,int first,int last) {
    bool ok=false;
    const auto number=value.toDouble(&ok);
    if(!ok || number<first || number>last || std::trunc(number)!=number) {return std::nullopt;}
    return int(number);
}
}

QVariantMap ReceiverPanel::sample(const QVariantMap &live) const {
    const auto unavailable=[](const QString &reason) {
        return QVariantMap{{"state",QStringLiteral("unavailable")},{"note",reason}};
    };
    const int entries=live.value("entries").toInt();
    constexpr int required=2*kChannelCount+3;
    if(entries>0 && entries<required) {
        return unavailable(tr("Receiver telemetry needs %1 entries per group. The device allows %2.").arg(required).arg(entries));
    }
    if(!live.value("telemetry").toBool()) {
        return unavailable(live.value("note",tr("Waiting for telemetry")).toString());
    }

    QHash<QString,QVariant> values;
    for(const auto &row:live.value("signals").toList()) {
        const auto signal=row.toMap();
        values.insert(signal.value("name").toString(),signal.value("number"));
    }

    QVariantList channels;
    for(int channel=1;channel<=kChannelCount;++channel) {
        const auto key=prefix(channel);
        const auto raw=count(values.value(key+"raw"),0,kMaxCount);
        bool ok=false;
        const auto normalized=values.value(key+"normalized").toDouble(&ok);
        if(!raw || !ok || !std::isfinite(normalized) || normalized< -1 || normalized>1) {
            return unavailable(tr("The receiver telemetry sample is incomplete."));
        }
        channels.append(QVariantMap{{"raw",*raw},{"normalized",normalized}});
    }

    const auto present=count(values.value("sample.present"),0,1);
    const auto fresh=count(values.value("sample.fresh"),0,1);
    bool ageOk=false;
    const double age=values.value("sample.age_us").toDouble(&ageOk);
    if(!present || !fresh || !ageOk || age<0 || age>kNoSample || std::trunc(age)!=age ||
       (*present ? age==kNoSample : (*fresh || age!=kNoSample))) {
        return unavailable(tr("The receiver telemetry sample is incomplete."));
    }
    if(!*present) {return {{"state",QStringLiteral("waiting")}};}
    return {{"state",*fresh?QStringLiteral("fresh"):QStringLiteral("stale")},{"ageUs",age},{"channels",channels}};
}

QVariantList ReceiverPanel::calibration(const QVariantMap &params) const {
    QVariantList channels;
    for(int channel=1;channel<=kChannelCount;++channel) {
        const auto key=prefix(channel);
        const auto center=count(params.value(key+"center"),0,kMaxCount);
        const auto below=count(params.value(key+"below_center"),1,kMaxCount);
        const auto above=count(params.value(key+"above_center"),1,kMaxCount);
        QVariantMap row;
        if(center && below && above) {
            row={{"minimum",*center-*below},{"center",*center},{"maximum",*center+*above}};
        }
        channels.append(row);
    }
    return channels;
}

QString ReceiverPanel::validate(const QString &minimum,const QString &center,const QString &maximum) const {
    bool minOk=false,centerOk=false,maxOk=false;
    const Endpoints edit{minimum.toInt(&minOk),center.toInt(&centerOk),maximum.toInt(&maxOk)};
    if(!minOk || !centerOk || !maxOk) {return tr("Enter a whole number for each endpoint and the center.");}
    if(!ordered(edit)) {return tr("Minimum must be below center, and center must be below maximum.");}
    if(!validRange(edit)) {return tr("Center must be 0–4095. Each endpoint must be 1–4095 counts from center.");}
    return {};
}

}
