// CacheDownloadClient.h - v3.12.3：官方缓存 manifest / pack 下载（R2 主源，国内网盘备用源预留）
#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QSet>
#include <QVector>

#include <functional>

class QNetworkAccessManager;
class QNetworkReply;

struct RemoteCachePack {
    QString file;
    QString name;
    QUrl url;
    QUrl fallbackUrl;
    qint64 bytes = 0;
    QString sha256;
    qint32 minX = 0;
    qint32 maxX = -1;
    qint32 minZ = 0;
    qint32 maxZ = -1;
    QString source = QStringLiteral("downloaded");
};

class CacheDownloadClient : public QObject {
public:
    using ManifestCallback =
        std::function<void(bool ok, const QString& error, const QVector<RemoteCachePack>& packs)>;
    using DownloadCallback = std::function<void(bool ok, const QString& error)>;
    using DownloadProgress = std::function<void(qint64 received, qint64 total)>;

    explicit CacheDownloadClient(QObject* parent = nullptr);

    // 主源/备用源 manifest 地址。空字符串表示未配置。
    static QString primaryManifestUrl();
    static QString fallbackManifestUrl();
    // 国内网盘人工备用地址（文件夹；不是 manifest JSON）。
    static QString netdiskUrl();
    // index: 0=局部 1=较大 2=全部；未单独配置时回退 netdisk
    static QString netdiskRangeUrl(int index);

    // manifestUrl 为空时直接返回失败“未配置下载源”。
    void fetchManifest(const QUrl& manifestUrl, ManifestCallback done);

    // 流式解析 manifest.json：网络读取过程中每解析出一个 pack 就回调一次。
    using StreamHeaderCallback = std::function<void(int totalPacks)>;
    using StreamPackCallback = std::function<void(const RemoteCachePack& pack)>;
    using StreamDoneCallback = std::function<void(bool ok, const QString& error)>;
    void fetchManifestStream(const QUrl& manifestUrl, StreamHeaderCallback header,
                             StreamPackCallback onPack, StreamDoneCallback done);

    // 修复 manifest 卡死：manifest 请求的硬超时/取消。
    // 超时（默认 60s，可用环境变量 SLIME_CACHE_MANIFEST_TIMEOUT_MS 覆盖）会 abort
    // QNetworkReply 并以本地化错误回调 done，保证调用方一定能收尾、不会永久卡住。
    // cancelManifestFetch() 立即中止当前请求（流式/普通 manifest 均适用），
    // 请求会以失败回调结束，lastManifestCancelled() 为 true；无活动请求时无操作。
    void cancelManifestFetch();
    // Cancel all active pack downloads (used when the download overlay is closed).
    void cancelAllDownloads();
    void resetDownloadCancellation();
    bool isManifestFetchActive() const { return m_manifestReply != nullptr; }
    // 最近一次 manifest 请求的结束原因（每次开始新请求时重置）。
    bool lastManifestTimedOut() const { return m_manifestTimedOut; }
    bool lastManifestCancelled() const { return m_manifestCancelled; }

    // packUrl 已由 manifest 解析；destPath 为最终 .slmz 路径，内部写 .part 后再校验/替换。
    void downloadPack(const QUrl& packUrl, const RemoteCachePack& pack, const QString& destPath,
                      DownloadCallback done, DownloadProgress progress = {});

    // 先主源，失败后尝试 fallbackUrl；两者均失败才回调失败。
    void downloadPackWithFallback(const QUrl& packUrl, const QUrl& fallbackUrl,
                                  const RemoteCachePack& pack, const QString& destPath,
                                  DownloadCallback done, DownloadProgress progress = {});

    // 最近一次 manifest 请求返回的配额状态：ok / warn / exhausted。
    QString quotaWarning() const { return m_quotaWarning; }

private:
    QNetworkAccessManager* m_net = nullptr;
    QString m_quotaWarning;

    // 当前活动的 manifest 请求（流式或普通），用于超时与用户取消；请求结束时清空。
    QNetworkReply* m_manifestReply = nullptr;
    bool m_manifestTimedOut = false;
    bool m_manifestCancelled = false;
    bool m_manifestCancelRequested = false;
    quint64 m_manifestRequestSerial = 0;
    QSet<QNetworkReply*> m_activeReplies;
    bool m_downloadCancelled = false;
};
