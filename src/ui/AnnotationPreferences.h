#pragma once
#include <QJsonObject>
#include <QWidget>

class QComboBox;
class QFontComboBox;
class QFormLayout;
class QLabel;
class QPushButton;
class QSpinBox;

namespace putgd {
class AnnotationPreferences final : public QWidget {
    Q_OBJECT
public:
    explicit AnnotationPreferences(QWidget* parent = nullptr);
    void load(const QJsonObject& profiles);
    QJsonObject profiles() const { return profiles_; }
signals:
    void changed();
private:
    QJsonObject profiles_;
    QFormLayout* form_;
    QComboBox *editor_, *tool_, *effect_;
    QPushButton *color_, *mirror_, *reset_;
    QFontComboBox* font_;
    QSpinBox* size_;
    QLabel *sizeLabel_, *preview_, *hint_;
    QString editor() const;
    QString tool() const;
    QJsonObject fields() const;
    void updateField(const QString&, const QJsonValue&);
    void refresh();
};
}
