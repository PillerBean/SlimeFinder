#include "gui/services/CacheDownloadClient.h"

#include <QCryptographicHash>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>

#include "i18n/UiText.h"

#include <algorithm>
#include <memory>

namespace {
QUrl resolvePackUrl(const QUrl& manifestUrl, const QString& file, const QString& explicitUrl)
{
    if (!explicitUrl.isEmpty()) return QUrl(explicitUrl);
    if (file.startsWith(QStringLiteral("http://")) || file.startsWith(QStringLiteral("https://")))
        return QUrl(file);
    QUrl base = manifestUrl;
    QString dir = QFileInfo(manifestUrl.path()).path();
    if (!dir.endsWith(QLatin1Char('/'))) dir += QLatin1Char('/');
    base.setPath(dir + file);
    base.setQuery(QString());
    base.setFragment(QString());
    return base;
}

QString configValue(const QString& group, const QString& key)
{
    QFile f(QCoreApplication::applicationDirPath() + QStringLiteral("/config.json"));
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return {};
    return doc.object().value(QStringLiteral("cacheDownload")).toObject().value(key).toString();
}

QString normalizedError(const QNetworkReply* reply)
{
    if (!reply) return slime::ui::t("ui.cache.download.error.network");
    return reply->errorString().isEmpty() ? slime::ui::t("ui.cache.download.error.network") : reply->errorString();
}

RemoteCachePack parseRemotePack(const QJsonObject& o, const QUrl& manifestUrl, const QUrl& fallbackManifest)
{
    RemoteCachePack p;
    p.file = o.value(QStringLiteral("file")).toString();
    p.name = o.value(QStringLiteral("name")).toString(p.file);
    p.bytes = static_cast<qint64>(o.value(QStringLiteral("bytes")).toDouble());
    p.sha256 = o.value(QStringLiteral("sha256")).toString();
    p.minX = o.value(QStringLiteral("minX")).toInt();
    p.maxX = o.value(QStringLiteral("maxX")).toInt(-1);
    p.minZ = o.value(QStringLiteral("minZ")).toInt();
    p.maxZ = o.value(QStringLiteral("maxZ")).toInt(-1);
    p.source = o.value(QStringLiteral("source")).toString(QStringLiteral("downloaded"));
    p.url = resolvePackUrl(manifestUrl, p.file, o.value(QStringLiteral("url")).toString());
    if (fallbackManifest.isValid() && !fallbackManifest.isEmpty()) {
        const QString explicitFallback = o.value(QStringLiteral("fallbackUrl")).toString();
        p.fallbackUrl = resolvePackUrl(fallbackManifest, p.file, explicitFallback);
    }
    return p;
}

int findJsonObjectEnd(const QByteArray& body, int start)
{
    int depth = 0;
    bool inString = false;
    bool escape = false;
    for (int i = start; i < body.size(); ++i) {
        const char c = body.at(i);
        if (inString) {
            if (escape) escape = false;
            else if (c == '\\') escape = true;
            else if (c == '"') inString = false;
            continue;
        }
        if (c == '"') inString = true;
        else if (c == '{') ++depth;
        else if (c == '}') {
            --depth;
            if (depth == 0) return i;
        }
    }
    return -1;
}

int findPacksArray(const QByteArray& body, int from)
{
    const int key = body.indexOf("\"packs\"", from);
    if (key < 0) return -1;
    const int bracket = body.indexOf('[', key);
    return bracket >= 0 ? bracket + 1 : -1;
}

// 修复 manifest 卡死：manifest 请求的硬超时。QNetworkRequest::setTransferTimeout 只覆盖“无数据”
// 的空闲时间，服务端持续慢速输出时仍可能永久不结束，所以再加一个总时长上限。
// 测试可用 SLIME_CACHE_MANIFEST_TIMEOUT_MS 覆盖（单位毫秒，必须 > 0）。
int manifestTimeoutMs()
{
    bool ok = false;
    const int fromEnv = qEnvironmentVariableIntValue("SLIME_CACHE_MANIFEST_TIMEOUT_MS", &ok);
    if (ok && fromEnv > 0) return fromEnv;
    return 60000;
}

QString manifestTimeoutError(int timeoutMs)
{
    return slime::ui::t("ui.cache.download.error.manifestTimeout")
        .arg(QString::number(static_cast<double>(timeoutMs) / 1000.0, 'f', 1));
}

QString manifestCancelledError()
{
    return slime::ui::t("ui.cache.download.error.manifestCancelled");
}
} // namespace

