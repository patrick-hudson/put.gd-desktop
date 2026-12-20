#pragma once
#include "UiSession.h"
class QComboBox;
class QFormLayout;
class QLineEdit;
class QListWidget;
class QLabel;
class QPushButton;
namespace putgd {
class ShortenersPanel final : public QObject {
public:
    using Row = std::function<QWidget*(QFormLayout*, const QString&, QWidget*, const QString&)>;
    using Save = std::function<void(const QJsonArray&, const QString&, std::function<void(Result)>)>;
    ShortenersPanel(UiSession&, Save, QFormLayout*, QFormLayout*, const Row&, QWidget*);
    void refresh();
private:
    UiSession& session_;
    Save saveDefinitions_;
    QListWidget* saved_;
    QComboBox* service_;
    QPushButton* add_;
    QLabel *empty_, *heading_;
    QLineEdit *label_, *base_, *domain_, *group_, *token_;
    QLabel *feedback_, *removed_;
    QPushButton *save_, *remove_, *test_, *unlock_;
    QWidget *baseRow_, *domainRow_, *groupRow_, *tokenRow_, *card_;
    QJsonObject editing_;
    bool busy_ = false;
    bool eventFilter(QObject*, QEvent*) override;
    void closeForm();
    void load(const QString& id);
    void update();
    void save(bool remove);
    void setup(const QString& kind, const QString& token = {});
    void inspect(const QString& id, const QString& kind);
    void finish(const QString& text, bool error = false);
    QJsonObject definition() const;
};
}
