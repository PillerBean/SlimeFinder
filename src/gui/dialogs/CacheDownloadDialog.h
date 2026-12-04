// CacheDownloadDialog.h - v3.12.3：下载缓存管理页（本地 v3 pack 管理占位）
//
// 当前尚未接入官方缓存目录/下载器；本对话框先完成“下载缓存”的页面结构：
//   * 可下载页：等待联网目录接入；
//   * 已下载页：读取 cache/downloaded 的只读 pack，可批量删除；
//   * 快捷范围 + 搜索 + 覆盖地图 + 批量选择。
#pragma once

#include "cache/CacheStore.h"
#include "gui/services/CacheDownloadClient.h"

#include <QDialog>
#include <QElapsedTimer>

#include <functional>
#include <string>
#include <vector>

class CacheCoverageMap;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTabWidget;

class QProgressBar;

class CacheDownloadDialog : public QDialog {
public:
    explicit CacheDownloadDialog(slime::cache::CacheStore* store, QWidget* parent = nullptr);

    // 删除/刷新后通知主窗口刷新缓存页
    std::function<void()> onChanged;

protected:
    // 关闭（含 Esc/标题栏关闭/“关闭”按钮）时中止在途 manifest 请求，避免回调触碰已销毁 UI。
    void done(int result) override;

private:
    void refresh();
    void refreshAvailable();
    void loadAvailable();
    void startManifestLoad();
    void finishManifestLoad(bool ok, const QString& error, bool cancelled = false);
    void cancelManifestLoad();
    void updateManifestControls();
    bool isManifestRequestCurrent(quint64 generation) const;
    void startAvailablePopulation();
    void populateAvailableChunk();
    void appendAvailableRow(const RemoteCachePack& pack, int sourceIndex);
    void downloadSelected();
    void startNextDownloads();
    void finishDownloads();
    void updateSelectionUi();
    bool matchesRange(const slime::cache::CachePackEntry& e) const;
    bool matchesSearch(const slime::cache::CachePackEntry& e) const;

    slime::cache::CacheStore* m_store = nullptr;
    CacheCoverageMap* m_map = nullptr;
    QTableWidget* m_table = nullptr;
    QLineEdit* m_search = nullptr;
    QLabel* m_summary = nullptr;
    QPushButton* m_deleteSelected = nullptr;
    int m_rangeLimit = 0;
    std::vector<slime::cache::CachePackEntry> m_visible;

    // v3.12.3 联网下载
    CacheDownloadClient* m_client = nullptr;
    QTableWidget* m_availableTable = nullptr;
    QLabel* m_availableStatus = nullptr;
    QPushButton* m_loadManifest = nullptr;
    QPushButton* m_downloadSelected = nullptr;
    QLineEdit* m_availableSearch = nullptr;
    QVector<RemoteCachePack> m_availablePacks;
    int m_availableRange = 0;
    QString m_availableQuery;
    bool m_populating = false;
    int m_populateIndex = 0;
    int m_populateTotal = 0;
    int m_availableShown = 0;
    QElapsedTimer m_populateElapsed;
    QElapsedTimer m_manifestThrottle;
    QElapsedTimer m_manifestElapsed;
    bool m_manifestLoading = false;
    int m_streamTotal = 0;
    int m_streamLoaded = 0;
    // 修复 manifest 卡死：清理 manifest 获取可能永久卡住的问题。
    quint64 m_manifestGeneration = 0;   // 旧请求的迟到回调按 generation 丢弃
    qint64 m_lastStreamStatusMs = -1;   // 流式进度状态限频（每 100ms 至多刷新一次）
    QString m_populateError;            // 流式中途失败时，分块填充结束后要显示的错误

    QProgressBar* m_downloadProgress = nullptr;
    QLabel* m_downloadProgressLabel = nullptr;
    QVector<RemoteCachePack> m_downloadQueue;
    int m_downloadTotal = 0;
    int m_downloadDone = 0;
    int m_downloadFailed = 0;
    int m_downloadActive = 0;
};