CacheDownloadClient::CacheDownloadClient(QObject* parent)
    : QObject(parent)
    , m_net(new QNetworkAccessManager(this))
{
}

QString CacheDownloadClient::primaryManifestUrl()
{
    const QString env = qEnvironmentVariable("SLIME_CACHE_MANIFEST");
    if (!env.trimmed().isEmpty()) return env;
    const QString configured = configValue(QStringLiteral("cacheDownload"), QStringLiteral("primary"));
    if (!configured.trimmed().isEmpty()) return configured;
    // v3.12.3：默认官方分发入口（Cloudflare Pages，国内可达性优于 workers.dev）。
    return QStringLiteral("https://slimefinder-cache.pages.dev/v3.12.3/manifest.json");
}

QString CacheDownloadClient::fallbackManifestUrl()
{
    const QString env = qEnvironmentVariable("SLIME_CACHE_MANIFEST_FALLBACK");
    if (!env.trimmed().isEmpty()) return env;
    return configValue(QStringLiteral("cacheDownload"), QStringLiteral("fallback"));
}

QString CacheDownloadClient::netdiskRangeUrl(int index)
{
    static const char* keys[] = { "netdiskLocal", "netdiskLarge", "netdiskAll" };
    static const char* defaults[] = {
        "https://wwben.lanzoul.com/b01d7e5k0h",
        "https://wwben.lanzoul.com/b01d7e5kah",
        "https://wwben.lanzoul.com/b01d7e94ch"
    };
    if (index >= 0 && index < 3) {
        const QString v = configValue(QStringLiteral("cacheDownload"), QString::fromLatin1(keys[index]));
        if (!v.trimmed().isEmpty()) return v;
        return QString::fromLatin1(defaults[index]);
    }
    return netdiskUrl();
}

QString CacheDownloadClient::netdiskUrl()
{
    const QString env = qEnvironmentVariable("SLIME_CACHE_NETDISK");
    if (!env.trimmed().isEmpty()) return env;
    const QString cfg = configValue(QStringLiteral("cacheDownload"), QStringLiteral("netdisk"));
    if (!cfg.trimmed().isEmpty()) return cfg;
    return QStringLiteral("https://wwben.lanzoul.com/b01d7e4lre");
}

