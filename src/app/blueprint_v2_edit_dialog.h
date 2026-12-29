#pragma once
#include <QDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
class QCheckBox;
class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QLabel;
class QPushButton;
class BlueprintV2EditDialog final : public QDialog {
    Q_OBJECT
public:
    BlueprintV2EditDialog(const QJsonObject &targets, int sourceIndex, const QJsonObject &baselineTargets, const QJsonArray &pending, QWidget *parent=nullptr);
    QJsonArray edits() const;
    QJsonArray deltaEdits() const;
    void setNodeType(const QString &typeId);
    void setPending(bool pending);
    void showError(const QString &error);
signals:
    void previewRequested();
private:
    struct Field {
        QLineEdit *input = nullptr;
        QComboBox *type = nullptr;
        QCheckBox *boolean = nullptr;
        QJsonObject target;
        QString current;
        QPlainTextEdit *description = nullptr;
        QString initialText;
        QString value() const;
    };
    QList<Field> m_fields;
    QJsonObject m_baseline;
    QJsonArray m_pending;
    QWidget *m_formContents;
    QLabel *m_error;
    QPushButton *m_apply;
    QPushButton *m_cancel;
    QPointer<QWidget> m_resumeFocus;
protected:
    void reject() override;
private:
    bool m_busy=false;
};
