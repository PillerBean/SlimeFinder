#pragma once
#include <QWidget>
#include <QString>
class QTableWidget;
class QLabel;
class QPushButton;

class PrescanCachePanel : public QWidget {
    Q_OBJECT
public:
    explicit PrescanCachePanel(QWidget* parent = nullptr);
    void setCacheRoot(const QString& cacheRoot, const QString& appVersion);
    void refresh();

private:
    QString cachePathForSelected() const;
    QString m_root;
    QString m_appVersion;
    QLabel* m_summary = nullptr;
    QTableWidget* m_table = nullptr;
    QPushButton* m_open = nullptr;
    QPushButton* m_delete = nullptr;
};
