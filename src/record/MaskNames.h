#pragma once
#include "Annotation.h"
#include <QHash>
#include "putgd/strings/record.h"

namespace putgd::record {
// Retain ordinal identities for the review's lifetime, including removed masks.
class MaskNames {
public:
    void observe(const QList<RecordingMask>& masks) {
        for (const auto& mask : masks) {
            if (!numbers_.contains(mask.id)) numbers_.insert(mask.id, next_++);
            const int number = numbers_.value(mask.id);
            if (mask.annotation()) {
                names_.insert(mask.id, putgd::strings::record::annotation::name_number(annotationLabel(mask.kind),
                              mask.kind == "step" ? mask.mark.number : number));
                continue;
            }
            names_.insert(mask.id, mask.kind == "solid" ? putgd::strings::record::mask_names::redaction_number(number) : putgd::strings::record::mask_names::blur_number(number));
        }
    }
    int number(const RecordingMask& mask) const { return numbers_.value(mask.id); }
    QString name(const RecordingMask& mask) const {
        return names_.value(mask.id);
    }
private:
    QHash<QString, int> numbers_;
    QHash<QString, QString> names_;
    int next_ = 1;
};
}
