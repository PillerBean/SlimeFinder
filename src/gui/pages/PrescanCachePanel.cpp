#include "gui/pages/PrescanCachePanel.h"
#include "i18n/UiText.h"

#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QFile>
#include <QTextStream>
#include <cstdio>

namespace {
QString metaValue(const QString& metaPath, const QString& key)
{
    QFile f(metaPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    QTextStream ts(&f);
    while (!ts.atEnd()) {
        const QString line = ts.readLine();
        if (line.startsWith(key + QLatin1Char('=')))
            return line.mid(key.size() + 1);
    }
    return {};
}
}

PrescanCachePanel::PrescanCachePanel(QWidget* parent) : QWidget(parent)
{
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(5);
    auto* head = new QHBoxLayout();
    head->addWidget(new QLabel(slime::ui::t("ui.prescan_cache.help"), this), 1);
    auto* refresh = new QPushButton(slime::ui::t("ui.prescan_cache.refresh"), this);
    m_open = new QPushButton(slime::ui::t("ui.prescan_cache.open"), this);
    m_delete = new QPushButton(slime::ui::t("ui.prescan_cache.delete"), this);
    head->addWidget(refresh); head->addWidget(m_open); head->addWidget(m_delete);
    lay->addLayout(head);
    m_summary = new QLabel(QStringLiteral("0"), this);
    lay->addWidget(m_summary);
    m_table = new QTableWidget(0, 4, this);
    m_table->setHorizontalHeaderLabels({slime::ui::t("ui.prescan_cache.col.entry"),
                                        slime::ui::t("ui.prescan_cache.col.size"),
                                        slime::ui::t("ui.prescan_cache.col.time"),
                                        slime::ui::t("ui.prescan_cache.col.state")});
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int i = 1; i < 4; ++i) m_table->horizontalHeader()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
    m_table->verticalHeader()->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setMaximumHeight(220);
    lay->addWidget(m_table);
    connect(refresh, &QPushButton::clicked, this, &PrescanCachePanel::refresh);
    connect(m_open, &QPushButton::clicked, this, [this]() {
        const QString p = cachePathForSelected();
        QDesktopServices::openUrl(QUrl::fromLocalFile(p.isEmpty() || m_root.isEmpty()
                                                         ? m_root
                                                         : QFileInfo(p).absolutePath()));
    });
    connect(m_delete, &QPushButton::clicked, this, [this]() {
        const QString p = cachePathForSelected();
        if (p.isEmpty()) return;
        QFile::remove(p);
        QFile::remove(p.left(p.size() - 4) + QStringLiteral(".meta"));
        this->refresh();
    });
}

void PrescanCachePanel::setCacheRoot(const QString& cacheRoot, const QString& appVersion)
{
    m_root = cacheRoot;
    m_appVersion = appVersion;
    refresh();
}

void PrescanCachePanel::refresh()
{
    if (!m_table) return;
    m_table->setRowCount(0);
    const QString root = m_root + QStringLiteral("/prescan_cache");
    QDir dir(root);
    if (!dir.exists()) {
        m_summary->setText(slime::ui::t("ui.prescan_cache.empty"));
        return;
    }
    int row = 0;
    QDirIterator it(root, {QStringLiteral("*.bin")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo fi(it.next());
        const QString meta = fi.absolutePath() + QLatin1Char('/') + fi.completeBaseName() + QStringLiteral(".meta");
        const QString appVer = metaValue(meta, QStringLiteral("appVersion"));
        const QString state = appVer.isEmpty() ? slime::ui::t("ui.prescan_cache.state.legacy")
                             : appVer == m_appVersion ? slime::ui::t("ui.prescan_cache.state.ok")
                                                      : slime::ui::t("ui.prescan_cache.state.rebuild");
        m_table->insertRow(row);
        m_table->setItem(row, 0, new QTableWidgetItem(QDir(root).relativeFilePath(fi.absoluteFilePath())));
        m_table->setItem(row, 1, new QTableWidgetItem(QStringLiteral("%1 KB").arg(fi.size() / 1024)));
        m_table->setItem(row, 2, new QTableWidgetItem(fi.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm"))));
        m_table->setItem(row, 3, new QTableWidgetItem(state));
        ++row;
    }
    m_summary->setText(row == 0 ? slime::ui::t("ui.prescan_cache.empty")
                                : QStringLiteral("%1 %2").arg(row).arg(slime::ui::t("ui.prescan_cache.title")));
}

QString PrescanCachePanel::cachePathForSelected() const
{
    if (!m_table) return {};
    const int row = m_table->currentRow();
    if (row < 0 || !m_table->item(row, 0)) return {};
    return m_root + QStringLiteral("/prescan_cache/") + m_table->item(row, 0)->text();
}