void CacheDownloadClient::fetchManifest(const QUrl& manifestUrl, ManifestCallback done)
{
    if (!manifestUrl.isValid() || manifestUrl.isEmpty()) {
        m_manifestTimedOut = false;
        m_manifestCancelled = false;
        done(false, slime::ui::t("ui.cache.download.error.sourceMissing"), {});
        return;
    }

    // 单次请求状态：保证 done 恰好回调一次（解析完成、硬超时、取消、网络错误共用）。
    struct State {
        bool reported = false;
        bool timedOut = false;
        bool cancelled = false;
    };
    auto st = std::make_shared<State>();
    const int timeoutMs = manifestTimeoutMs();
    const quint64 serial = ++m_manifestRequestSerial;
    m_manifestTimedOut = false;
    m_manifestCancelled = false;
    m_manifestCancelRequested = false;

    QNetworkRequest req(manifestUrl);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "SlimeFinder/3.12.3");
    // 禁用 Qt 的空闲 transfer timeout：manifest 的总时长硬超时由本函数的 QTimer 统一负责，
    // 避免两套超时竞争（不同 Qt 版本 transfer timeout 的错误码不一致，可能触发不必要的重试）。
    req.setTransferTimeout(0);
    auto* reply = m_net->get(req);
    m_activeReplies.insert(reply);
    m_manifestReply = reply;
    const QPointer<QNetworkReply> replyGuard(reply);

    const auto report = [this, st, serial, done, replyGuard](bool ok, const QString& error,
                                                             const QVector<RemoteCachePack>& packs) {
        if (st->reported) return;
        st->reported = true;
        if (replyGuard && m_manifestReply == replyGuard.data()) m_manifestReply = nullptr;
        if (serial == m_manifestRequestSerial) {
            m_manifestTimedOut = st->timedOut;
            m_manifestCancelled = st->cancelled;
        }
        if (done) done(ok, error, packs);
    };

    QTimer::singleShot(timeoutMs, this, [this, replyGuard, st, report, timeoutMs]() {
        if (!replyGuard) return;
        if (st->reported) {
            // 逻辑上已结束，但服务端可能仍挂着连接：顺手回收。
            if (m_manifestReply == replyGuard.data()) m_manifestReply = nullptr;
            if (replyGuard->isRunning()) replyGuard->abort();
            return;
        }
        st->timedOut = true;
        if (m_manifestReply == replyGuard.data()) m_manifestReply = nullptr;
        replyGuard->abort();
        report(false, manifestTimeoutError(timeoutMs), {});
    });

    QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, manifestUrl, st, report, timeoutMs]() {
        if (m_manifestReply == reply) m_manifestReply = nullptr;
        reply->deleteLater();
        const QByteArray quota = reply->rawHeader("x-slimefinder-quota");
        m_quotaWarning = quota == "warn" ? QStringLiteral("warn")
                         : quota == "exhausted" ? QStringLiteral("exhausted")
                                                 : QString();
        if (st->reported) return;
        if (reply->error() != QNetworkReply::NoError) {
            if (m_manifestCancelRequested) st->cancelled = true;
            if (st->timedOut) { report(false, manifestTimeoutError(timeoutMs), {}); return; }
            if (st->cancelled) { report(false, manifestCancelledError(), {}); return; }
            if (reply->error() == QNetworkReply::TimeoutError) {
                st->timedOut = true;
                report(false, manifestTimeoutError(timeoutMs), {});
                return;
            }
            report(false, normalizedError(reply), {});
            return;
        }
        const QByteArray body = reply->readAll();
        QJsonParseError parseErr{};
        const QJsonDocument doc = QJsonDocument::fromJson(body, &parseErr);
        if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
            report(false, slime::ui::t("ui.cache.download.error.manifestJson"), {});
            return;
        }
        const QJsonObject root = doc.object();
        const int format = root.value(QStringLiteral("formatVersion")).toInt(0);
        if (format != 3) {
            report(false, slime::ui::t("ui.cache.download.error.manifestVersion"), {});
            return;
        }
        QVector<RemoteCachePack> packs;
        const QString fallbackBase = root.value(QStringLiteral("fallbackBaseUrl")).toString();
        const QUrl fallbackManifest = fallbackBase.isEmpty() ? QUrl() : QUrl(fallbackBase);
        const QJsonArray arr = root.value(QStringLiteral("packs")).toArray();
        for (const auto& v : arr) {
            RemoteCachePack p = parseRemotePack(v.toObject(), manifestUrl, fallbackManifest);
            if (!p.file.isEmpty() && p.url.isValid() && p.maxX >= p.minX && p.maxZ >= p.minZ) {
                packs.push_back(std::move(p));
            }
        }
        std::sort(packs.begin(), packs.end(), [](const RemoteCachePack& a, const RemoteCachePack& b) {
            if (a.minZ != b.minZ) return a.minZ < b.minZ;
            return a.minX < b.minX;
        });
        report(true, {}, packs);
    });
}

