#pragma once

#include <QObject>
#include <QElapsedTimer>
#include "gui/SearchSessionState.h"
#include <QPointer>
#include <QTimer>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QHash>
#include <QVector>
#include <memory>

#include "gui/services/CacheDownloadClient.h"

class QQuickItem;
class QNetworkAccessManager;

namespace slime {

class MainWindow;

// Bridges the existing, battle-tested MainWindow core to the QML presentation layer.
// During the v3.18 migration the Widgets window is kept hidden and acts as the
// controller/model owner; QML never reaches into Widgets directly.
class QmlUiBridge : public QObject {
    Q_OBJECT

    Q_PROPERTY(int platform READ platform WRITE setPlatform NOTIFY platformChanged)
    Q_PROPERTY(QString javaVersion READ javaVersion WRITE setJavaVersion NOTIFY javaVersionChanged)
    Q_PROPERTY(QString bedrockVersion READ bedrockVersion WRITE setBedrockVersion NOTIFY bedrockVersionChanged)
    Q_PROPERTY(QStringList javaVersions READ javaVersions NOTIFY versionsChanged)
    Q_PROPERTY(QStringList bedrockVersions READ bedrockVersions NOTIFY versionsChanged)
    // Java-only world generation type: 0 = 默认/巨大化, 1 = 群系巨大化, 2 = 单一群系.
    Q_PROPERTY(QStringList worldGenChoices READ worldGenChoices NOTIFY worldGenChanged)
    Q_PROPERTY(int worldGenIndex READ worldGenIndex WRITE setWorldGenIndex NOTIFY worldGenChanged)
    Q_PROPERTY(bool worldGenAvailable READ worldGenAvailable NOTIFY worldGenChanged)
    Q_PROPERTY(QString worldGenSummary READ worldGenSummary NOTIFY worldGenChanged)
    Q_PROPERTY(QStringList singleBiomeLabels READ singleBiomeLabels NOTIFY worldGenChanged)
    Q_PROPERTY(int singleBiomeIndex READ singleBiomeIndex WRITE setSingleBiomeIndex NOTIFY worldGenChanged)
    Q_PROPERTY(double singleBiomeWeight READ singleBiomeWeight NOTIFY worldGenChanged)
    Q_PROPERTY(QString singleBiomeInfo READ singleBiomeInfo NOTIFY worldGenChanged)
    Q_PROPERTY(bool singleBiomeZeroWeight READ singleBiomeZeroWeight NOTIFY worldGenChanged)
    Q_PROPERTY(QString seed READ seed WRITE setSeed NOTIFY seedChanged)
    Q_PROPERTY(int searchMode READ searchMode WRITE setSearchMode NOTIFY searchModeChanged)
    Q_PROPERTY(int radius READ radius WRITE setRadius NOTIFY radiusChanged)
    Q_PROPERTY(int cacheBuildRadius READ cacheBuildRadius WRITE setCacheBuildRadius NOTIFY cacheBuildRadiusChanged)
    Q_PROPERTY(int startX READ startX WRITE setStartX NOTIFY startXChanged)
    Q_PROPERTY(int startZ READ startZ WRITE setStartZ NOTIFY startZChanged)
    Q_PROPERTY(int targetCount READ targetCount WRITE setTargetCount NOTIFY targetCountChanged)
    Q_PROPERTY(int threads READ threads WRITE setThreads NOTIFY threadsChanged)
    Q_PROPERTY(bool gpuEnabled READ gpuEnabled WRITE setGpuEnabled NOTIFY gpuEnabledChanged)
    Q_PROPERTY(bool lockDirection READ lockDirection WRITE setLockDirection NOTIFY lockDirectionChanged)
    Q_PROPERTY(int patternRows READ patternRows NOTIFY patternChanged)
    Q_PROPERTY(int patternCols READ patternCols NOTIFY patternChanged)
    Q_PROPERTY(QVariantList patternCells READ patternCells NOTIFY patternChanged)
    Q_PROPERTY(bool canStart READ canStart NOTIFY canStartChanged)
    Q_PROPERTY(QString sessionPhase READ sessionPhase NOTIFY sessionChanged)
    Q_PROPERTY(QString sessionBackend READ sessionBackend NOTIFY sessionChanged)
    Q_PROPERTY(bool sessionDeterminate READ sessionDeterminate NOTIFY sessionChanged)
    Q_PROPERTY(double sessionProgress READ sessionProgress NOTIFY sessionChanged)
    Q_PROPERTY(QString sessionError READ sessionError NOTIFY sessionChanged)
    Q_PROPERTY(QString contactHtml READ contactHtml CONSTANT)
    Q_PROPERTY(QString creditsHtml READ creditsHtml CONSTANT)
    Q_PROPERTY(QString telemetryHtml READ telemetryHtml CONSTANT)
    Q_PROPERTY(bool telemetryEnabled READ telemetryEnabled WRITE setTelemetryEnabled
               NOTIFY telemetryEnabledChanged)
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(bool searchRunning READ searchRunning NOTIFY runningChanged)
    Q_PROPERTY(bool searchWasCancelled READ searchWasCancelled NOTIFY searchWasCancelledChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(double progressExact READ progressExact NOTIFY progressChanged)
    Q_PROPERTY(bool progressDeterminate READ progressDeterminate NOTIFY progressChanged)
    Q_PROPERTY(bool patternGpuActive READ patternGpuActive NOTIFY patternGpuActiveChanged)
    Q_PROPERTY(bool searchUsesGpu READ searchUsesGpu NOTIFY searchUsesGpuChanged)
    Q_PROPERTY(bool searchPrescanCacheHit READ searchPrescanCacheHit NOTIFY searchPrescanCacheHitChanged)
    Q_PROPERTY(QString progressInfo READ progressInfo NOTIFY progressChanged)
    Q_PROPERTY(QString progressPercentText READ progressPercentText NOTIFY progressChanged)
    Q_PROPERTY(QString progressElapsedText READ progressElapsedText NOTIFY progressChanged)
    Q_PROPERTY(QString progressEtaText READ progressEtaText NOTIFY progressChanged)
    Q_PROPERTY(QString stage READ stage NOTIFY stageChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QString eta READ eta NOTIFY etaChanged)

    Q_PROPERTY(int ringScanMode READ ringScanMode WRITE setRingScanMode NOTIFY ringScanModeChanged)
    Q_PROPERTY(bool minCoverageEnabled READ minCoverageEnabled WRITE setMinCoverageEnabled NOTIFY coverageChanged)
    Q_PROPERTY(double minCoverage READ minCoverage WRITE setMinCoverage NOTIFY coverageChanged)
    Q_PROPERTY(int bedrockSimDistance READ bedrockSimDistance WRITE setBedrockSimDistance NOTIFY bedrockSimDistanceChanged)
    Q_PROPERTY(int multiCenterX READ multiCenterX WRITE setMultiCenterX NOTIFY multiChanged)
    Q_PROPERTY(int multiCenterZ READ multiCenterZ WRITE setMultiCenterZ NOTIFY multiChanged)
    Q_PROPERTY(int multiSearchHalf READ multiSearchHalf WRITE setMultiSearchHalf NOTIFY multiChanged)
    Q_PROPERTY(int multiScatterHalf READ multiScatterHalf WRITE setMultiScatterHalf NOTIFY multiChanged)
    Q_PROPERTY(int multiPortalCount READ multiPortalCount WRITE setMultiPortalCount NOTIFY multiChanged)
    Q_PROPERTY(double multiTimeHours READ multiTimeHours WRITE setMultiTimeHours NOTIFY multiChanged)
    Q_PROPERTY(bool multiInfiniteTime READ multiInfiniteTime WRITE setMultiInfiniteTime NOTIFY multiChanged)
    Q_PROPERTY(int multiMode READ multiMode WRITE setMultiMode NOTIFY multiChanged)

    Q_PROPERTY(QString multiEstimate READ multiEstimate NOTIFY multiChanged)
    Q_PROPERTY(QString multiHint READ multiHint NOTIFY multiChanged)
    Q_PROPERTY(double multiSimQ READ multiSimQ WRITE setMultiSimQ NOTIFY multiSimChanged)
    Q_PROPERTY(QString multiSimUpper READ multiSimUpper NOTIFY multiSimChanged)
    Q_PROPERTY(double multiSimPercent READ multiSimPercent NOTIFY multiSimChanged)
    Q_PROPERTY(QString multiSimRatio READ multiSimRatio NOTIFY multiSimChanged)
    Q_PROPERTY(QString multiSimPrevious READ multiSimPrevious NOTIFY multiSimChanged)
    Q_PROPERTY(QString multiSimGap READ multiSimGap NOTIFY multiSimChanged)
    Q_PROPERTY(QString multiSimWarning READ multiSimWarning NOTIFY multiSimChanged)
    Q_PROPERTY(QString multiSimModel READ multiSimModel NOTIFY multiSimChanged)
    Q_PROPERTY(QString resultReport READ resultReport NOTIFY resultReportChanged)
    Q_PROPERTY(QString resultSummary READ resultSummary NOTIFY resultSummaryChanged)
    Q_PROPERTY(QVariantList results READ results NOTIFY resultsChanged)
    Q_PROPERTY(int resultCount READ resultCount NOTIFY resultsChanged)
    // v3.18.5：多人农场结构化结果（卡片）与搜索时参数快照。
    Q_PROPERTY(QVariantList multiPlans READ multiPlans NOTIFY multiResultChanged)
    Q_PROPERTY(QVariantMap multiResultMeta READ multiResultMeta NOTIFY multiResultChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY lastErrorChanged)
    Q_PROPERTY(QVariantMap settings READ settings NOTIFY settingsChanged)
    Q_PROPERTY(int languageRevision READ languageRevision NOTIFY languageChanged)
    Q_PROPERTY(QVariantList cachePacks READ cachePacks NOTIFY cachePacksChanged)
    Q_PROPERTY(QVariantList prescanCaches READ prescanCaches NOTIFY prescanChanged)
    Q_PROPERTY(QString cacheRoot READ cacheRoot NOTIFY cachePacksChanged)
    Q_PROPERTY(QString progressLog READ progressLog NOTIFY activityChanged)
    Q_PROPERTY(QString feedbackLog READ feedbackLog NOTIFY activityChanged)
    Q_PROPERTY(QString logText READ logText NOTIFY activityChanged)

    Q_PROPERTY(QVariantList remoteCachePacks READ remoteCachePacks NOTIFY remoteCacheChanged)
    Q_PROPERTY(QString cacheManifestStatus READ cacheManifestStatus NOTIFY remoteCacheChanged)
    Q_PROPERTY(bool cacheManifestLoading READ cacheManifestLoading NOTIFY remoteCacheChanged)
    Q_PROPERTY(QString cacheDownloadStatus READ cacheDownloadStatus NOTIFY cacheDownloadChanged)
    Q_PROPERTY(double cacheDownloadProgress READ cacheDownloadProgress NOTIFY cacheDownloadChanged)
    Q_PROPERTY(bool cacheDownloadActive READ cacheDownloadActive NOTIFY cacheDownloadChanged)
    Q_PROPERTY(QString resourceText READ resourceText NOTIFY activityChanged)
    Q_PROPERTY(QString helpHtml READ helpHtml NOTIFY infoChanged)
    Q_PROPERTY(QString gpuSummary READ gpuSummary NOTIFY infoChanged)
    Q_PROPERTY(QString aboutSummary READ aboutSummary NOTIFY infoChanged)
    Q_PROPERTY(bool gpuAvailable READ gpuAvailable NOTIFY gpuProbeChanged)
    Q_PROPERTY(bool gpuProbing READ gpuProbing NOTIFY gpuProbeChanged)
    Q_PROPERTY(bool updateChecking READ updateChecking NOTIFY updateChanged)
    Q_PROPERTY(bool updateAvailable READ updateAvailable NOTIFY updateChanged)
    Q_PROPERTY(QString updateStatus READ updateStatus NOTIFY updateChanged)
    Q_PROPERTY(QString updateLatestVersion READ updateLatestVersion NOTIFY updateChanged)
    Q_PROPERTY(QString gpuStatusText READ gpuStatusText NOTIFY gpuProbeChanged)
    Q_PROPERTY(QString gpuDevice READ gpuDevice NOTIFY gpuProbeChanged)
    Q_PROPERTY(QString gpuVram READ gpuVram NOTIFY gpuProbeChanged)
    Q_PROPERTY(QString gpuCompute READ gpuCompute NOTIFY gpuProbeChanged)

public:
    explicit QmlUiBridge(MainWindow* window, QObject* parent = nullptr);

    int platform() const;
    void setPlatform(int value);
    QString javaVersion() const;
    void setJavaVersion(const QString& value);
    QString bedrockVersion() const;
    void setBedrockVersion(const QString& value);
    QStringList javaVersions() const;
    QStringList bedrockVersions() const;
    QStringList worldGenChoices() const;
    int worldGenIndex() const;
    void setWorldGenIndex(int index);
    bool worldGenAvailable() const;
    QString worldGenSummary() const;
    QStringList singleBiomeLabels() const;
    int singleBiomeIndex() const;
    void setSingleBiomeIndex(int index);
    double singleBiomeWeight() const;
    QString singleBiomeInfo() const;
    bool singleBiomeZeroWeight() const;
    QString seed() const;
    void setSeed(const QString& value);
    int searchMode() const;
    void setSearchMode(int value);
    int radius() const;
    int cacheBuildRadius() const;
    void setCacheBuildRadius(int value);
    void setRadius(int value);
    int startX() const;
    void setStartX(int value);
    int startZ() const;
    void setStartZ(int value);
    int targetCount() const;
    void setTargetCount(int value);
    int threads() const;
    void setThreads(int value);
    bool gpuEnabled() const;
    void setGpuEnabled(bool value);
    bool lockDirection() const;
    void setLockDirection(bool value);
    int patternRows() const;
    int patternCols() const;
    QVariantList patternCells() const;
    bool canStart() const;
    bool running() const;
    bool searchRunning() const;
    bool searchWasCancelled() const { return m_searchWasCancelled; }
    double progress() const;
    double progressExact() const;
    bool progressDeterminate() const;
    QString sessionPhase() const;
    QString sessionBackend() const;
    bool sessionDeterminate() const;
    double sessionProgress() const;
    QString sessionError() const;
    QString contactHtml() const;
    QString creditsHtml() const;
    QString telemetryHtml() const;
    bool telemetryEnabled() const;
    void setTelemetryEnabled(bool enabled);
    void syncSearchSession();
    bool patternGpuActive() const { return m_patternGpuActive; }
    bool searchUsesGpu() const;
    bool searchPrescanCacheHit() const;
    QString progressInfo() const;
    QString progressPercentText() const;
    QString progressElapsedText() const;
    QString progressEtaText() const;
    QString stage() const;
    QString status() const;
    QString eta() const;

    int ringScanMode() const;
    void setRingScanMode(int value);
    bool minCoverageEnabled() const;
    Q_INVOKABLE void setMinCoverageEnabled(bool value);
    double minCoverage() const;
    Q_INVOKABLE void setMinCoverage(double value);
    int bedrockSimDistance() const;
    Q_INVOKABLE void setBedrockSimDistance(int value);
    int multiCenterX() const;
    Q_INVOKABLE void setMultiCenterX(int value);
    int multiCenterZ() const;
    Q_INVOKABLE void setMultiCenterZ(int value);
    int multiSearchHalf() const;
    Q_INVOKABLE void setMultiSearchHalf(int value);
    int multiScatterHalf() const;
    Q_INVOKABLE void setMultiScatterHalf(int value);
    int multiPortalCount() const;
    Q_INVOKABLE void setMultiPortalCount(int value);
    double multiTimeHours() const;
    Q_INVOKABLE void setMultiTimeHours(double value);
    bool multiInfiniteTime() const;
    Q_INVOKABLE void setMultiInfiniteTime(bool value);
    int multiMode() const;
    Q_INVOKABLE void setMultiMode(int value);

    QString multiEstimate() const;
    QString multiHint() const;
    double multiSimQ() const;
    Q_INVOKABLE void setMultiSimQ(double value);
    QString multiSimUpper() const;
    double multiSimPercent() const;
    QString multiSimRatio() const;
    QString multiSimPrevious() const;
    QString multiSimGap() const;
    QString multiSimWarning() const;
    QString multiSimModel() const;
    QString resultReport() const;
    QString resultSummary() const;
    QVariantList results() const;
    int resultCount() const;
    QVariantList multiPlans() const;
    QVariantMap multiResultMeta() const;
    QString lastError() const;
    QVariantMap settings() const;
    QVariantList cachePacks() const;
    QVariantList prescanCaches() const;
    QString cacheRoot() const;
    QString progressLog() const;
    QString feedbackLog() const;
    QString logText() const;

    QVariantList remoteCachePacks() const;
    QString cacheManifestStatus() const;
    bool cacheManifestLoading() const;
    QString cacheDownloadStatus() const;
    double cacheDownloadProgress() const;
    bool cacheDownloadActive() const;
    QString resourceText() const;
    QString helpHtml() const;
    QString gpuSummary() const;
    QString aboutSummary() const;
    bool gpuAvailable() const;
    bool gpuProbing() const;
    bool updateChecking() const { return m_updateChecking; }
    bool updateAvailable() const { return m_updateAvailable; }
    QString updateStatus() const { return m_updateStatus; }
    QString updateLatestVersion() const { return m_updateLatestVersion; }
    QString gpuStatusText() const;
    QString gpuDevice() const;
    QString gpuVram() const;
    QString gpuCompute() const;

    Q_INVOKABLE void start();
    Q_INVOKABLE void cancel();
    // 关闭窗口：取消并等待后台任务，避免隐藏 Widgets 控制器留下后台进程。
    Q_INVOKABLE bool shutdown();
    Q_INVOKABLE void setPatternCell(int row, int col, int state);
    Q_INVOKABLE void setPatternSize(int rows, int cols);
    Q_INVOKABLE void clearPattern();
    Q_INVOKABLE void applyPreset(int preset);
    Q_INVOKABLE void copyResultCommand(int index);
    Q_INVOKABLE void focusResult(int index);
    // v3.18.5：多人结果行/全文复制、方案地图联动（不改搜索逻辑）。
    Q_INVOKABLE void copyText(const QString& text);
    Q_INVOKABLE void focusMultiPlan(int index);
    Q_INVOKABLE QVariantMap projectionInfo(int index, const QString& architecture,
                                               const QString& portalAxis, const QString& fillBlock) const;
    Q_INVOKABLE QString projectionDefaultPath(int index, const QString& architecture,
                                                  const QString& portalAxis, const QString& fillBlock) const;
    Q_INVOKABLE bool exportFarmProjection(int index, const QString& architecture,
                                          const QString& portalAxis, const QString& fillBlock, const QString& outPath);
    qlonglong projectionSeedForIndex(int index) const;
    Q_INVOKABLE void copyAllCommands();
    Q_INVOKABLE void clearResults();
    Q_INVOKABLE void clearError();
    Q_INVOKABLE void attachMapItem(QQuickItem* item);
    Q_INVOKABLE void openHelp();
    Q_INVOKABLE void openUpdate();
    Q_INVOKABLE void openGpuStatus();
    Q_INVOKABLE void openAbout();
    Q_INVOKABLE void openContact();
    Q_INVOKABLE void openCredits();
    Q_INVOKABLE void openTelemetryInfo();
    Q_INVOKABLE void probeGpu();
    Q_INVOKABLE QString tr(const QString& source) const;
    Q_INVOKABLE QString tr(const QString& source, int revision) const;
    int languageRevision() const { return m_languageRevision; }
    Q_INVOKABLE QVariantMap timingPreview() const;
    Q_INVOKABLE void checkUpdate();
    Q_INVOKABLE void openReleasePage();
    Q_INVOKABLE void applyFullscreen(bool fullscreen);
    Q_INVOKABLE void toggleFullscreen();
    Q_INVOKABLE void setSetting(const QString& key, const QVariant& value);
    Q_INVOKABLE void resetSettings();
    Q_INVOKABLE void restartApplication();
    Q_INVOKABLE void refreshCache();
    Q_INVOKABLE void refreshPrescan();
    Q_INVOKABLE void deletePrescan(const QString& file);
    Q_INVOKABLE void clearPrescanCaches();
    Q_INVOKABLE void openPrescanDir();
    Q_INVOKABLE void startCacheBuild();
    Q_INVOKABLE void removeCachePack(const QString& file);
    Q_INVOKABLE void clearCachePacks();
    Q_INVOKABLE void openCacheDir();
    Q_INVOKABLE void openCacheDownloadDialog();

    Q_INVOKABLE void loadCacheManifest();
    Q_INVOKABLE void cancelCacheManifest();
    Q_INVOKABLE void cancelCacheDownloads();
    Q_INVOKABLE void downloadCachePacks(const QVariantList& indexes);
    Q_INVOKABLE void openCacheNetdisk();
    Q_INVOKABLE void openCacheImportDialog();
    Q_INVOKABLE void importCacheZip(const QString& path);
    Q_INVOKABLE QString runCommand(const QString& line);
    Q_INVOKABLE QStringList commandNames() const;
    Q_INVOKABLE QString commandHelp(const QString& command) const;
    Q_INVOKABLE QVariantMap completeCommand(const QString& line, int cursor) const;
    Q_INVOKABLE QString resultCommand(int index) const;

signals:
    void platformChanged();
    void javaVersionChanged();
    void worldGenChanged();
    void bedrockVersionChanged();
    void versionsChanged();
    void seedChanged();
    void searchModeChanged();
    void radiusChanged();
    void cacheBuildRadiusChanged();
    void startXChanged();
    void startZChanged();
    void targetCountChanged();
    void threadsChanged();
    void gpuEnabledChanged();
    void lockDirectionChanged();
    void patternChanged();
    void canStartChanged();
    void runningChanged();
    void searchWasCancelledChanged();
    void patternGpuActiveChanged();
    void searchUsesGpuChanged();
    void searchPrescanCacheHitChanged();
    void progressChanged();
    void sessionChanged();
    void stageChanged();
    void statusChanged();
    void etaChanged();

    void ringScanModeChanged();
    void coverageChanged();
    void bedrockSimDistanceChanged();
    void multiChanged();
    void multiSimChanged();
    void resultReportChanged();
    void resultSummaryChanged();
    void resultsChanged();
    void multiResultChanged();
    void lastErrorChanged();
    void settingsChanged();
    void languageChanged();
    void telemetryEnabledChanged();
    void cachePacksChanged();
    void prescanChanged();

    void remoteCacheChanged();
    void cacheDownloadChanged();
    void activityChanged();
    void infoChanged();
    void gpuProbeChanged();
    void updateChanged();

private:
    void poll();
    void rebuildResults();
    bool normalizeWorldGenForVersion();
    void invalidateWorldGenDependentState();
    void setError(const QString& text);
    void emitIfChanged(const QString& key, const QVariant& value, const char* signal);
    void emitIfChangedInt(const QString& key, int value, const char* signal);
    void emitIfChangedBool(const QString& key, bool value, const char* signal);

    QPointer<MainWindow> m_window;
    QTimer m_timer;

    void fetchManifestUrl(const QUrl& url, bool isFallback);
    void beginNextCacheDownloads();
    void finishCacheDownloads();
    std::unique_ptr<CacheDownloadClient> m_cacheClient;
    QVector<RemoteCachePack> m_remotePacks;
    QVariantList m_remoteList;
    QVector<RemoteCachePack> m_downloadQueue;
    int m_cacheDone = 0;
    int m_cacheFailed = 0;
    int m_cacheActive = 0;
    int m_cacheTotal = 0;
    QString m_manifestStatus;
    bool m_manifestLoading = false;
    QString m_downloadStatus;
    double m_downloadProgress = 0.0;
    bool m_downloadActive = false;

    QVariantList m_results;
    QString m_lastMultiResultSig;
    // v3.18.5：多人搜索开始时的展示快照（用于结果卡「当时参数」与修改后的过期提示）。
    QString m_multiStartSeed;
    QString m_multiStartVersion;
    QString m_multiStartWorldGen;
    int m_multiStartCenterX = 0;
    int m_multiStartCenterZ = 0;
    int m_multiStartSearchHalf = 0;
    int m_multiStartScatterHalf = 0;
    int m_multiStartPortalCount = 0;
    int m_multiStartMode = 0;
    double m_multiStartBudgetHours = 0.5;
    bool m_multiStartInfinite = false;
    QString m_lastResultText;
    QString m_lastError;
    QHash<QString, QVariant> m_last;
    bool m_running = false;
    bool m_searchWasCancelled = false;
    SearchSessionState m_session;
    bool m_patternGpuActive = false;
    bool m_searchUsesGpu = false;
    bool m_searchPrescanCacheHit = false;
    mutable QString m_qmlTranslationLang;
    mutable QHash<QString, QString> m_qmlTranslations;
    int m_languageRevision = 0;
    bool m_shutdownRequested = false;
    bool m_shutdownOk = true;
    bool m_gpuProbing = false;
    QElapsedTimer m_gpuProbeVisualStart;
    int m_cacheBuildRadius = -1;
    bool m_updateChecking = false;
    bool m_updateAvailable = false;
    QString m_updateStatus;
    QString m_updateLatestVersion;
    QNetworkAccessManager* m_updateNet = nullptr;
    bool m_canStart = false;
};

} // namespace slime