void CacheDownloadClient::fetchManifestStream(const QUrl& manifestUrl, StreamHeaderCallback header,
                                               StreamPackCallback onPack, StreamDoneCallback done)
{
    if (!manifestUrl.isValid() || manifestUrl.isEmpty()) {
        m_manifestTimedOut = false;
        m_manifestCancelled = false;
        done(false, slime::ui::t("ui.cache.download.error.sourceMissing"));
        return;
    }

    // 单次请求状态：保证 done 恰好回调一次（解析完成、硬超时、取消、网络错误共用）。
    struct State {
        QByteArray body;
        int pos = 0;
        int total = 0;
        bool headerSent = false;
        bool packsStarted = false;
        bool reported = false;
        bool timedOut = false;
        bool cancelled = false;
    };
    auto st = std::make_shared<State>();
    const int timeoutMs = manifestTimeoutMs();
    const quint64 serial = ++m_manifestRequestSerial;
    m_manifestTimedOut = false;
    m_manifestCancelled = false;
    m_manifestCancelRequested = false;

    QNetworkRequest req(manifestUrl);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "SlimeFinder/3.12.3");
    // 禁用 Qt 的空闲 transfer timeout：manifest 的总时长硬超时由本函数的 QTimer 统一负责，
    // 避免两套超时竞争（不同 Qt 版本 transfer timeout 的错误码不一致，可能触发不必要的重试）。
    req.setTransferTimeout(0);
    auto* reply = m_net->get(req);
    m_manifestReply = reply;
    const QPointer<QNetworkReply> replyGuard(reply);

    const auto report = [this, st, serial, done, replyGuard](bool ok, const QString& error) {
        if (st->reported) return;
        st->reported = true;
        if (replyGuard && m_manifestReply == replyGuard.data()) m_manifestReply = nullptr;
        if (serial == m_manifestRequestSerial) {
            m_manifestTimedOut = st->timedOut;
            m_manifestCancelled = st->cancelled;
        }
        if (done) done(ok, error);
    };

    // 总时长硬超时：即使服务端持续慢速输出（transfer timeout 不触发），到点也会 abort。
    QTimer::singleShot(timeoutMs, this, [this, replyGuard, st, report, timeoutMs]() {
        if (!replyGuard) return;
        if (st->reported) {
            // 逻辑上已结束，但服务端可能仍挂着连接：顺手回收。
            if (m_manifestReply == replyGuard.data()) m_manifestReply = nullptr;
            if (replyGuard->isRunning()) replyGuard->abort();
            return;
        }
        st->timedOut = true;
        if (m_manifestReply == replyGuard.data()) m_manifestReply = nullptr;
        replyGuard->abort();
        report(false, manifestTimeoutError(timeoutMs));
    });

    const auto process = [this, st, manifestUrl, header, onPack, report]() {
        if (st->reported) return;
        if (!st->headerSent) {
            const int key = st->body.indexOf("\"totalPacks\"");
            if (key < 0) return;
            int p = key + 12;
            while (p < st->body.size() && (st->body.at(p) == ' ' || st->body.at(p) == ':')) ++p;
            int total = 0;
            while (p < st->body.size() && st->body.at(p) >= '0' && st->body.at(p) <= '9') {
                total = total * 10 + (st->body.at(p) - '0');
                ++p;
            }
            st->total = total;
            st->headerSent = true;
            if (header) header(total);
        }
        if (!st->packsStarted) {
            st->pos = findPacksArray(st->body, st->pos);
            if (st->pos < 0) return;
            st->packsStarted = true;
        }
        while (st->pos < st->body.size()) {
            char c = st->body.at(st->pos);
            while (c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == ',') {
                ++st->pos;
                if (st->pos >= st->body.size()) return;
                c = st->body.at(st->pos);
            }
            if (c == ']') {
                report(true, {});
                return;
            }
            if (c != '{') return;
            const int end = findJsonObjectEnd(st->body, st->pos);
            if (end < 0) return;
            const QByteArray obj = st->body.mid(st->pos, end - st->pos + 1);
            st->pos = end + 1;
            QJsonParseError pe{};
            const QJsonDocument doc = QJsonDocument::fromJson(obj, &pe);
            if (pe.error != QJsonParseError::NoError || !doc.isObject()) continue;
            RemoteCachePack pack = parseRemotePack(doc.object(), manifestUrl, QUrl());
            if (!pack.file.isEmpty() && pack.url.isValid() && pack.maxX >= pack.minX && pack.maxZ >= pack.minZ) {
                if (onPack) onPack(pack);
            }
        }
    };

    QObject::connect(reply, &QNetworkReply::readyRead, this, [reply, st, process]() {
        if (st->reported) return;
        st->body += reply->readAll();
        process();
    });
    QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, st, report, process, timeoutMs]() {
        if (m_manifestReply == reply) m_manifestReply = nullptr;
        reply->deleteLater();
        const QByteArray quota = reply->rawHeader("x-slimefinder-quota");
        m_quotaWarning = quota == "warn" ? QStringLiteral("warn")
                         : quota == "exhausted" ? QStringLiteral("exhausted")
                                                 : QString();
        if (st->reported) return;
        if (reply->error() != QNetworkReply::NoError) {
            if (m_manifestCancelRequested) st->cancelled = true;
            if (st->timedOut) { report(false, manifestTimeoutError(timeoutMs)); return; }
            if (st->cancelled) { report(false, manifestCancelledError()); return; }
            if (reply->error() == QNetworkReply::TimeoutError) {
                st->timedOut = true;
                report(false, manifestTimeoutError(timeoutMs));
                return;
            }
            report(false, normalizedError(reply));
            return;
        }
        st->body += reply->readAll();
        process();
        if (!st->reported) report(false, slime::ui::t("ui.cache.download.error.streamInterrupted"));
    });
}

void CacheDownloadClient::cancelManifestFetch()
{
    if (!m_manifestReply) return;
    m_manifestCancelRequested = true;
    QNetworkReply* reply = m_manifestReply;
    m_manifestReply = nullptr;
    reply->abort();
}

void CacheDownloadClient::downloadPack(const QUrl& packUrl, const RemoteCachePack& pack,
                                       const QString& destPath, DownloadCallback done,
                                       DownloadProgress progress)
{
    if (!packUrl.isValid()) {
        done(false, slime::ui::t("ui.cache.download.error.packUrl"));
        return;
    }
    const QString partPath = destPath + QStringLiteral(".part");
    QDir().mkpath(QFileInfo(destPath).absolutePath());
    const qint64 offset = QFileInfo(partPath).size();
    QNetworkRequest req(packUrl);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "SlimeFinder/3.12.3");
    req.setTransferTimeout(45000);
    if (offset > 0) {
        req.setRawHeader("Range", QByteArray("bytes=") + QByteArray::number(offset) + "-");
    }
    auto* reply = m_net->get(req);
    if (progress) {
        QObject::connect(reply, &QNetworkReply::downloadProgress, this,
                         [progress](qint64 got, qint64 total) { progress(got, total); });
    }
    QObject::connect(reply, &QNetworkReply::finished, this,
                     [this, reply, partPath, destPath, pack, offset, done]() {
                         m_activeReplies.remove(reply);
                         reply->deleteLater();
                         if (m_downloadCancelled) {
                             done(false, QStringLiteral("已取消"));
                             return;
                         }
                         if (reply->error() != QNetworkReply::NoError) {
                             // 保留 .part，下一次可继续断点下载。
                             done(false, normalizedError(reply));
                             return;
                         }
                         const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                         const QByteArray data = reply->readAll();
                         QFile part(partPath);
                         if (offset > 0 && status == 206) {
                             if (!part.open(QIODevice::Append)) {
                                 done(false, slime::ui::t("ui.cache.download.error.tempAppend"));
                                 return;
                             }
                         } else {
                             if (offset > 0 && status == 200) {
                                 // 服务端不支持 Range：重新从头写。
                                 part.close();
                                 QFile::remove(partPath);
                             }
                             if (!part.open(QIODevice::WriteOnly)) {
                                 done(false, slime::ui::t("ui.cache.download.error.tempWrite"));
                                 return;
                             }
                         }
                         if (part.write(data) != data.size()) {
                             part.close();
                             done(false, slime::ui::t("ui.cache.download.error.packWrite"));
                             return;
                         }
                         part.close();
                         const qint64 total = QFileInfo(partPath).size();
                         if (pack.bytes > 0 && total != pack.bytes) {
                             done(false, slime::ui::t("ui.cache.download.error.packSize"));
                             return;
                         }
                         if (!pack.sha256.isEmpty()) {
                             QFile verify(partPath);
                             if (!verify.open(QIODevice::ReadOnly)) {
                                 done(false, slime::ui::t("ui.cache.download.error.tempRead"));
                                 return;
                             }
                             const QByteArray all = verify.readAll();
                             const QString got = QString::fromLatin1(
                                 QCryptographicHash::hash(all, QCryptographicHash::Sha256).toHex());
                             if (got.compare(pack.sha256, Qt::CaseInsensitive) != 0) {
                                 QFile::remove(partPath);
                                 done(false, slime::ui::t("ui.cache.download.error.packSha"));
                                 return;
                             }
                         }
                         QFile::remove(destPath);
                         if (!QFile::rename(partPath, destPath)) {
                             done(false, slime::ui::t("ui.cache.download.error.packReplace"));
                             return;
                         }
                         done(true, {});
                     });

}

void CacheDownloadClient::cancelAllDownloads()
{
    m_downloadCancelled = true;
    const auto replies = m_activeReplies;
    for (QNetworkReply* reply : replies) {
        if (reply) reply->abort();
    }
    m_activeReplies.clear();
}

void CacheDownloadClient::resetDownloadCancellation()
{
    m_downloadCancelled = false;
}

void CacheDownloadClient::downloadPackWithFallback(const QUrl& packUrl, const QUrl& fallbackUrl,
                                                   const RemoteCachePack& pack, const QString& destPath,
                                                   DownloadCallback done, DownloadProgress progress)
{
    if (fallbackUrl.isEmpty() || fallbackUrl == packUrl) {
        downloadPack(packUrl, pack, destPath, done, progress);
        return;
    }
    downloadPack(packUrl, pack, destPath, [this, fallbackUrl, pack, destPath, done, progress](bool ok, const QString& err) {
        if (ok) {
            done(true, {});
            return;
        }
        downloadPack(fallbackUrl, pack, destPath, [done, err](bool ok2, const QString& err2) {
            if (ok2) done(true, {});
            else done(false, err + QStringLiteral(" / ") + err2);
        });
    });
}
