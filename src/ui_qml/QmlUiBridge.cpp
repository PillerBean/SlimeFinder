#include "QmlUiBridge.h"
#include "core/FarmProjection.h"

#include "i18n/UiText.h"
#include "gui/mainwindow/MainWindow.h"
#include "gui/mainwindow/MainWindowWidgets.h"
#include "gui/services/TelemetryClient.h"
#include "gui/widgets/PatternEditorPanel.h"
#include "core/SlimeEngine.h"
#include "core/TimingModel.h"

#include <QApplication>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QClipboard>
#include <QComboBox>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTextEdit>
#include <QLabel>
#include <QDesktopServices>
#include <QQuickWindow>
#include <QTimer>
#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <QUrl>
#include <QDateTime>
#include <QDir>
#include <QStandardPaths>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFile>
#include <QDirIterator>
#include <QTextStream>
#include "MapView.h"
#include "gui/panels/ProgressStreamPanel.h"
#include "gui/dialogs/HelpDialog.h"
#include <QOperatingSystemVersion>
#include "gui/panels/FeedbackPanel.h"
#include "gui/panels/LogPanel.h"
#include <QPlainTextEdit>
#include <QRegularExpression>
#include "gui/dialogs/CacheDownloadDialog.h"
#include "gui/dialogs/CacheZipImportDialog.h"

#include <algorithm>
#include <cmath>

namespace slime {

namespace {

QString comboCurrentText(QComboBox* box)
{
    return box ? box->currentText() : QString();
}

QStringList comboTexts(QComboBox* box)
{
    QStringList out;
    if (!box) return out;
    for (int i = 0; i < box->count(); ++i) out << box->itemText(i);
    return out;
}

void selectComboText(QComboBox* box, const QString& text)
{
    if (!box) return;
    const int idx = box->findText(text);
    if (idx >= 0) box->setCurrentIndex(idx);
}

int cellStateValue(CellState state)
{
    return static_cast<int>(state);
}

} // namespace

QmlUiBridge::QmlUiBridge(MainWindow* window, QObject* parent)
    : QObject(parent), m_window(window)
{
    if (m_window && m_window->m_w && m_window->m_w->bRadius)
        m_cacheBuildRadius = m_window->m_w->bRadius->value();
    if (m_window) {
        // QML has its own validation and feedback surface. Suppress legacy modal
        // confirmation boxes from the hidden Widgets window during the migration.
        m_window->m_uiQuiet = true;
        for (auto* box : { m_window->m_w->bedrockVersionCombo, m_window->m_w->mapVersionCombo }) {
            if (!box) continue;
            connect(box, &QComboBox::currentTextChanged, this, [this]() {
                emit versionsChanged();
            });
        }
    }

    m_cacheClient = std::make_unique<CacheDownloadClient>(this);
    m_timer.setInterval(120);
    connect(&m_timer, &QTimer::timeout, this, &QmlUiBridge::poll);
    m_timer.start();
    poll();
}

int QmlUiBridge::platform() const
{
    if (!m_window || !m_window->m_w) return 0;
    return m_window->m_w->bedrockRadio->isChecked() ? 1 : 0;
}

void QmlUiBridge::setPlatform(int value)
{
    if (!m_window || !m_window->m_w) return;
    if (value == 1) m_window->m_w->bedrockRadio->setChecked(true);
    else m_window->m_w->javaRadio->setChecked(true);
    if (m_window->m_hasLastOutcome) rebuildResults();
    emit platformChanged();
    emit versionsChanged();
    emit worldGenChanged();
    emit canStartChanged();
}

QString QmlUiBridge::javaVersion() const
{
    return m_window && m_window->m_w ? comboCurrentText(m_window->m_w->mapVersionCombo) : QString();
}

void QmlUiBridge::setJavaVersion(const QString& value)
{
    if (m_window && m_window->m_w) selectComboText(m_window->m_w->mapVersionCombo, value);
    const bool wgChanged = normalizeWorldGenForVersion();
    // Projection export follows the currently selected Java version.  The
    // search result itself is version-independent for slime/ring geometry, so
    // refresh row metadata (and the overlay) immediately instead of keeping a
    // stale snapshot of the version selected when the search finished.
    if (wgChanged) {
        invalidateWorldGenDependentState();
    } else if (m_window && m_window->m_hasLastOutcome) {
        rebuildResults();
        m_window->updateMapFromForm(true);
    }
    emit javaVersionChanged();
    emit worldGenChanged();
}

QString QmlUiBridge::bedrockVersion() const
{
    return m_window && m_window->m_w ? comboCurrentText(m_window->m_w->bedrockVersionCombo) : QString();
}

void QmlUiBridge::setBedrockVersion(const QString& value)
{
    if (m_window && m_window->m_w) selectComboText(m_window->m_w->bedrockVersionCombo, value);
    emit bedrockVersionChanged();
}

QStringList QmlUiBridge::javaVersions() const
{
    return m_window && m_window->m_w ? comboTexts(m_window->m_w->mapVersionCombo) : QStringList();
}

QStringList QmlUiBridge::bedrockVersions() const
{
    return m_window && m_window->m_w ? comboTexts(m_window->m_w->bedrockVersionCombo) : QStringList();
}

// ---- Java-only world generation type  ------------------------------------
// Three UI choices: 默认/巨大化 (same biome layout), 群系巨大化, 单一群系.
// The type is global for search, map, AFK, multi-farm and projection metadata.
namespace {
void worldGenAllowedTypes(int versionId, std::vector<slime::WorldGenType>& out)
{
    out.clear();
    out.push_back(slime::WorldGenType::DefaultOrAmplified);
    if (versionId < 0) return;
    if (slime::isWorldGenSupportedForVersion(versionId, slime::WorldGenType::LargeBiomes))
        out.push_back(slime::WorldGenType::LargeBiomes);
    if (slime::isWorldGenSupportedForVersion(versionId, slime::WorldGenType::SingleBiome))
        out.push_back(slime::WorldGenType::SingleBiome);
}
} // namespace

QStringList QmlUiBridge::worldGenChoices() const
{
    QStringList out;
    std::vector<slime::WorldGenType> types;
    worldGenAllowedTypes(m_window ? m_window->m_mapJavaVersionId : -1, types);
    for (slime::WorldGenType t : types) {
        if (t == slime::WorldGenType::LargeBiomes) out << tr("群系巨大化");
        else if (t == slime::WorldGenType::SingleBiome) out << tr("单一群系");
        else out << tr("默认 / 巨大化");
    }
    return out;
}

int QmlUiBridge::worldGenIndex() const
{
    if (!m_window) return 0;
    std::vector<slime::WorldGenType> types;
    worldGenAllowedTypes(m_window ? m_window->m_mapJavaVersionId : -1, types);
    for (size_t i = 0; i < types.size(); ++i)
        if (types[i] == m_window->m_worldGen.type) return static_cast<int>(i);
    return 0;
}

bool QmlUiBridge::normalizeWorldGenForVersion()
{
    if (!m_window) return false;
    slime::WorldGenOptions wg = m_window->m_worldGen;
    if (!slime::isWorldGenSupportedForVersion(m_window->m_mapJavaVersionId, wg.type))
        wg.type = slime::WorldGenType::DefaultOrAmplified;
    if (wg.type == slime::WorldGenType::SingleBiome &&
        !slime::isSingleBiomeValidForVersion(m_window->m_mapJavaVersionId, wg.singleBiomeId)) {
        const auto choices = slime::singleBiomeChoicesForVersion(m_window->m_mapJavaVersionId);
        if (!choices.empty()) wg.singleBiomeId = choices.front().id;
        else wg.type = slime::WorldGenType::DefaultOrAmplified;
    }
    if (wg == m_window->m_worldGen) return false;
    m_window->m_worldGen = wg;
    return true;
}

void QmlUiBridge::invalidateWorldGenDependentState()
{
    if (!m_window) return;
    m_window->m_ringBiome.reset();
    m_window->m_ringBiomeVersion = -1;
    m_window->m_ringUiState.reset();
    m_window->clearResultsForNewSearch();
    m_window->updateMapFromForm(true);
    m_window->saveMapVersionToConfig();
    rebuildResults();
}

void QmlUiBridge::setWorldGenIndex(int index)
{
    if (!m_window || platform() != 0 || running()) return;
    std::vector<slime::WorldGenType> types;
    worldGenAllowedTypes(m_window ? m_window->m_mapJavaVersionId : -1, types);
    if (index < 0 || index >= static_cast<int>(types.size())) return;
    if (m_window->m_worldGen.type == types[static_cast<size_t>(index)]) return;
    m_window->m_worldGen.type = types[static_cast<size_t>(index)];
    normalizeWorldGenForVersion();
    invalidateWorldGenDependentState();
    emit worldGenChanged();
}

bool QmlUiBridge::worldGenAvailable() const
{
    return m_window && platform() == 0;
}

QString QmlUiBridge::worldGenSummary() const
{
    if (!m_window) return QString();
    const auto& wg = m_window->m_worldGen;
    if (wg.type == slime::WorldGenType::LargeBiomes) return tr("群系巨大化");
    if (wg.type == slime::WorldGenType::SingleBiome) {
        const char* n = slime::singleBiomeChoiceName(m_window->m_mapJavaVersionId, wg.singleBiomeId);
        QString s = tr("单一群系") + QStringLiteral(" · ") +
                    QString::fromUtf8(n && *n ? n : slime::BiomeMap::nameFor(wg.singleBiomeId));
        if (singleBiomeZeroWeight()) s += QStringLiteral(" · ") + tr("不刷史莱姆");
        return s;
    }
    return tr("默认 / 巨大化");
}

QStringList QmlUiBridge::singleBiomeLabels() const
{
    QStringList out;
    if (!m_window) return out;
    for (const auto& c : slime::singleBiomeChoicesForVersion(m_window->m_mapJavaVersionId))
        out << QString::fromUtf8(c.label ? c.label : c.name);
    return out;
}

int QmlUiBridge::singleBiomeIndex() const
{
    if (!m_window) return 0;
    const auto choices = slime::singleBiomeChoicesForVersion(m_window->m_mapJavaVersionId);
    for (size_t i = 0; i < choices.size(); ++i)
        if (choices[i].id == m_window->m_worldGen.singleBiomeId) return static_cast<int>(i);
    return 0;
}

void QmlUiBridge::setSingleBiomeIndex(int index)
{
    if (!m_window || platform() != 0 || running()) return;
    if (m_window->m_worldGen.type != slime::WorldGenType::SingleBiome) return;
    const auto choices = slime::singleBiomeChoicesForVersion(m_window->m_mapJavaVersionId);
    if (index < 0 || index >= static_cast<int>(choices.size())) return;
    if (m_window->m_worldGen.singleBiomeId == choices[static_cast<size_t>(index)].id) return;
    m_window->m_worldGen.singleBiomeId = choices[static_cast<size_t>(index)].id;
    normalizeWorldGenForVersion();
    invalidateWorldGenDependentState();
    emit worldGenChanged();
}

double QmlUiBridge::singleBiomeWeight() const
{
    if (!m_window) return 0.0;
    return slime::spawnWeight(m_window->m_worldGen.singleBiomeId, slime::Platform::Java);
}

bool QmlUiBridge::singleBiomeZeroWeight() const
{
    return singleBiomeWeight() <= 1e-12;
}

QString QmlUiBridge::singleBiomeInfo() const
{
    if (!m_window || m_window->m_worldGen.type != slime::WorldGenType::SingleBiome)
        return QString();
    QString s = tr("史莱姆刷怪权重") + QStringLiteral(" ") +
                QString::number(singleBiomeWeight(), 'f', 2);
    if (singleBiomeZeroWeight())
        s += QStringLiteral(" · ") + tr("该群系不刷史莱姆，可刷怪面积为 0");
    return s;
}

QString QmlUiBridge::seed() const
{
    return m_window && m_window->m_w && m_window->m_w->seedEdit
               ? m_window->m_w->seedEdit->text()
               : QString();
}

void QmlUiBridge::setSeed(const QString& value)
{
    if (m_window && m_window->m_w && m_window->m_w->seedEdit)
        m_window->m_w->seedEdit->setText(value);
    emit seedChanged();
    emit canStartChanged();
}

int QmlUiBridge::searchMode() const
{
    if (!m_window || !m_window->m_w) return 0;
    if (m_window->m_w->strictRadio->isChecked()) return 0;
    if (m_window->m_w->shapeSquareRadio->isChecked()) return 2;
    return 1;
}

void QmlUiBridge::setSearchMode(int value)
{
    if (!m_window || !m_window->m_w) return;
    if (value == 0) {
        m_window->m_w->strictRadio->setChecked(true);
    } else {
        m_window->m_w->farmRadio->setChecked(true);
        if (value == 2) m_window->m_w->shapeSquareRadio->setChecked(true);
        else m_window->m_w->shapeRingRadio->setChecked(true);
    }
    emit searchModeChanged();
    emit canStartChanged();
}


int QmlUiBridge::cacheBuildRadius() const
{
    if (m_cacheBuildRadius > 0) return m_cacheBuildRadius;
    return m_window && m_window->m_w && m_window->m_w->bRadius
               ? m_window->m_w->bRadius->value() : 1000;
}
void QmlUiBridge::setCacheBuildRadius(int value)
{
    m_cacheBuildRadius = std::clamp(value, 1, 31250000);
    emit cacheBuildRadiusChanged();
}

int QmlUiBridge::radius() const
{
    return m_window && m_window->m_w && m_window->m_w->rangeRadius
               ? m_window->m_w->rangeRadius->value()
               : 0;
}

void QmlUiBridge::setRadius(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->rangeRadius)
        m_window->m_w->rangeRadius->setValue(value);
    emit radiusChanged();
}

int QmlUiBridge::startX() const
{
    return m_window && m_window->m_w && m_window->m_w->startX
               ? m_window->m_w->startX->value()
               : 0;
}

void QmlUiBridge::setStartX(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->startX)
        m_window->m_w->startX->setValue(value);
    emit startXChanged();
}

int QmlUiBridge::startZ() const
{
    return m_window && m_window->m_w && m_window->m_w->startZ
               ? m_window->m_w->startZ->value()
               : 0;
}

void QmlUiBridge::setStartZ(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->startZ)
        m_window->m_w->startZ->setValue(value);
    emit startZChanged();
}

int QmlUiBridge::targetCount() const
{
    return m_window && m_window->m_w && m_window->m_w->targetCount
               ? m_window->m_w->targetCount->value()
               : 1;
}

void QmlUiBridge::setTargetCount(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->targetCount)
        m_window->m_w->targetCount->setValue(value);
    emit targetCountChanged();
}

int QmlUiBridge::threads() const
{
    return m_window && m_window->m_w && m_window->m_w->threads
               ? m_window->m_w->threads->value()
               : 1;
}

void QmlUiBridge::setThreads(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->threads)
        m_window->m_w->threads->setValue(value);
    emit threadsChanged();
}

bool QmlUiBridge::gpuEnabled() const
{
    return m_window && m_window->m_w && m_window->m_w->gpuCheck
               ? m_window->m_w->gpuCheck->isChecked()
               : false;
}

void QmlUiBridge::setGpuEnabled(bool value)
{
    if (m_window && m_window->m_w && m_window->m_w->gpuCheck)
        m_window->m_w->gpuCheck->setChecked(value);
    emit gpuEnabledChanged();
}

bool QmlUiBridge::lockDirection() const
{
    return m_window && m_window->m_w && m_window->m_w->lockDir
               ? m_window->m_w->lockDir->isChecked()
               : false;
}

void QmlUiBridge::setLockDirection(bool value)
{
    if (m_window && m_window->m_w && m_window->m_w->lockDir)
        m_window->m_w->lockDir->setChecked(value);
    emit lockDirectionChanged();
}

int QmlUiBridge::patternRows() const
{
    if (!m_window) return 5;
    return m_window->m_pattern.empty() ? 5 : m_window->m_pattern.rows();
}

int QmlUiBridge::patternCols() const
{
    if (!m_window) return 5;
    return m_window->m_pattern.empty() ? 5 : m_window->m_pattern.cols();
}

QVariantList QmlUiBridge::patternCells() const
{
    QVariantList out;
    const int rows = patternRows();
    const int cols = patternCols();
    if (!m_window || m_window->m_pattern.empty()) {
        for (int i = 0; i < rows * cols; ++i) out << 0;
        return out;
    }
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c)
            out << cellStateValue(m_window->m_pattern.at(r, c));
    return out;
}

bool QmlUiBridge::canStart() const
{
    if (!m_window || !m_window->m_w) return false;
    if (running()) return false;
    if (seed().trimmed().isEmpty()) return false;
    if (searchMode() == 0) {
        if (!m_window->m_patternSet || m_window->m_pattern.empty()) return false;
        if (m_window->m_pattern.activeCount() <= 0) return false;
    }
    return true;
}

bool QmlUiBridge::searchRunning() const
{
    return m_window && (m_window->m_running || m_window->m_ringSearching ||
                        m_window->m_multiFarmSearching);
}

bool QmlUiBridge::searchUsesGpu() const
{
    if (!searchRunning() || !m_window) return false;
    // 读取当前运行会话实际选择的后端；不能按“上次结果”或实时搜索模式推断。
    if (searchMode() == 1) return m_window->ringSearchUsesGpuNow();
    return m_window->m_activeSearchUsesGpu;
}

QString QmlUiBridge::tr(const QString& source) const
{
    if (!m_window) return source;
    const QString lang = m_window->m_settings.language.trimmed();
    if (lang.isEmpty() || lang == QLatin1String("zh-CN") || lang == QLatin1String("zh"))
        return source;
    if (m_qmlTranslationLang != lang) {
        m_qmlTranslationLang = lang;
        m_qmlTranslations.clear();
        const QString path = QCoreApplication::applicationDirPath() +
                             QStringLiteral("/assets/i18n/qml-") + lang + QStringLiteral(".json");
        QFile f(path);
        if (f.open(QIODevice::ReadOnly)) {
            const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
            for (auto it = obj.begin(); it != obj.end(); ++it) {
                if (it.value().isString())
                    m_qmlTranslations.insert(it.key(), it.value().toString());
            }
        }
    }
    return m_qmlTranslations.value(source, source);
}

QString QmlUiBridge::tr(const QString& source, int revision) const
{
    Q_UNUSED(revision);
    return tr(source);
}

QVariantMap QmlUiBridge::timingPreview() const
{
    QVariantMap out;
    out.insert(QStringLiteral("ok"), false);
    out.insert(QStringLiteral("noLocalData"), true);
    if (!m_window || !m_window->m_w) return out;
    if (searchMode() == 2) {
        out.insert(QStringLiteral("kind"), QStringLiteral("multi"));
        return out;
    }
    slime::TimingContext tc;
    tc.version = platform() == 1 ? slime::Version::Bedrock : slime::Version::Java;
    tc.threads = (std::max)(1, threads());
    tc.targetCount = (std::max)(1, targetCount());
    const qint64 spanBlocks = static_cast<qint64>(radius()) * 2 + 1;
    const qint64 spanChunks = (spanBlocks + 15) / 16;
    tc.workChunks = (std::max)(qint64{ 1 }, spanChunks * spanChunks);
    if (searchMode() == 1) {
        tc.kind = slime::TimingKind::Ring;
        tc.variant = ringScanMode() == 2 ? 1 : (ringScanMode() == 1 ? 2 : 0);
        tc.sourceClass = (gpuEnabled() && gpuAvailable()) ? 1 : 0;
        tc.gpuUsed = tc.sourceClass == 1;
        tc.cacheUsed = false;
        out.insert(QStringLiteral("kind"), QStringLiteral("ring"));
    } else {
        tc.kind = slime::TimingKind::Window;
        tc.sourceClass = (gpuEnabled() && gpuAvailable()) ? 1 : 0;
        tc.gpuUsed = tc.sourceClass == 1;
        tc.cacheUsed = false;
        out.insert(QStringLiteral("kind"), QStringLiteral("pattern"));
    }
    const auto pred = slime::TimingModel::instance().predict(tc);
    out.insert(QStringLiteral("ok"), pred.ok);
    out.insert(QStringLiteral("noLocalData"), pred.noLocalData);
    out.insert(QStringLiteral("seconds"), pred.seconds);
    out.insert(QStringLiteral("lowSec"), pred.lowSec);
    out.insert(QStringLiteral("highSec"), pred.highSec);
    out.insert(QStringLiteral("sampleCount"), pred.sampleCount);
    out.insert(QStringLiteral("model"), QString::fromStdString(pred.modelName));
    out.insert(QStringLiteral("fromDefault"), pred.fromDefault);
    out.insert(QStringLiteral("hasInterval"), pred.hasInterval);
    out.insert(QStringLiteral("workChunks"), QVariant::fromValue(tc.workChunks));
    return out;
}

bool QmlUiBridge::searchPrescanCacheHit() const
{
    if (!searchRunning() || !m_window || searchMode() != 1) return false;
    return m_window->ringPrescanCacheHitNow();
}

bool QmlUiBridge::running() const
{
    return m_window && (m_window->m_running || m_window->m_ringSearching ||
                        m_window->m_multiFarmSearching || m_window->m_buildActive);
}


QString QmlUiBridge::sessionPhase() const
{
    return QString::fromLatin1(slime::searchSessionPhaseKey(m_session.phase()));
}
QString QmlUiBridge::sessionBackend() const
{
    return QString::fromLatin1(slime::searchSessionBackendKey(m_session.backend()));
}
bool QmlUiBridge::sessionDeterminate() const { return m_session.determinate(); }
double QmlUiBridge::sessionProgress() const { return m_session.progress(); }
QString QmlUiBridge::sessionError() const { return QString::fromStdString(m_session.error()); }
QString QmlUiBridge::contactHtml() const
{
    return slime::ui::t("ui.8be6653c4033").arg(QStringLiteral("liguodong1209@163.com"));
}

QString QmlUiBridge::creditsHtml() const
{
    return slime::ui::t("ui.b857b5d1e865");
}

QString QmlUiBridge::telemetryHtml() const
{
    return QStringLiteral("<p>%1</p><p>%2</p><p>%3</p>")
        .arg(slime::ui::t("ui.ca9adb9a211a"), slime::ui::t("ui.19e2f2997722"),
             slime::ui::t("ui.95f20e8a62c3"));
}

bool QmlUiBridge::telemetryEnabled() const
{
    return m_window && m_window->m_telemetry && m_window->m_telemetry->enabled();
}

void QmlUiBridge::setTelemetryEnabled(bool enabled)
{
    if (!m_window || !m_window->m_telemetry) return;
    if (m_window->m_telemetry->enabled() == enabled) return;
    m_window->m_telemetry->setSettings(enabled, m_window->m_telemetry->endpoint());
    m_window->updateTelemetryNotice();
    emit telemetryEnabledChanged();
}



void QmlUiBridge::syncSearchSession()
{
    const auto before = m_session.snapshot();
    if (running()) {
        if (m_session.phase() == slime::SearchSessionPhase::Idle) {
            m_session.begin(searchUsesGpu() ? slime::SearchSessionBackend::GPU
                                            : slime::SearchSessionBackend::CPU,
                            progressDeterminate());
        } else {
            m_session.setBackend(searchUsesGpu() ? slime::SearchSessionBackend::GPU
                                                 : slime::SearchSessionBackend::CPU);
            if (m_searchWasCancelled) m_session.requestCancel();
            m_session.setDeterminate(progressDeterminate());
            if (progressDeterminate()) m_session.setProgress(progressExact());
        }
    } else if (m_session.active()) {
        if (m_searchWasCancelled) {
            m_session.finishCancelled();
        } else if (!m_lastError.isEmpty()) {
            m_session.finish(false, false, m_lastError.toStdString());
        } else {
            // 多人农场结果不写入 m_results（结构化方案在 m_multiPlans / resultReport）；
            // 仅按 resultCount 判断会把有方案的多人完成误报成 Empty。
            const bool multiHasOutput = searchMode() == 2 && m_window &&
                                        !m_window->m_multiPlans.empty();
            m_session.finish(true, resultCount() == 0 && !multiHasOutput);
        }
    }
    const auto& after = m_session.snapshot();
    if (before.phase != after.phase || before.backend != after.backend ||
        before.determinate != after.determinate || before.progress != after.progress ||
        before.error != after.error) {
        emit sessionChanged();
    }
}

bool QmlUiBridge::progressDeterminate() const
{
    if (!running() || !m_window || !m_window->m_w || !m_window->m_w->progress) return false;
    // Pattern CPU / multi-farm / cache build expose a real 0..1000 range.
    // Ring searches set the legacy bar to busy mode (maximum 0), and the GPU
    // pattern phase also switches to busy mode.
    return m_window->m_w->progress->maximum() > 0;
}

double QmlUiBridge::progressExact() const
{
    if (m_window && m_window->m_exactProgressValid)
        return std::clamp(m_window->m_exactProgress, 0.0, 1.0);
    return progress();
}

QString QmlUiBridge::progressInfo() const
{
    return m_window && m_window->m_w && m_window->m_w->progressInfo
               ? m_window->m_w->progressInfo->text() : QString();
}
QString QmlUiBridge::progressPercentText() const
{
    return m_window && m_window->m_w && m_window->m_w->progressPercent
               ? m_window->m_w->progressPercent->text() : QString();
}
QString QmlUiBridge::progressElapsedText() const
{
    return m_window && m_window->m_w && m_window->m_w->progressElapsed
               ? m_window->m_w->progressElapsed->text() : QString();
}
QString QmlUiBridge::progressEtaText() const
{
    return m_window && m_window->m_w && m_window->m_w->progressEta
               ? m_window->m_w->progressEta->text() : QString();
}

double QmlUiBridge::progress() const
{
    if (!m_window || !m_window->m_w || !m_window->m_w->progress) return 0.0;
    const auto* p = m_window->m_w->progress;
    if (p->maximum() <= 0) return 0.0;
    return std::clamp(static_cast<double>(p->value()) / p->maximum(), 0.0, 1.0);
}

QString QmlUiBridge::stage() const
{
    return m_window && m_window->m_w && m_window->m_w->progressStage
               ? m_window->m_w->progressStage->text()
               : QString();
}

QString QmlUiBridge::status() const
{
    return m_window && m_window->m_w && m_window->m_w->progressInfo
               ? m_window->m_w->progressInfo->text()
               : QString();
}

QString QmlUiBridge::eta() const
{
    return m_window && m_window->m_w && m_window->m_w->progressEta
               ? m_window->m_w->progressEta->text()
               : QString();
}


int QmlUiBridge::ringScanMode() const
{
    return m_window && m_window->m_w && m_window->m_w->ringScanCombo
               ? m_window->m_w->ringScanCombo->currentIndex() : 0;
}
void QmlUiBridge::setRingScanMode(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->ringScanCombo)
        m_window->m_w->ringScanCombo->setCurrentIndex(value);
    emit ringScanModeChanged();
}
bool QmlUiBridge::minCoverageEnabled() const
{
    return m_window && m_window->m_w && m_window->m_w->minCoverageEnabled
               ? m_window->m_w->minCoverageEnabled->isChecked() : false;
}
void QmlUiBridge::setMinCoverageEnabled(bool value)
{
    if (m_window && m_window->m_w && m_window->m_w->minCoverageEnabled)
        m_window->m_w->minCoverageEnabled->setChecked(value);
    emit coverageChanged();
}
double QmlUiBridge::minCoverage() const
{
    return m_window && m_window->m_w && m_window->m_w->minCoverage
               ? m_window->m_w->minCoverage->value() : 0.0;
}
void QmlUiBridge::setMinCoverage(double value)
{
    if (m_window && m_window->m_w && m_window->m_w->minCoverage)
        m_window->m_w->minCoverage->setValue(value);
    emit coverageChanged();
}
int QmlUiBridge::bedrockSimDistance() const
{
    return m_window && m_window->m_w && m_window->m_w->simDistance
               ? m_window->m_w->simDistance->value() : 8;
}
void QmlUiBridge::setBedrockSimDistance(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->simDistance)
        m_window->m_w->simDistance->setValue(value);
    emit bedrockSimDistanceChanged();
}
int QmlUiBridge::multiCenterX() const
{
    return m_window && m_window->m_w && m_window->m_w->multiCenterX
               ? m_window->m_w->multiCenterX->value() : 0;
}
void QmlUiBridge::setMultiCenterX(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->multiCenterX)
        m_window->m_w->multiCenterX->setValue(value);
    emit multiChanged();
}
int QmlUiBridge::multiCenterZ() const
{
    return m_window && m_window->m_w && m_window->m_w->multiCenterZ
               ? m_window->m_w->multiCenterZ->value() : 0;
}
void QmlUiBridge::setMultiCenterZ(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->multiCenterZ)
        m_window->m_w->multiCenterZ->setValue(value);
    emit multiChanged();
}
int QmlUiBridge::multiSearchHalf() const
{
    return m_window && m_window->m_w && m_window->m_w->multiSearchHalf
               ? m_window->m_w->multiSearchHalf->value() : 128;
}
void QmlUiBridge::setMultiSearchHalf(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->multiSearchHalf)
        m_window->m_w->multiSearchHalf->setValue(value);
    emit multiChanged();
}
int QmlUiBridge::multiScatterHalf() const
{
    return m_window && m_window->m_w && m_window->m_w->multiScatterHalf
               ? m_window->m_w->multiScatterHalf->value() : 64;
}
void QmlUiBridge::setMultiScatterHalf(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->multiScatterHalf)
        m_window->m_w->multiScatterHalf->setValue(value);
    emit multiChanged();
}
int QmlUiBridge::multiPortalCount() const
{
    return m_window && m_window->m_w && m_window->m_w->multiPortalCount
               ? m_window->m_w->multiPortalCount->value() : 4;
}
void QmlUiBridge::setMultiPortalCount(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->multiPortalCount)
        m_window->m_w->multiPortalCount->setValue(value);
    emit multiChanged();
}
double QmlUiBridge::multiTimeHours() const
{
    return m_window && m_window->m_w && m_window->m_w->multiTimeHours
               ? m_window->m_w->multiTimeHours->value() : 0.5;
}
void QmlUiBridge::setMultiTimeHours(double value)
{
    if (m_window && m_window->m_w && m_window->m_w->multiTimeHours)
        m_window->m_w->multiTimeHours->setValue(value);
    emit multiChanged();
}
bool QmlUiBridge::multiInfiniteTime() const
{
    return m_window && m_window->m_w && m_window->m_w->multiInfiniteTime
               ? m_window->m_w->multiInfiniteTime->isChecked() : false;
}
void QmlUiBridge::setMultiInfiniteTime(bool value)
{
    if (m_window && m_window->m_w && m_window->m_w->multiInfiniteTime)
        m_window->m_w->multiInfiniteTime->setChecked(value);
    emit multiChanged();
}
int QmlUiBridge::multiMode() const
{
    return m_window && m_window->m_w && m_window->m_w->multiMode
               ? m_window->m_w->multiMode->currentIndex() : 0;
}
void QmlUiBridge::setMultiMode(int value)
{
    if (m_window && m_window->m_w && m_window->m_w->multiMode)
        m_window->m_w->multiMode->setCurrentIndex(value);
    emit multiChanged();
}

QString QmlUiBridge::multiEstimate() const
{
    return m_window && m_window->m_w && m_window->m_w->multiEstimate
               ? m_window->m_w->multiEstimate->text() : QString();
}
QString QmlUiBridge::multiHint() const
{
    return m_window && m_window->m_w && m_window->m_w->multiHint
               ? m_window->m_w->multiHint->text() : QString();
}
double QmlUiBridge::multiSimQ() const
{
    return m_window && m_window->m_w && m_window->m_w->multiSimQ
               ? m_window->m_w->multiSimQ->value() : 5.0;
}
void QmlUiBridge::setMultiSimQ(double value)
{
    if (m_window && m_window->m_w && m_window->m_w->multiSimQ)
        m_window->m_w->multiSimQ->setValue(value);
    emit multiSimChanged();
}
QString QmlUiBridge::multiSimUpper() const
{
    // QML 直接使用原始数值（左侧已有「模拟上界」标签）；经典 QLabel 仍保留完整句子。
    if (!m_window) return QString();
    const auto& s = m_window->m_multiSim;
    if (!(s.has && s.upperScore > 0.0 && std::isfinite(s.upperScore))) return QStringLiteral("—");
    return QString::number(s.upperScore, 'f', 2);
}
double QmlUiBridge::multiSimPercent() const
{
    // 0..100（未生成模拟上界时为 0）；进度条使用它，不再从带标签的经典文案里 parseFloat。
    if (!m_window) return 0.0;
    const auto& s = m_window->m_multiSim;
    if (!(s.has && s.upperScore > 0.0 && std::isfinite(s.upperScore) && s.hasBest)) return 0.0;
    const double best = static_cast<double>(s.currentBestScaled) / 1e9;
    if (!(best >= 0.0)) return 0.0;
    return std::clamp(best / s.upperScore * 100.0, 0.0, 100.0);
}
QString QmlUiBridge::multiSimRatio() const
{
    // 只返回百分比/破折号（例如 "21.09%"）；QML 自己拼「当前 / 上界」标签，避免标签套标签重叠。
    if (!m_window) return QString();
    const auto& s = m_window->m_multiSim;
    if (!(s.has && s.upperScore > 0.0 && std::isfinite(s.upperScore) && s.hasBest))
        return QStringLiteral("—");
    const double best = static_cast<double>(s.currentBestScaled) / 1e9;
    if (!(best >= 0.0)) return QStringLiteral("—");
    return QString::number(best / s.upperScore * 100.0, 'f', 2) + QLatin1Char('%');
}
QString QmlUiBridge::multiSimPrevious() const
{
    return m_window && m_window->m_w && m_window->m_w->multiSimPrevious
               ? m_window->m_w->multiSimPrevious->text() : QString();
}
QString QmlUiBridge::multiSimGap() const
{
    return m_window && m_window->m_w && m_window->m_w->multiSimGap
               ? m_window->m_w->multiSimGap->text() : QString();
}
QString QmlUiBridge::multiSimWarning() const
{
    // QML 用字符串长度决定是否显示警告条；旧标签初始文本就是「模拟口径超出…」，
    // 必须尊重 updateMultiFarmSimulationLabels() 设置的隐藏状态，否则空闲时也会误显示警告。
    return m_window && m_window->m_w && m_window->m_w->multiSimWarning &&
                   !m_window->m_w->multiSimWarning->isHidden()
               ? m_window->m_w->multiSimWarning->text() : QString();
}
QString QmlUiBridge::multiSimModel() const
{
    return m_window && m_window->m_w && m_window->m_w->multiSimModel
               ? m_window->m_w->multiSimModel->text() : QString();
}

QString QmlUiBridge::resultReport() const
{
    return m_window && m_window->m_w && m_window->m_w->resultView
               ? m_window->m_w->resultView->toPlainText() : QString();
}

QString QmlUiBridge::resultSummary() const
{
    return m_window && m_window->m_w && m_window->m_w->infoStats
               ? m_window->m_w->infoStats->text()
               : QString();
}

QVariantList QmlUiBridge::results() const
{
    return m_results;
}

int QmlUiBridge::resultCount() const
{
    return m_results.size();
}

// v3.18.5：多人农场结果卡片的数据模型。
// 直接把 m_multiPlans 转成 QML 可读的 QVariantList/QVariantMap；只读展示数据，
// 不改规划器语义。显示文案使用 ui.* 语言包（随当前语言实时生成）。
QVariantList QmlUiBridge::multiPlans() const
{
    QVariantList out;
    if (!m_window) return out;
    const auto& plans = m_window->m_multiPlans;
    out.reserve(static_cast<int>(plans.size()));
    for (size_t i = 0; i < plans.size(); ++i) {
        const MultiFarmPlan& p = plans[i];
        QVariantMap m;
        m.insert(QStringLiteral("index"), static_cast<int>(i));
        m.insert(QStringLiteral("score"), p.score);
        m.insert(QStringLiteral("scoreText"), QString::number(p.score, 'f', 6));
        m.insert(QStringLiteral("smallRectText"),
                 slime::ui::t("ui.multiFarm.result.smallRect")
                     .arg(p.smallMinX).arg(p.smallMaxX)
                     .arg(p.smallMinZ).arg(p.smallMaxZ));
        m.insert(QStringLiteral("smallMinX"), p.smallMinX);
        m.insert(QStringLiteral("smallMaxX"), p.smallMaxX);
        m.insert(QStringLiteral("smallMinZ"), p.smallMinZ);
        m.insert(QStringLiteral("smallMaxZ"), p.smallMaxZ);

        QVariantList portals;
        portals.reserve(static_cast<int>(p.portals.size()));
        for (const MultiFarmPortal& portal : p.portals) {
            QVariantMap pm;
            pm.insert(QStringLiteral("netherX"), portal.netherX);
            pm.insert(QStringLiteral("netherZ"), portal.netherZ);
            pm.insert(QStringLiteral("overX"), portal.overX);
            pm.insert(QStringLiteral("overZ"), portal.overZ);
            // 复制到游戏时保留当前 Y（传送门报告未给出可靠的 Y，不能编造固定高度）。
            pm.insert(QStringLiteral("netherCommand"),
                      QStringLiteral("/tp @s %1 ~ %2").arg(portal.netherX).arg(portal.netherZ));
            pm.insert(QStringLiteral("overCommand"),
                      QStringLiteral("/tp @s %1 ~ %2").arg(portal.overX).arg(portal.overZ));
            portals << pm;
        }
        m.insert(QStringLiteral("portalCount"), portals.size());
        m.insert(QStringLiteral("portals"), portals);

        QVariantList tools;
        tools.reserve(static_cast<int>(p.tools.size()));
        for (const MultiFarmTool& tool : p.tools) {
            QVariantMap tm;
            tm.insert(QStringLiteral("x"), tool.x);
            tm.insert(QStringLiteral("y"), tool.y);
            tm.insert(QStringLiteral("z"), tool.z);
            tm.insert(QStringLiteral("command"),
                      QStringLiteral("/tp @s %1 %2 %3").arg(tool.x).arg(tool.y).arg(tool.z));
            tools << tm;
        }
        m.insert(QStringLiteral("toolCount"), tools.size());
        m.insert(QStringLiteral("tools"), tools);

        const MultiFarmToolCoverage& cov = p.coverage;
        const QString yes = slime::ui::t("ui.multiFarm.result.yes");
        const QString no = slime::ui::t("ui.multiFarm.result.no");
        m.insert(QStringLiteral("coverageText"),
                 slime::ui::t("ui.multiFarm.result.coverage")
                     .arg(cov.complete ? yes : no)
                     .arg(static_cast<qlonglong>(cov.effectiveBlocks))
                     .arg(static_cast<qlonglong>(cov.rawBlocks))
                     .arg(static_cast<qlonglong>(cov.uncoveredBlocks))
                     .arg(static_cast<qlonglong>(cov.suppressedBlocks)));
        m.insert(QStringLiteral("coverageToolsText"),
                 slime::ui::t("ui.multiFarm.result.coverageTools")
                     .arg(cov.toolCount)
                     .arg(cov.diskRadius, 0, 'f', 3)
                     .arg(cov.exact ? yes : no));
        m.insert(QStringLiteral("coverageComplete"), cov.complete);
        m.insert(QStringLiteral("coverageExact"), cov.exact);
        m.insert(QStringLiteral("coverageIncomplete"),
                 !cov.complete ? slime::ui::t("ui.multiFarm.result.coverageIncomplete")
                               : QString());
        m.insert(QStringLiteral("platformY"), cov.platformY);
        m.insert(QStringLiteral("toolY"), cov.toolY);
        m.insert(QStringLiteral("diskRadius"), cov.diskRadius);
        m.insert(QStringLiteral("portalsHeaderText"),
                 slime::ui::t("ui.multiFarm.result.portalsHeader"));
        m.insert(QStringLiteral("toolsHeaderText"),
                 slime::ui::t("ui.multiFarm.result.toolsHeader").arg(tools.size()));
        out << m;
    }
    return out;
}

QVariantMap QmlUiBridge::multiResultMeta() const
{
    QVariantMap meta;
    if (!m_window) {
        meta.insert(QStringLiteral("state"), QStringLiteral("idle"));
        return meta;
    }
    const QString state = m_window->m_multiResultState;
    meta.insert(QStringLiteral("state"), state);
    meta.insert(QStringLiteral("planCount"), static_cast<int>(m_window->m_multiPlans.size()));
    meta.insert(QStringLiteral("elapsedMs"), m_window->m_multiResultElapsedMs);
    meta.insert(QStringLiteral("elapsedText"),
                QString::number(static_cast<double>(m_window->m_multiResultElapsedMs) / 1000.0,
                                'f', 1));
    meta.insert(QStringLiteral("centerChunkX"),
                m_window->m_multiResultCenterX / 16);
    meta.insert(QStringLiteral("centerChunkZ"),
                m_window->m_multiResultCenterZ / 16);
    meta.insert(QStringLiteral("centerBlockX"), m_window->m_multiResultCenterX);
    meta.insert(QStringLiteral("centerBlockZ"), m_window->m_multiResultCenterZ);
    meta.insert(QStringLiteral("searchHalfChunks"), m_window->m_multiResultSearchHalf / 16);
    meta.insert(QStringLiteral("searchHalfBlocks"), m_window->m_multiResultSearchHalf);
    meta.insert(QStringLiteral("scatterHalfNether"),
                m_window->m_multiResultScatterHalf / 8);
    meta.insert(QStringLiteral("scatterHalfBlocks"), m_window->m_multiResultScatterHalf);
    meta.insert(QStringLiteral("portalCount"), m_window->m_multiResultPortalCount);
    meta.insert(QStringLiteral("searchMode"), m_window->m_multiResultSearchMode);
    meta.insert(QStringLiteral("seedText"), m_multiStartSeed);
    meta.insert(QStringLiteral("versionText"), m_multiStartVersion);
    meta.insert(QStringLiteral("worldGenText"), m_multiStartWorldGen);
    meta.insert(QStringLiteral("modeText"),
                m_window->m_multiResultSearchMode == 1
                    ? slime::ui::t("ui.multiFarm.mode.fast")
                    : slime::ui::t("ui.multiFarm.mode.exhaustive"));
    if (state == QLatin1String("idle")) return meta;
    // 结果对应的是搜索开始时的快照；之后若用户修改了表单，明确标记「当前展示仍是旧结果」，
    // 而不是让新参数与旧卡片看起来像同一组条件。
    bool stale = false;
    if (m_window->m_w) {
        auto* w = m_window->m_w;
        auto spinValue = [](QSpinBox* box, int fallback) { return box ? box->value() : fallback; };
        stale = platform() != 0 || seed().trimmed() != m_multiStartSeed ||
                javaVersion() != m_multiStartVersion ||
                spinValue(w->multiCenterX, 0) * 16 != m_window->m_multiResultCenterX ||
                spinValue(w->multiCenterZ, 0) * 16 != m_window->m_multiResultCenterZ ||
                spinValue(w->multiSearchHalf, 0) * 16 != m_window->m_multiResultSearchHalf ||
                spinValue(w->multiScatterHalf, 0) * 8 != m_window->m_multiResultScatterHalf ||
                spinValue(w->multiPortalCount, 0) != m_window->m_multiResultPortalCount ||
                (w->multiMode ? w->multiMode->currentData().toInt() : 0) !=
                    m_window->m_multiResultSearchMode ||
                (w->multiTimeHours ? w->multiTimeHours->value() : 0.5) != m_multiStartBudgetHours ||
                (w->multiInfiniteTime && w->multiInfiniteTime->isChecked()) != m_multiStartInfinite ||
                static_cast<int>(m_window->m_worldGen.type) != m_window->m_multiResultWorldGenType ||
                m_window->m_worldGen.singleBiomeId != m_window->m_multiResultSingleBiomeId;
    }
    meta.insert(QStringLiteral("stale"), stale);
    const int bestY = m_window->m_multiPlans.empty()
                          ? 0 : m_window->m_multiPlans.front().coverage.platformY;
    const int toolY = m_window->m_multiPlans.empty()
                          ? 0 : m_window->m_multiPlans.front().coverage.toolY;
    QStringList cond;
    cond << slime::ui::t("ui.multiFarm.result.searchCenter")
                .arg(m_window->m_multiResultCenterX)
                .arg(m_window->m_multiResultCenterZ)
                .arg(m_window->m_multiResultSearchHalf);
    cond << slime::ui::t("ui.multiFarm.result.scatterRange")
                .arg(m_window->m_multiResultScatterHalf / 8)
                .arg(m_window->m_multiResultScatterHalf);
    cond << slime::ui::t("ui.multiFarm.result.portalCount")
                .arg(m_window->m_multiResultPortalCount);
    cond << meta.value(QStringLiteral("modeText")).toString();
    meta.insert(QStringLiteral("conditionsText"), cond.join(QStringLiteral(" · ")));
    if (!m_window->m_multiPlans.empty()) {
        meta.insert(QStringLiteral("bestScore"), m_window->m_multiPlans.front().score);
        meta.insert(QStringLiteral("bestScoreText"),
                    QString::number(m_window->m_multiPlans.front().score, 'f', 6));
        meta.insert(QStringLiteral("spawnYText"),
                    slime::ui::t("ui.multiFarm.result.spawnY").arg(bestY));
        meta.insert(QStringLiteral("toolYText"),
                    slime::ui::t("ui.multiFarm.result.toolY").arg(toolY));
    }
    return meta;
}

QString QmlUiBridge::lastError() const
{
    return m_lastError;
}

QVariantMap QmlUiBridge::settings() const
{
    QVariantMap out;
    if (!m_window) return out;
    const AppSettings& s = m_window->m_settings;
    out.insert(QStringLiteral("wheelAdjust"), s.wheelAdjust);
    out.insert(QStringLiteral("rememberWindow"), s.rememberWindow);
    out.insert(QStringLiteral("autoRestart"), s.autoRestart);
    out.insert(QStringLiteral("theme"), s.theme);
    out.insert(QStringLiteral("language"), s.language);
    out.insert(QStringLiteral("fullscreenMode"), s.fullscreenMode);
    out.insert(QStringLiteral("soundOnComplete"), s.soundOnComplete);
    out.insert(QStringLiteral("soundVolume"), s.soundVolume);
    out.insert(QStringLiteral("defaultThreads"), s.defaultThreads);
    out.insert(QStringLiteral("defaultTargetCount"), s.defaultTargetCount);
    out.insert(QStringLiteral("defaultPreset"), s.defaultPreset);
    out.insert(QStringLiteral("defaultGpu"), s.defaultGpu);
    out.insert(QStringLiteral("defaultStopAtTarget"), s.defaultStopAtTarget);
    out.insert(QStringLiteral("showGpuReminder"), s.showGpuReminder);
    out.insert(QStringLiteral("largeRangeWarnChunks"), s.largeRangeWarnChunks);
    out.insert(QStringLiteral("autoLoadCache"), s.autoLoadCache);
    out.insert(QStringLiteral("cacheDir"), s.cacheDir);
    out.insert(QStringLiteral("cacheMaxMB"), s.cacheMaxMB);
    out.insert(QStringLiteral("prescanCacheMaxMB"), s.prescanCacheMaxMB);
    out.insert(QStringLiteral("logAtStartup"), s.logAtStartup);
    out.insert(QStringLiteral("logLevel"), s.logLevel);
    out.insert(QStringLiteral("logSubDir"), s.logSubDir);
    out.insert(QStringLiteral("logKeepDays"), s.logKeepDays);
    out.insert(QStringLiteral("logAutoScroll"), s.logAutoScroll);
    out.insert(QStringLiteral("logMaxLines"), s.logMaxLines);
    out.insert(QStringLiteral("cpuLimitPercent"), s.cpuLimitPercent);
    out.insert(QStringLiteral("gpuLimitPercent"), s.gpuLimitPercent);
    out.insert(QStringLiteral("gpuPatternStream"), s.gpuPatternStream);
    out.insert(QStringLiteral("memLimitMB"), s.memLimitMB);
    out.insert(QStringLiteral("allowHomogeneousResults"), s.allowHomogeneousResults);
    out.insert(QStringLiteral("updateReminderDays"), s.updateReminderDays);
    out.insert(QStringLiteral("crashDump"), s.crashDump);
    out.insert(QStringLiteral("debugMode"), s.debugMode);
    out.insert(QStringLiteral("timingFitEnabled"), s.timingFitEnabled);
    out.insert(QStringLiteral("bedrockSimulationDistance"), s.bedrockSimulationDistance);
    out.insert(QStringLiteral("ringCoarseStep"), s.ringCoarseStep);
    out.insert(QStringLiteral("ringStatBands"), s.ringStatBands);
    out.insert(QStringLiteral("rateUnit"), s.rateUnit);
    return out;
}

void QmlUiBridge::setSetting(const QString& key, const QVariant& value)
{
    if (!m_window) return;
    const QString oldLanguage = m_window->m_settings.language;
    AppSettings s = m_window->m_settings;
    const auto b = [&value]() { return value.toBool(); };
    const auto i = [&value]() { return value.toInt(); };
    const auto str = [&value]() { return value.toString(); };
    if (key == QLatin1String("wheelAdjust")) s.wheelAdjust = b();
    else if (key == QLatin1String("rememberWindow")) s.rememberWindow = b();
    else if (key == QLatin1String("autoRestart")) s.autoRestart = b();
    else if (key == QLatin1String("theme")) s.theme = str();
    else if (key == QLatin1String("language")) s.language = str();
    else if (key == QLatin1String("fullscreenMode")) s.fullscreenMode = str();
    else if (key == QLatin1String("soundOnComplete")) s.soundOnComplete = b();
    else if (key == QLatin1String("soundVolume")) s.soundVolume = i();
    else if (key == QLatin1String("defaultThreads")) s.defaultThreads = i();
    else if (key == QLatin1String("defaultTargetCount")) s.defaultTargetCount = i();
    else if (key == QLatin1String("defaultPreset")) s.defaultPreset = str();
    else if (key == QLatin1String("defaultGpu")) s.defaultGpu = b();
    else if (key == QLatin1String("defaultStopAtTarget")) s.defaultStopAtTarget = b();
    else if (key == QLatin1String("showGpuReminder")) s.showGpuReminder = b();
    else if (key == QLatin1String("largeRangeWarnChunks")) s.largeRangeWarnChunks = i();
    else if (key == QLatin1String("autoLoadCache")) s.autoLoadCache = b();
    else if (key == QLatin1String("cacheDir")) s.cacheDir = str();
    else if (key == QLatin1String("cacheMaxMB")) s.cacheMaxMB = i();
    else if (key == QLatin1String("prescanCacheMaxMB")) s.prescanCacheMaxMB = i();
    else if (key == QLatin1String("logAtStartup")) s.logAtStartup = b();
    else if (key == QLatin1String("logLevel")) s.logLevel = i();
    else if (key == QLatin1String("logSubDir")) s.logSubDir = str();
    else if (key == QLatin1String("logKeepDays")) s.logKeepDays = i();
    else if (key == QLatin1String("logAutoScroll")) s.logAutoScroll = b();
    else if (key == QLatin1String("logMaxLines")) s.logMaxLines = i();
    else if (key == QLatin1String("cpuLimitPercent")) s.cpuLimitPercent = i();
    else if (key == QLatin1String("gpuLimitPercent")) s.gpuLimitPercent = i();
    else if (key == QLatin1String("gpuPatternStream")) s.gpuPatternStream = b();
    else if (key == QLatin1String("memLimitMB")) s.memLimitMB = i();
    else if (key == QLatin1String("allowHomogeneousResults")) s.allowHomogeneousResults = b();
    else if (key == QLatin1String("updateReminderDays")) s.updateReminderDays = i();
    else if (key == QLatin1String("crashDump")) s.crashDump = b();
    else if (key == QLatin1String("debugMode")) s.debugMode = b();
    else if (key == QLatin1String("timingFitEnabled")) s.timingFitEnabled = b();
    else if (key == QLatin1String("bedrockSimulationDistance")) s.bedrockSimulationDistance = i();
    else if (key == QLatin1String("ringCoarseStep")) s.ringCoarseStep = i();
    else if (key == QLatin1String("ringStatBands")) s.ringStatBands = i();
    else if (key == QLatin1String("rateUnit")) s.rateUnit = i();
    else return;
    m_window->applyAppSettings(s);
    if (m_window->m_settings.language != oldLanguage) {
        ++m_languageRevision;
        emit languageChanged();
        emit worldGenChanged();
    }
    emit settingsChanged();
}

void QmlUiBridge::resetSettings()
{
    if (!m_window) return;
    const QString oldLanguage = m_window->m_settings.language;
    // 复用 Widgets 侧完整复位：应用出厂默认值、关闭 GPU、写盘、换肤、刷新图标。
    m_window->resetAllSettings();
    m_window->updateGpuSecondaryEnabled();
    m_window->updateGpuStatusUi();
    if (m_window->m_settings.language != oldLanguage) {
        ++m_languageRevision;
        emit languageChanged();
        emit worldGenChanged();
    }
    emit settingsChanged();
}

void QmlUiBridge::restartApplication()
{
    if (m_window) m_window->restartApplication();
}

void QmlUiBridge::start()
{
    if (!m_window || !m_window->m_w) return;
    if (seed().trimmed().isEmpty()) {
        setError(tr(QStringLiteral("请先填写世界种子")));
        return;
    }
    if (searchMode() == 0 && (!m_window->m_patternSet || m_window->m_pattern.activeCount() <= 0)) {
        setError(tr(QStringLiteral("图案至少要有一个绿色或白色格子")));
        return;
    }
    // v3.18.x：精确档不再按 400 万格拒绝；规划器会用有界候选池/逐带处理，
    // 超大范围允许启动并可通过取消停止。精确语义仍是逐区块、不抽样。
    m_lastError.clear();
    emit lastErrorChanged();
    // Make sure the hidden controller's X/Z range matches the QML radius before
    // every run.  A stale range silently produced tiny, near-instant searches.
    m_window->setSearchRadius(radius());
    if (m_searchWasCancelled) {
        m_searchWasCancelled = false;
        emit searchWasCancelledChanged();
    }
    if (searchMode() == 2) {
        // 结果卡顶部展示/「参数已修改」判断使用；搜索开始后字段被锁定，不会漂移。
        m_multiStartSeed = seed().trimmed();
        m_multiStartVersion = javaVersion();
        m_multiStartWorldGen = worldGenSummary();
        m_multiStartCenterX = multiCenterX();
        m_multiStartCenterZ = multiCenterZ();
        m_multiStartSearchHalf = multiSearchHalf();
        m_multiStartScatterHalf = multiScatterHalf();
        m_multiStartPortalCount = multiPortalCount();
        m_multiStartMode = multiMode();
        m_multiStartBudgetHours = multiTimeHours();
        m_multiStartInfinite = multiInfiniteTime();
    }
    m_window->startSearch();
    // 环形/多人搜索不一定设置旧引擎的 m_running；以统一的 running() 为基线，
    // 否则启动时 emit 的 runningChanged 只让 QML 看到 true，结束轮询又因基线= false
    // 而不再发 runningChanged，硬件面板/操作栏会永久停在「搜索中」。
    m_running = running();
    {
        const bool gpuPattern = (searchMode() == 0) && m_window->m_lastSearchGpuInjected;
        if (gpuPattern != m_patternGpuActive) {
            m_patternGpuActive = gpuPattern;
            emit patternGpuActiveChanged();
        }
    }
    emit runningChanged();
    // 与 poll() 共用 m_last 缓存：start() 先于下一次 poll 把 canStart 变为 false；
    // 若这里只 emit 不写缓存，结束时 poll 会因「缓存仍为 true」而漏发 true，
    // 操作栏就会一直显示「缺少必要信息」。
    emitIfChangedBool("canStart", canStart(), "canStartChanged");
}

bool QmlUiBridge::shutdown()
{
    if (m_shutdownRequested) return m_shutdownOk;
    m_shutdownRequested = true;
    if (m_window) {
        m_window->cancelSearch();
        m_shutdownOk = m_window->shutdownForExit(5000);
    }
    m_running = false;
    emit runningChanged();
    return m_shutdownOk;
}

void QmlUiBridge::cancel()
{
    if (searchRunning() && !m_searchWasCancelled) {
        m_searchWasCancelled = true;
        emit searchWasCancelledChanged();
    }
    if (m_window) m_window->cancelSearch();
    // 取消请求可能落在引擎阶段切换的瞬间；短间隔重发两次，避免“点了没反应”。
    QTimer::singleShot(250, this, [this]() {
        if (m_window && searchRunning()) m_window->cancelSearch();
    });
    QTimer::singleShot(900, this, [this]() {
        if (m_window && searchRunning()) m_window->cancelSearch();
    });
    emit runningChanged();
}

void QmlUiBridge::setPatternCell(int row, int col, int state)
{
    if (!m_window) return;
    Pattern pat = m_window->m_pattern.empty() ? Pattern(patternRows(), patternCols()) : m_window->m_pattern;
    if (row < 0 || row >= pat.rows() || col < 0 || col >= pat.cols()) return;
    pat.set(row, col, static_cast<CellState>(std::clamp(state, 0, 2)));
    if (m_window->m_w && m_window->m_w->inlinePattern)
        m_window->m_w->inlinePattern->setPattern(pat);
    else {
        m_window->m_pattern = pat;
        m_window->m_patternSet = pat.activeCount() > 0;
    }
    emit patternChanged();
    emit canStartChanged();
}

void QmlUiBridge::setPatternSize(int rows, int cols)
{
    if (!m_window) return;
    rows = std::clamp(rows, 1, 32);
    cols = std::clamp(cols, 1, 32);
    Pattern pat(rows, cols);
    if (m_window->m_w && m_window->m_w->inlinePattern)
        m_window->m_w->inlinePattern->setPattern(pat);
    else {
        m_window->m_pattern = pat;
        m_window->m_patternSet = false;
    }
    emit patternChanged();
    emit canStartChanged();
}

void QmlUiBridge::clearPattern()
{
    if (!m_window) return;
    Pattern pat(patternRows(), patternCols());
    if (m_window->m_w && m_window->m_w->inlinePattern)
        m_window->m_w->inlinePattern->setPattern(pat);
    else {
        m_window->m_pattern = pat;
        m_window->m_patternSet = false;
    }
    emit patternChanged();
    emit canStartChanged();
}

void QmlUiBridge::applyPreset(int preset)
{
    if (!m_window || !m_window->m_w) return;
    const bool bedrock = m_window->m_w->bedrockRadio && m_window->m_w->bedrockRadio->isChecked();
    // 基岩版“世界”档：第四档直接落到基岩边界 131072。
    // 其余三档走隐藏按钮的 applyPreset 适配（附近 1024 / 局部 8192 / 全局 32768）。
    if (bedrock && preset == 3) {
        m_window->m_wholeMapConfirmed = false;
        m_window->applyPreset(131072);
        emit radiusChanged();
        return;
    }
    QPushButton* button = nullptr;
    switch (preset) {
    case 0: button = m_window->m_w->presetNear; break;
    case 1: button = m_window->m_w->presetLocal; break;
    case 2: button = m_window->m_w->presetGlobal; break;
    case 3: button = m_window->m_w->presetWorld; break;
    case 4: button = m_window->m_w->presetBedrock; break;
    default: return;
    }
    if (button) button->click();
    emit radiusChanged();
}

QString QmlUiBridge::resultCommand(int index) const
{
    if (!m_window || !m_window->m_hasLastOutcome) return QString();
    if (index < 0 || index >= static_cast<int>(m_window->m_lastOutcome.results.size())) return QString();
    // Use the AFK point coordinates actually shown in the result row (for ring
    // searches these can differ from the square-window centre). Fall back to
    // the legacy window-centre command only if the row has not been built.
    if (index < m_results.size()) {
        const QVariantMap row = m_results.at(index).toMap();
        const qlonglong x = row.value(QStringLiteral("x")).toLongLong();
        const qlonglong z = row.value(QStringLiteral("z")).toLongLong();
        const qlonglong y = row.value(QStringLiteral("hasY")).toBool()
            ? row.value(QStringLiteral("y")).toLongLong() : 64;
        // Ring/AFK results are block coordinates whose reference point is the
        // BLOCK CENTRE for X/Z (the 24 check uses the actual player feet).
        if (row.value(QStringLiteral("ring")).toBool()) {
            return QStringLiteral("/tp @s %1 %2 %3")
                .arg(QString::number(static_cast<double>(x) + 0.5, 'f', 1))
                .arg(y)
                .arg(QString::number(static_cast<double>(z) + 0.5, 'f', 1));
        }
        return QStringLiteral("/tp @s %1 %2 %3").arg(x).arg(y).arg(z);
    }
    return m_window->cacheCommandFor(m_window->m_lastOutcome.results[static_cast<size_t>(index)]);
}

void QmlUiBridge::focusResult(int index)
{
    if (m_window) m_window->activateResultRow(index);
}

void QmlUiBridge::copyResultCommand(int index)
{
    const QString cmd = resultCommand(index);
    if (!cmd.isEmpty()) QApplication::clipboard()->setText(cmd);
}

void QmlUiBridge::copyText(const QString& text)
{
    if (!text.isEmpty()) QApplication::clipboard()->setText(text);
}

void QmlUiBridge::focusMultiPlan(int index)
{
    if (m_window) m_window->focusMultiPlan(index);
}

qlonglong QmlUiBridge::projectionSeedForIndex(int index) const
{
    if (!m_window) return 0;
    if (index >= 0 && index < m_results.size()) {
        const QVariantMap row = m_results.at(index).toMap();
        if (row.contains(QStringLiteral("seed")))
            return row.value(QStringLiteral("seed")).toLongLong();
    }
    return static_cast<qlonglong>(m_window->m_lastInfo.options.worldSeed);
}

QVariantMap QmlUiBridge::projectionInfo(int index, const QString& architecture,
                                         const QString& portalAxis, const QString& fillBlock) const
{
    QVariantMap out;
    out.insert(QStringLiteral("supported"), false);
    out.insert(QStringLiteral("reasonCode"), QStringLiteral("no_result"));
    if (!m_window || !m_window->m_hasLastOutcome) return out;
    const auto& results = m_window->m_lastOutcome.results;
    if (index < 0 || index >= static_cast<int>(results.size())) {
        out.insert(QStringLiteral("reasonCode"), QStringLiteral("invalid_index"));
        return out;
    }
    int afkX = 0, afkZ = 0;
    if (!m_window->m_lastAfk.empty() && index < static_cast<int>(m_window->m_lastAfk.size())) {
        afkX = m_window->m_lastAfk[static_cast<size_t>(index)].x;
        afkZ = m_window->m_lastAfk[static_cast<size_t>(index)].z;
    } else {
        const MatchResult& r = results[static_cast<size_t>(index)];
        afkX = (r.minX + r.maxX + 1) * 8;
        afkZ = (r.minZ + r.maxZ + 1) * 8;
    }
    // The export must strictly follow the currently selected Java version and
    // the seed of the displayed search result.  Never read worldSeed from a
    // zero-initialised RunInfo (ring searches used to leave options empty) and
    // never keep a stale version snapshot after the user changes the combo.
    const QString versionLabel = javaVersion();
    const qlonglong searchSeed = projectionSeedForIndex(index);
    bool hasY = false;
    qlonglong rowY = 0;
    bool javaRow = (platform() == 0 && m_window->m_lastInfo.version == slime::Version::Java);
    if (index < m_results.size()) {
        const QVariantMap row = m_results.at(index).toMap();
        hasY = row.value(QStringLiteral("hasY")).toBool();
        rowY = row.value(QStringLiteral("y")).toLongLong();
        javaRow = row.value(QStringLiteral("platform")).toInt() == 0 &&
                  m_window->m_lastInfo.version == slime::Version::Java;
    }
    out.insert(QStringLiteral("seed"), searchSeed);
    out.insert(QStringLiteral("version"), versionLabel);
    out.insert(QStringLiteral("afkX"), afkX);
    out.insert(QStringLiteral("afkZ"), afkZ);
    out.insert(QStringLiteral("hasY"), hasY);
    int afkY = 64;
    if (hasY) {
        afkY = static_cast<int>(rowY);
    } else {
        slime::FarmProjectionProfile afkProfile;
        if (slime::farmProjectionProfileForJavaVersion(versionLabel.toStdString(), &afkProfile))
            afkY = afkProfile.baseY + 6;
    }
    out.insert(QStringLiteral("afkY"), afkY);
    QString archId = architecture.isEmpty() ? QStringLiteral("regular_stacked") : architecture;
    const QString axisId = (portalAxis == QLatin1String("x")) ? QStringLiteral("x") : QStringLiteral("z");
    out.insert(QStringLiteral("architecture"), archId);
    out.insert(QStringLiteral("portalAxis"), axisId);
    if (!javaRow) {
        out.insert(QStringLiteral("reasonCode"), QStringLiteral("bedrock"));
        return out;
    }
    slime::FarmProjectionPreview pv;
    std::string err;
    const bool ok = slime::previewSlimeFarmProjection(
        static_cast<int64_t>(searchSeed), afkX, afkZ, afkY,
        versionLabel.toStdString(), archId.toStdString(), axisId.toStdString(), &pv, &err);
    if (!ok) {
        out.insert(QStringLiteral("reasonCode"), QString::fromStdString(
            pv.reasonCode.empty() ? std::string("no_slime_chunks") : pv.reasonCode));
        return out;
    }
    out.insert(QStringLiteral("supported"), true);
    out.insert(QStringLiteral("reasonCode"), QString());
    out.insert(QStringLiteral("selectedChunks"), pv.slimeChunks);
    out.insert(QStringLiteral("slimeChunks"), pv.slimeChunks);
    out.insert(QStringLiteral("builtChunks"), pv.builtChunks);
    out.insert(QStringLiteral("portalCount"), pv.portalCount);
    out.insert(QStringLiteral("usableSpawnBlocks"), pv.usableSpawnBlocks);
    out.insert(QStringLiteral("usableSpawnPercent"), pv.usableSpawnPercent);
    out.insert(QStringLiteral("doorCount"), pv.doorCount);
    out.insert(QStringLiteral("portalGroups"), pv.portalGroups);
    out.insert(QStringLiteral("fallbackCount"), pv.fallbackCount);
    out.insert(QStringLiteral("fallbackBlocks"), pv.fallbackBlocks);
    out.insert(QStringLiteral("piglinTrapSupported"), pv.piglinTrapSupported);
    out.insert(QStringLiteral("piglinTraps"), pv.piglinTraps);
    out.insert(QStringLiteral("piglinTrapRoses"), pv.piglinTrapRoses);
    out.insert(QStringLiteral("piglinTrapEggs"), pv.piglinTrapEggs);
    out.insert(QStringLiteral("piglinTrapNetherrack"), pv.piglinTraps);
    out.insert(QStringLiteral("piglinTrapCovered"), pv.piglinTrapCoveredCells);
    out.insert(QStringLiteral("piglinTrapTarget"), pv.piglinTrapTargetCells);
    out.insert(QStringLiteral("width"), pv.width);
    out.insert(QStringLiteral("depth"), pv.depth);
    out.insert(QStringLiteral("height"), pv.height);
    out.insert(QStringLiteral("placementX"), pv.placement.x);
    out.insert(QStringLiteral("placementY"), pv.placement.y);
    out.insert(QStringLiteral("placementZ"), pv.placement.z);
    out.insert(QStringLiteral("dataVersion"), pv.profile.dataVersion);
    out.insert(QStringLiteral("formatVersion"), pv.profile.formatVersion);
    out.insert(QStringLiteral("formatSubVersion"), pv.profile.formatSubVersion);
    out.insert(QStringLiteral("portalAxisResult"), QString::fromStdString(pv.portalAxis));
    {
        const slime::WorldGenOptions wg =
            slime::isWorldGenSupportedForVersion(m_window->m_mapJavaVersionId,
                                                  m_window->m_worldGen.type)
                ? m_window->m_worldGen : slime::WorldGenOptions{};
        out.insert(QStringLiteral("worldGen"), QString::fromUtf8(slime::worldGenTypeId(wg.type)));
        out.insert(QStringLiteral("worldGenLabel"), worldGenSummary());
        if (wg.type == slime::WorldGenType::SingleBiome) {
            out.insert(QStringLiteral("singleBiomeName"),
                       QString::fromUtf8(slime::BiomeMap::nameFor(wg.singleBiomeId)));
        }
    }
    QString fillName = fillBlock.trimmed();
    if (fillName.isEmpty()) fillName = QStringLiteral("minecraft:white_stained_glass");
    out.insert(QStringLiteral("fileName"), QString::fromStdString(slime::slimeFarmProjectionFileName(
        versionLabel.toStdString(), static_cast<int64_t>(searchSeed),
        archId.toStdString(), axisId.toStdString(),
        pv.placement.x, pv.placement.y, pv.placement.z,
        fillName.toStdString(), slime::currentProjectionTimestamp())));
    return out;
}

QString QmlUiBridge::projectionDefaultPath(int index, const QString& architecture,
                                          const QString& portalAxis, const QString& fillBlock) const
{
    if (!m_window || !m_window->m_hasLastOutcome) return {};
    const auto& results = m_window->m_lastOutcome.results;
    if (index < 0 || index >= static_cast<int>(results.size())) return {};
    int afkX = 0, afkZ = 0;
    if (!m_window->m_lastAfk.empty() && index < static_cast<int>(m_window->m_lastAfk.size())) {
        afkX = m_window->m_lastAfk[static_cast<size_t>(index)].x;
        afkZ = m_window->m_lastAfk[static_cast<size_t>(index)].z;
    } else {
        const MatchResult& r = results[static_cast<size_t>(index)];
        afkX = (r.minX + r.maxX + 1) * 8;
        afkZ = (r.minZ + r.maxZ + 1) * 8;
    }
    const QString versionLabel = javaVersion();
    const qlonglong searchSeed = projectionSeedForIndex(index);
    if (platform() != 0 || m_window->m_lastInfo.version != slime::Version::Java ||
        !slime::isFarmProjectionSupportedJavaVersion(versionLabel.toStdString()))
        return {};
    slime::FarmProjectionPlacement placement;
    std::string placementErr;
    if (!slime::computeSlimeFarmProjectionPlacement(
            static_cast<int64_t>(searchSeed), afkX, afkZ,
            versionLabel.toStdString(), &placement, &placementErr))
        return {};
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) +
                        QStringLiteral("/SlimeFinderProjections");
    QDir().mkpath(dir);
    QString fillName = fillBlock.trimmed();
    if (fillName.isEmpty()) fillName = QStringLiteral("minecraft:white_stained_glass");
    const QString archId = architecture.isEmpty() ? QStringLiteral("regular_stacked") : architecture;
    const QString axisId = (portalAxis == QLatin1String("x")) ? QStringLiteral("x") : QStringLiteral("z");
    return dir + QLatin1Char('/') +
           QString::fromStdString(slime::slimeFarmProjectionFileName(
               versionLabel.toStdString(), static_cast<int64_t>(searchSeed),
               archId.toStdString(), axisId.toStdString(),
               placement.x, placement.y, placement.z,
               fillName.toStdString(), slime::currentProjectionTimestamp()));
}

bool QmlUiBridge::exportFarmProjection(int index, const QString& architecture,
                                       const QString& portalAxis, const QString& fillBlock,
                                       const QString& outPathIn)
{
    if (!m_window || !m_window->m_hasLastOutcome || !m_window->m_w) {
        setError(QStringLiteral("当前没有可导出的搜索结果"));
        return false;
    }
    const QString archId = architecture.isEmpty() ? QStringLiteral("regular_stacked") : architecture;
    const QString axisId = (portalAxis == QLatin1String("x")) ? QStringLiteral("x") : QStringLiteral("z");
    const auto& results = m_window->m_lastOutcome.results;
    if (index < 0 || index >= static_cast<int>(results.size())) {
        setError(QStringLiteral("结果序号无效"));
        return false;
    }
    const QString versionLabel = javaVersion();
    const qlonglong searchSeed = projectionSeedForIndex(index);
    bool javaRow = (platform() == 0 && m_window->m_lastInfo.version == slime::Version::Java);
    if (index < m_results.size()) {
        const QVariantMap row = m_results.at(index).toMap();
        javaRow = row.value(QStringLiteral("platform")).toInt() == 0 &&
                  m_window->m_lastInfo.version == slime::Version::Java;
    }
    if (!javaRow) {
        setError(QStringLiteral("Litematica 投影只支持 Java 版"));
        return false;
    }
    if (!slime::isFarmProjectionSupportedJavaVersion(versionLabel.toStdString())) {
        setError(QStringLiteral("该 Java 版本暂不支持 Litematica 投影导出（当前支持 Java 1.12.2–26.4）"));
        return false;
    }
    int afkX = 0, afkZ = 0, afkY = 0;
    bool hasY = false;
    qlonglong rowY = 0;
    if (index < m_results.size()) {
        const QVariantMap row = m_results.at(index).toMap();
        hasY = row.value(QStringLiteral("hasY")).toBool();
        rowY = row.value(QStringLiteral("y")).toLongLong();
    }
    if (!m_window->m_lastAfk.empty() && index < static_cast<int>(m_window->m_lastAfk.size())) {
        afkX = m_window->m_lastAfk[static_cast<size_t>(index)].x;
        afkZ = m_window->m_lastAfk[static_cast<size_t>(index)].z;
    } else {
        const MatchResult& r = results[static_cast<size_t>(index)];
        afkX = (r.minX + r.maxX + 1) * 8;
        afkZ = (r.minZ + r.maxZ + 1) * 8;
    }
    if (hasY) {
        afkY = static_cast<int>(rowY);
    } else {
        slime::FarmProjectionProfile afkProfile;
        if (slime::farmProjectionProfileForJavaVersion(versionLabel.toStdString(), &afkProfile))
            afkY = afkProfile.baseY + 6;
    }
    QString outPath = outPathIn.trimmed();
    if (outPath.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
        const QUrl u(outPath);
        outPath = u.toLocalFile();
    }
    if (outPath.isEmpty()) outPath = projectionDefaultPath(index, archId, axisId, fillBlock);
    if (outPath.isEmpty()) {
        setError(QStringLiteral("无法生成投影文件名"));
        return false;
    }
    if (!outPath.endsWith(QLatin1String(".litematic"), Qt::CaseInsensitive))
        outPath += QLatin1String(".litematic");
    QDir().mkpath(QFileInfo(outPath).absolutePath());
    QString fill = fillBlock.trimmed();
    if (fill.isEmpty()) fill = QStringLiteral("minecraft:white_stained_glass");
    if (fill.compare(QLatin1String("air"), Qt::CaseInsensitive) == 0 ||
        fill.compare(QLatin1String("minecraft:air"), Qt::CaseInsensitive) == 0) {
        setError(QStringLiteral("已取消空气填充选项；请选择实心方块作为底层与游走平台材料"));
        return false;
    } else {
        if (!fill.contains(QLatin1Char(':'))) fill = QStringLiteral("minecraft:") + fill;
        for (const QChar c : fill) {
            if (!(c.isLetterOrNumber() || c == QLatin1Char(':') || c == QLatin1Char('_') ||
                  c == QLatin1Char('.') || c == QLatin1Char('-') || c == QLatin1Char('/'))) {
                setError(QStringLiteral("主要材料方块 ID 含有无效字符"));
                return false;
            }
        }
    }
    slime::FarmProjectionStats st;
    std::string err;
    slime::WorldGenOptions projectionWorldGen =
        slime::isWorldGenSupportedForVersion(m_window->m_mapJavaVersionId, m_window->m_worldGen.type)
            ? m_window->m_worldGen : slime::WorldGenOptions{};
    const bool ok = slime::exportSlimeFarmProjection(
        static_cast<int64_t>(searchSeed), afkX, afkZ, afkY,
        versionLabel.toStdString(), archId.toStdString(), axisId.toStdString(),
        fill.toStdString(), outPath.toStdString(), &st, &err, projectionWorldGen);
    if (!ok) {
        setError(QString::fromStdString(err.empty() ? "投影导出失败" : err));
        return false;
    }
    setError(QStringLiteral("投影已导出：") + QDir::toNativeSeparators(outPath));
    return true;
}

void QmlUiBridge::copyAllCommands()
{
    if (!m_window || !m_window->m_hasLastOutcome) return;
    QStringList cmds;
    const size_t shown = std::min<size_t>(m_window->m_lastOutcome.results.size(), 500);
    for (size_t i = 0; i < shown; ++i) {
        const QString cmd = resultCommand(static_cast<int>(i));
        if (!cmd.isEmpty()) cmds << cmd;
    }
    QApplication::clipboard()->setText(cmds.join(QLatin1Char('\n')));
}

void QmlUiBridge::clearResults()
{
    if (m_window) m_window->clearResults();
    m_results.clear();
    emit resultsChanged();
}


void QmlUiBridge::openHelp()
{
    if (m_window && m_window->m_w && m_window->m_w->helpBtn) m_window->m_w->helpBtn->click();
}
void QmlUiBridge::openUpdate()
{
    if (m_window) m_window->openReleasePage();
}
void QmlUiBridge::openGpuStatus()
{
    if (m_window) m_window->showGpuStatus();
}
void QmlUiBridge::openAbout()
{
    if (m_window) m_window->showAboutDialog();
}
void QmlUiBridge::openContact()
{
    if (m_window) m_window->showContact();
}
void QmlUiBridge::openCredits()
{
    if (m_window) m_window->showCredits();
}
void QmlUiBridge::openTelemetryInfo()
{
    if (m_window) m_window->showTelemetryDialog();
}

void QmlUiBridge::attachMapItem(QQuickItem* item)
{
    if (!m_window || !item) return;
    if (auto* view = qobject_cast<MapView*>(item))
        view->setMapWidget(m_window->m_map);
}

void QmlUiBridge::clearError()
{
    if (m_lastError.isEmpty()) return;
    m_lastError.clear();
    emit lastErrorChanged();
}


QVariantList QmlUiBridge::cachePacks() const
{
    QVariantList out;
    if (!m_window || !m_window->m_cacheStore) return out;
    for (const auto& e : m_window->m_cacheStore->packs()) {
        QVariantMap row;
        row.insert(QStringLiteral("file"), QString::fromStdString(e.file));
        row.insert(QStringLiteral("source"), QString::fromStdString(e.source));
        row.insert(QStringLiteral("minX"), e.rect.minX);
        row.insert(QStringLiteral("maxX"), e.rect.maxX);
        row.insert(QStringLiteral("minZ"), e.rect.minZ);
        row.insert(QStringLiteral("maxZ"), e.rect.maxZ);
        row.insert(QStringLiteral("bytes"), static_cast<qulonglong>(e.compressedBytes));
        row.insert(QStringLiteral("rawBytes"), static_cast<qulonglong>(e.rawBytes));
        row.insert(QStringLiteral("createdAt"), static_cast<qlonglong>(e.createdAt));
        out << row;
    }
    return out;
}

QString QmlUiBridge::cacheRoot() const
{
    if (!m_window || !m_window->m_cacheStore) return QString();
    return QString::fromStdWString(m_window->m_cacheStore->root().wstring());
}


QVariantList QmlUiBridge::prescanCaches() const
{
    QVariantList out;
    if (!m_window || !m_window->m_cacheStore) return out;
    const QString root = QString::fromStdWString((m_window->m_cacheStore->root() / "prescan_cache").wstring());
    QDirIterator it(root, {QStringLiteral("*.bin")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QFileInfo info(path);
        QVariantMap row;
        row.insert(QStringLiteral("file"), path);
        row.insert(QStringLiteral("name"), info.fileName());
        row.insert(QStringLiteral("bytes"), static_cast<qlonglong>(info.size()));
        row.insert(QStringLiteral("modified"), static_cast<qlonglong>(info.lastModified().toSecsSinceEpoch()));
        const QString metaPath = path.left(path.size() - 4) + ".meta";
        QFile meta(metaPath);
        if (meta.open(QIODevice::ReadOnly | QIODevice::Text)) {
            const QString text = QString::fromUtf8(meta.readAll());
            for (const QString& line : text.split('\n')) {
                const int eq = line.indexOf('=');
                if (eq < 0) continue;
                const QString k = line.left(eq).trimmed();
                const QString v = line.mid(eq + 1).trimmed();
                if (k == "appVersion") row.insert(QStringLiteral("appVersion"), v);
                else if (k == "gameVersion") row.insert(QStringLiteral("gameVersion"), v);
                else if (k == "key") row.insert(QStringLiteral("key"), v);
            }
        }
        out << row;
    }
    return out;
}

void QmlUiBridge::refreshPrescan()
{
    emit prescanChanged();
}

void QmlUiBridge::deletePrescan(const QString& file)
{
    if (!m_window || !m_window->m_cacheStore || m_window->m_running || m_window->m_buildActive) return;
    QFile::remove(file);
    QString meta = file;
    if (meta.endsWith(QStringLiteral(".bin"))) meta.chop(4);
    meta += QStringLiteral(".meta");
    QFile::remove(meta);
    emit prescanChanged();
}

void QmlUiBridge::clearPrescanCaches()
{
    if (!m_window || !m_window->m_cacheStore || m_window->m_running || m_window->m_buildActive) return;
    QDir root(QString::fromStdWString((m_window->m_cacheStore->root() / "prescan_cache").wstring()));
    if (root.exists()) root.removeRecursively();
    emit prescanChanged();
}

void QmlUiBridge::openPrescanDir()
{
    if (!m_window || !m_window->m_cacheStore) return;
    QDesktopServices::openUrl(QUrl::fromLocalFile(
        QString::fromStdWString((m_window->m_cacheStore->root() / "prescan_cache").wstring())));
}

void QmlUiBridge::refreshCache()
{
    if (!m_window || !m_window->m_cacheStore) return;
    if (!m_window->m_running && !m_window->m_buildActive) {
        m_window->m_cacheStore->load();
    }
    emit cachePacksChanged();
}



QVariantList QmlUiBridge::remoteCachePacks() const
{
    return m_remoteList;
}
QString QmlUiBridge::cacheManifestStatus() const
{
    return m_manifestStatus;
}
bool QmlUiBridge::cacheManifestLoading() const
{
    return m_manifestLoading;
}
QString QmlUiBridge::cacheDownloadStatus() const
{
    return m_downloadStatus;
}
double QmlUiBridge::cacheDownloadProgress() const
{
    return m_downloadProgress;
}
bool QmlUiBridge::cacheDownloadActive() const
{
    return m_downloadActive;
}

void QmlUiBridge::loadCacheManifest()
{
    if (!m_cacheClient || m_manifestLoading) return;
    m_manifestStatus = tr(QStringLiteral("正在获取缓存清单…"));
    m_manifestLoading = true;
    m_remotePacks.clear();
    m_remoteList.clear();
    emit remoteCacheChanged();
    fetchManifestUrl(QUrl(CacheDownloadClient::primaryManifestUrl()), false);
}

void QmlUiBridge::fetchManifestUrl(const QUrl& url, bool isFallback)
{
    if (!m_cacheClient || url.isEmpty()) {
        m_manifestLoading = false;
        m_manifestStatus = tr(QStringLiteral("未配置缓存清单地址"));
        emit remoteCacheChanged();
        return;
    }
    m_cacheClient->fetchManifest(url, [this, isFallback](bool ok, const QString& error,
                                                         const QVector<RemoteCachePack>& packs) {
        if (ok && !packs.isEmpty()) {
            m_remotePacks = packs;
            m_remoteList.clear();
            for (int i = 0; i < packs.size(); ++i) {
                const auto& p = packs[i];
                QVariantMap row;
                row.insert(QStringLiteral("index"), i);
                row.insert(QStringLiteral("file"), p.file);
                row.insert(QStringLiteral("name"), p.name);
                row.insert(QStringLiteral("bytes"), static_cast<qlonglong>(p.bytes));
                row.insert(QStringLiteral("minX"), p.minX);
                row.insert(QStringLiteral("maxX"), p.maxX);
                row.insert(QStringLiteral("minZ"), p.minZ);
                row.insert(QStringLiteral("maxZ"), p.maxZ);
                m_remoteList << row;
            }
            m_manifestLoading = false;
            m_manifestStatus = tr(QStringLiteral("已获取 %1 个缓存包")).arg(packs.size());
            emit remoteCacheChanged();
            return;
        }
        if (!isFallback && !CacheDownloadClient::fallbackManifestUrl().isEmpty()) {
            m_manifestStatus = tr(QStringLiteral("主源失败，正在尝试备用源…"));
            emit remoteCacheChanged();
            fetchManifestUrl(QUrl(CacheDownloadClient::fallbackManifestUrl()), true);
            return;
        }
        m_manifestLoading = false;
        m_manifestStatus = error.isEmpty() ? tr(QStringLiteral("获取缓存清单失败")) : error;
        emit remoteCacheChanged();
    });
}

void QmlUiBridge::cancelCacheDownloads()
{
    if (!m_downloadActive && m_downloadQueue.isEmpty()) return;
    if (m_cacheClient) m_cacheClient->cancelAllDownloads();
    m_downloadQueue.clear();
    m_downloadActive = false;
    m_cacheActive = 0;
    m_downloadStatus = tr(QStringLiteral("已取消下载"));
    emit cacheDownloadChanged();
}

void QmlUiBridge::cancelCacheManifest()
{
    if (!m_cacheClient) return;
    m_cacheClient->cancelManifestFetch();
    m_manifestLoading = false;
    m_manifestStatus = tr(QStringLiteral("已取消获取清单"));
    emit remoteCacheChanged();
}

void QmlUiBridge::downloadCachePacks(const QVariantList& indexes)
{
    if (!m_window || !m_window->m_cacheStore || m_downloadActive || indexes.isEmpty()) return;
    m_downloadQueue.clear();
    for (const QVariant& v : indexes) {
        const int i = v.toInt();
        if (i >= 0 && i < m_remotePacks.size()) m_downloadQueue << m_remotePacks[i];
    }
    if (m_downloadQueue.isEmpty()) return;
    m_cacheTotal = m_downloadQueue.size();
    m_cacheDone = 0;
    m_cacheFailed = 0;
    m_cacheActive = 0;
    m_downloadProgress = 0.0;
    m_downloadActive = true;
    if (m_cacheClient) m_cacheClient->resetDownloadCancellation();
    m_downloadStatus = tr(QStringLiteral("准备下载 %1 个缓存包…")).arg(m_cacheTotal);
    emit cacheDownloadChanged();
    beginNextCacheDownloads();
}

void QmlUiBridge::beginNextCacheDownloads()
{
    if (!m_downloadActive) return;
    if (!m_window || !m_window->m_cacheStore || !m_cacheClient) return;
    constexpr int kParallel = 3;
    while (m_cacheActive < kParallel && !m_downloadQueue.isEmpty()) {
        const RemoteCachePack pack = m_downloadQueue.takeFirst();
        const QString name = QFileInfo(pack.file).fileName();
        if (name.isEmpty() || name.contains(QStringLiteral(".."))) {
            ++m_cacheFailed;
            ++m_cacheDone;
            continue;
        }
        QDir().mkpath(QString::fromStdWString((m_window->m_cacheStore->root() / "downloaded").wstring()));
        const auto destPath = m_window->m_cacheStore->root() / "downloaded" / name.toStdWString();
        const QString dest = QString::fromStdWString(destPath.wstring());
        ++m_cacheActive;
        m_downloadStatus = tr(QStringLiteral("正在下载 %1 / %2 · %3")).arg(m_cacheDone + 1).arg(m_cacheTotal).arg(name);
        emit cacheDownloadChanged();
        m_cacheClient->downloadPackWithFallback(
            pack.url, pack.fallbackUrl, pack, dest,
            [this, name](bool ok, const QString& err) {
                if (!m_downloadActive) return;
                --m_cacheActive;
                ++m_cacheDone;
                if (!ok) {
                    ++m_cacheFailed;
                    m_downloadStatus = tr(QStringLiteral("下载失败：%1 · %2")).arg(name, err);
                } else {
                    std::string addErr;
                    if (!m_window->m_cacheStore->addPack(
                            m_window->m_cacheStore->root() / "downloaded" / name.toStdWString(),
                            slime::cache::CacheStore::kDownloadedDir, &addErr)) {
                        ++m_cacheFailed;
                        m_downloadStatus = tr(QStringLiteral("保存失败：%1 · %2")).arg(name, QString::fromStdString(addErr));
                    } else {
                        m_downloadStatus = tr(QStringLiteral("已下载 %1")).arg(name);
                    }
                }
                m_downloadProgress = m_cacheTotal > 0 ? static_cast<double>(m_cacheDone) / m_cacheTotal : 0.0;
                emit cacheDownloadChanged();
                beginNextCacheDownloads();
                if (m_cacheActive == 0 && m_downloadQueue.isEmpty()) finishCacheDownloads();
            },
            [this](qint64, qint64 total) {
                if (total <= 0) return;
                m_downloadProgress = std::clamp(m_downloadProgress, 0.0, 0.99);
                emit cacheDownloadChanged();
            });
    }
}

void QmlUiBridge::finishCacheDownloads()
{
    m_cacheTotal = 0;
    m_downloadActive = false;
    m_downloadProgress = 1.0;
    m_downloadStatus = tr(QStringLiteral("下载完成：成功 %1 个，失败 %2 个"))
                           .arg(m_cacheDone - m_cacheFailed).arg(m_cacheFailed);
    refreshCache();
    emit cacheDownloadChanged();
}

void QmlUiBridge::openCacheNetdisk()
{
    QDesktopServices::openUrl(QUrl(CacheDownloadClient::netdiskUrl()));
}

void QmlUiBridge::openCacheDownloadDialog()
{
    if (!m_window || !m_window->m_cacheStore || m_window->m_running || m_window->m_buildActive) return;
    CacheDownloadDialog dlg(m_window->m_cacheStore.get(), m_window);
    dlg.onChanged = [this]() { this->refreshCache(); };
    dlg.exec();
    refreshCache();
}

void QmlUiBridge::importCacheZip(const QString& path)
{
    if (!m_window) return;
    QString local = path;
    if (local.startsWith(QStringLiteral("file:")))
        local = QUrl(local).toLocalFile();
    if (local.isEmpty()) return;
    m_window->importCacheFromPath(local, false, false);
    refreshCache();
}

void QmlUiBridge::openCacheImportDialog()
{
    if (!m_window || !m_window->m_cacheStore || m_window->m_running || m_window->m_buildActive) return;
    CacheZipImportDialog dlg(m_window->m_cacheStore.get(), m_window);
    dlg.onImported = [this]() { this->refreshCache(); };
    dlg.exec();
    refreshCache();
}


QString QmlUiBridge::progressLog() const
{
    return m_window && m_window->m_progressStream ? m_window->m_progressStream->allText() : QString();
}

QString QmlUiBridge::feedbackLog() const
{
    return m_window && m_window->m_feedback ? m_window->m_feedback->allText() : QString();
}

QString QmlUiBridge::logText() const
{
    return m_window && m_window->m_logPanel && m_window->m_logPanel->view()
               ? m_window->m_logPanel->view()->toPlainText()
               : QString();
}


QString QmlUiBridge::helpHtml() const
{
    return helpTutorialHtml();
}

QString QmlUiBridge::gpuSummary() const
{
    if (!m_window) return QString();
    QString out;
    if (m_window->m_gpuScan) {
        out += tr(QStringLiteral("状态：可用 · 真实 GPU 自检通过\n"));
        out += tr(QStringLiteral("设备：%1\n")).arg(QString::fromStdString(m_window->m_gpuScan->deviceName()));
        const uint64_t vram = m_window->m_gpuScan->globalMemBytes();
        if (vram > 0)
            out += tr(QStringLiteral("显存：%1 GB\n")).arg(QString::number(vram / (1024.0 * 1024.0 * 1024.0), 'f', 1));
        const uint32_t cu = m_window->m_gpuScan->computeUnits();
        if (cu > 0) out += tr(QStringLiteral("计算单元：%1 CU\n")).arg(cu);
        out += tr(QStringLiteral("\nGPU 模式先做真实 GPU 自检（设备/内核/正确性）；自检通过后，搜索与规划的计算严格在 GPU 上执行，即使比 CPU 慢也不回退。只有自检不通过时，本次才会整次使用 CPU。"));
    } else {
        out += tr(QStringLiteral("状态：未启用 / 未探测\n\n"));
        if (!m_window->m_gpuProbeReason.empty())
            out += tr(QStringLiteral("原因：%1\n\n")).arg(QString::fromStdString(m_window->m_gpuProbeReason));
        out += tr(QStringLiteral("可以在「更多选项」或设置中启用 GPU。首次启用会进行可用性探测。"));
    }
    return out;
}


bool QmlUiBridge::gpuAvailable() const
{
    return m_window ? m_window->m_gpuAvailable : false;
}


QString QmlUiBridge::gpuDevice() const
{
    return m_window && m_window->m_gpuScan
               ? QString::fromStdString(m_window->m_gpuScan->deviceName()) : QString();
}
QString QmlUiBridge::gpuVram() const
{
    if (!m_window || !m_window->m_gpuScan) return QString();
    const uint64_t v = m_window->m_gpuScan->globalMemBytes();
    return v > 0 ? QStringLiteral("%1 GB").arg(QString::number(v / (1024.0 * 1024.0 * 1024.0), 'f', 1)) : QString();
}
QString QmlUiBridge::gpuCompute() const
{
    if (!m_window || !m_window->m_gpuScan) return QString();
    const uint32_t cu = m_window->m_gpuScan->computeUnits();
    return cu > 0 ? QStringLiteral("%1 CU").arg(cu) : QString();
}

QString QmlUiBridge::gpuStatusText() const
{
    if (!m_window) return QString();
    if (gpuAvailable()) {
        return m_window->m_w && m_window->m_w->gpuStatus
                   ? m_window->m_w->gpuStatus->text()
                   : tr(QStringLiteral("可用"));
    }
    if (!m_window->m_gpuProbeReason.empty())
        return tr(QStringLiteral("不可用：%1")).arg(QString::fromStdString(m_window->m_gpuProbeReason));
    if (m_window->m_gpuScan) return tr(QStringLiteral("已探测，但当前不可用"));
    return tr(QStringLiteral("尚未检测，点击「检测一次」"));
}


void QmlUiBridge::checkUpdate()
{
    if (m_updateChecking) return;
    if (!m_updateNet) m_updateNet = new QNetworkAccessManager(this);
    m_updateChecking = true;
    m_updateAvailable = false;
    m_updateLatestVersion.clear();
    m_updateStatus = tr(QStringLiteral("正在连接更新服务器…"));
    emit updateChanged();

    QNetworkRequest req(QUrl(QStringLiteral("https://raw.githubusercontent.com/PillerBean/SlimeFinder/main/version-beta.json")));
    req.setTransferTimeout(12000);
    QNetworkReply* reply = m_updateNet->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        m_updateChecking = false;
        if (reply->error() != QNetworkReply::NoError) {
            m_updateStatus = tr(QStringLiteral("检查失败：%1")).arg(reply->errorString());
            emit updateChanged();
            return;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
        const QString latest = doc.object().value(QStringLiteral("version")).toString();
        if (latest.isEmpty()) {
            m_updateStatus = tr(QStringLiteral("更新信息解析失败，请打开发布页查看。"));
            emit updateChanged();
            return;
        }
        m_updateLatestVersion = latest;
        auto parts = [](QString v) {
            v = v.trimmed();
            if (v.startsWith(QLatin1Char('v'), Qt::CaseInsensitive)) v.remove(0, 1);
            QList<int> out;
            for (const QString& p : v.split(QLatin1Char('.'))) out.append(p.toInt());
            return out;
        };
        const QList<int> a = parts(latest);
        const QList<int> b = parts(QStringLiteral("3.18.1.3"));
        bool newer = false;
        for (int i = 0; i < qMax(a.size(), b.size()); ++i) {
            const int x = i < a.size() ? a[i] : 0;
            const int y = i < b.size() ? b[i] : 0;
            if (x != y) { newer = x > y; break; }
        }
        m_updateAvailable = newer;
        m_updateStatus = newer ? tr(QStringLiteral("发现新版本 v%1")).arg(latest)
                               : tr(QStringLiteral("已是最新版本"));
        emit updateChanged();
    });
}


void QmlUiBridge::applyFullscreen(bool fullscreen)
{
    const auto windows = QGuiApplication::topLevelWindows();
    for (QWindow* w : windows) {
        auto* quick = qobject_cast<QQuickWindow*>(w);
        if (!quick) continue;
        if (fullscreen) quick->showFullScreen();
        else quick->showMaximized();
        return;
    }
}

void QmlUiBridge::toggleFullscreen()
{
    const auto windows = QGuiApplication::topLevelWindows();
    for (QWindow* w : windows) {
        auto* quick = qobject_cast<QQuickWindow*>(w);
        if (!quick) continue;
        applyFullscreen(quick->visibility() != QWindow::FullScreen);
        return;
    }
}

void QmlUiBridge::openReleasePage()
{
    QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/PillerBean/SlimeFinder/releases")));
}

bool QmlUiBridge::gpuProbing() const
{
    if (!m_window) return false;
    // 探测线程真正结束前保持 busy；即使 OpenCL 初始化极快，也保证至少显示一小段检测动画。
    if (m_gpuProbeVisualStart.isValid() && m_gpuProbeVisualStart.elapsed() < 700) return true;
    return m_window->m_gpuProbeFuture.valid();
}

void QmlUiBridge::probeGpu()
{
    if (!m_window) return;
    if (running()) {
        setError(tr(QStringLiteral("搜索或缓存构建进行中，暂不能检测 GPU")));
        return;
    }
    m_gpuProbeVisualStart.restart();
    // 只检测，不改变 GPU 开关；检测通过也不会自动启用。开关只在硬件面板里切换。
    m_window->startGpuProbeAsync();
    emit gpuProbeChanged();
}

QString QmlUiBridge::aboutSummary() const
{
    return QStringLiteral("SlimeFinder v3.19.1.0\n\n"
                          "史莱姆区块查找器\n"
                          "Java / 基岩版 · C++20 · Qt 6\n\n"
                          "许可：PolyForm Noncommercial 1.0.0\n"
                          "发布页：GitHub Releases\n\n"
                          "测试版（Pre-release）：新增 Java 26.4（26.4 / 26.4.1 合并）与冰洞支持；Bedrock 26.70 待上游群系树。\n"
                          "严格 GPU / CPU 单后端：真实 GPU 自检通过后严格使用 GPU；自检失败才整次改用 CPU。\n"
                          "经典 Widgets 界面仅作兼容保留，可通过 --classic 使用。");
}

QString QmlUiBridge::resourceText() const
{
    return m_window && m_window->m_w && m_window->m_w->resourceMonitor
               ? m_window->m_w->resourceMonitor->text()
               : QString();
}

QString QmlUiBridge::runCommand(const QString& line)
{
    if (!m_window) return QString();
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty()) return QString();
    if (trimmed.compare(QLatin1String("clear"), Qt::CaseInsensitive) == 0) return QStringLiteral("__CLEAR__");
    const QStringList parts = trimmed.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    if (parts.isEmpty()) return QString();
    return m_window->runCommand(parts.first().toLower(), parts.mid(1));
}

QStringList QmlUiBridge::commandNames() const
{
    return m_window ? m_window->commandNames() : QStringList();
}

QString QmlUiBridge::commandHelp(const QString& command) const
{
    return m_window ? m_window->commandHelp(command) : QString();
}

QVariantMap QmlUiBridge::completeCommand(const QString& line, int cursor) const
{
    QVariantMap out;
    if (!m_window) return out;
    const CommandHost::Completion c = m_window->completeCommand(line, cursor);
    out.insert(QStringLiteral("items"), c.items);
    out.insert(QStringLiteral("replaceStart"), c.replaceStart);
    out.insert(QStringLiteral("replaceLength"), c.replaceLength);
    out.insert(QStringLiteral("appendSpace"), c.appendSpace);
    return out;
}

void QmlUiBridge::startCacheBuild()
{
    if (!m_window) return;
    if (m_window->m_running || m_window->m_buildActive) return;
    m_lastError.clear();
    emit lastErrorChanged();
    if (m_window->m_w && m_window->m_w->bRadius)
        m_window->m_w->bRadius->setValue(cacheBuildRadius());
    m_window->setBuildModeActive(true);
    m_window->startSearch();
    m_running = running();
    emit runningChanged();
    emitIfChangedBool("canStart", canStart(), "canStartChanged");
}

void QmlUiBridge::removeCachePack(const QString& file)
{
    if (!m_window || !m_window->m_cacheStore || m_window->m_running || m_window->m_buildActive) return;
    std::string err;
    m_window->m_cacheStore->removePack(file.toStdString(), &err);
    if (!err.empty()) setError(QString::fromStdString(err));
    emit cachePacksChanged();
}

void QmlUiBridge::clearCachePacks()
{
    if (!m_window || !m_window->m_cacheStore || m_window->m_running || m_window->m_buildActive) return;
    std::string err;
    m_window->m_cache->clear();
    m_window->m_cacheStore->clearAll(&err);
    if (!err.empty()) setError(QString::fromStdString(err));
    emit cachePacksChanged();
}

void QmlUiBridge::openCacheDir()
{
    if (!m_window || !m_window->m_cacheStore) return;
    QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdWString(m_window->m_cacheStore->root().wstring())));
}

void QmlUiBridge::setError(const QString& text)
{
    if (m_lastError == text) return;
    m_lastError = text;
    emit lastErrorChanged();
}

void QmlUiBridge::emitIfChanged(const QString& key, const QVariant& value, const char* signal)
{
    auto it = m_last.constFind(key);
    if (it != m_last.constEnd() && it.value() == value) return;
    m_last[key] = value;
    QMetaObject::invokeMethod(this, signal, Qt::DirectConnection);
}

void QmlUiBridge::emitIfChangedInt(const QString& key, int value, const char* signal)
{
    emitIfChanged(key, QVariant(value), signal);
}

void QmlUiBridge::emitIfChangedBool(const QString& key, bool value, const char* signal)
{
    emitIfChanged(key, QVariant(value), signal);
}

void QmlUiBridge::poll()
{
    if (!m_window || !m_window->m_w) return;

    emitIfChangedInt("platform", platform(), "platformChanged");
    emitIfChanged("javaVersion", javaVersion(), "javaVersionChanged");
    emitIfChanged("bedrockVersion", bedrockVersion(), "bedrockVersionChanged");
    emitIfChanged("seed", seed(), "seedChanged");
    emitIfChangedInt("searchMode", searchMode(), "searchModeChanged");
    emitIfChangedInt("radius", radius(), "radiusChanged");
    emitIfChangedInt("cacheBuildRadius", cacheBuildRadius(), "cacheBuildRadiusChanged");
    emitIfChangedInt("startX", startX(), "startXChanged");
    emitIfChangedInt("startZ", startZ(), "startZChanged");
    emitIfChangedInt("targetCount", targetCount(), "targetCountChanged");
    emitIfChangedInt("threads", threads(), "threadsChanged");
    emitIfChangedBool("gpu", gpuEnabled(), "gpuEnabledChanged");
    emitIfChangedBool("lock", lockDirection(), "lockDirectionChanged");
    emitIfChangedBool("canStart", canStart(), "canStartChanged");

    if (m_searchUsesGpu != searchUsesGpu()) {
        m_searchUsesGpu = searchUsesGpu();
        emit searchUsesGpuChanged();
    }
    if (m_searchPrescanCacheHit != searchPrescanCacheHit()) {
        m_searchPrescanCacheHit = searchPrescanCacheHit();
        emit searchPrescanCacheHitChanged();
    }
    if (m_running != running()) {
        m_running = running();
        emit runningChanged();
        if (!m_running) {
            if (m_window->m_buildActive) {
                m_window->setBuildModeActive(false);
                emit cachePacksChanged();
            }
            poll(); // refresh final labels/results on the next tick
        }
    }

    emitIfChanged("progress", progress(), "progressChanged");
    emitIfChanged("progressExact", progressExact(), "progressChanged");
    syncSearchSession();
    emitIfChangedBool("progressDeterminate", progressDeterminate(), "progressChanged");
    // progressInfo/percent/elapsed/eta are all NOTIFY progressChanged.  The
    // numeric progress can stay at 0 while these labels update (pattern
    // preparation / farm planning), so they need their own change checks or
    // the QML action bar appears frozen.
    emitIfChanged("progressInfoText", progressInfo(), "progressChanged");
    emitIfChanged("progressPercentText", progressPercentText(), "progressChanged");
    emitIfChanged("progressElapsedText", progressElapsedText(), "progressChanged");
    emitIfChanged("progressEtaText", progressEtaText(), "progressChanged");
    emitIfChanged("stage", stage(), "stageChanged");
    emitIfChanged("status", status(), "statusChanged");
    emitIfChanged("eta", eta(), "etaChanged");
    emitIfChanged("resultSummary", resultSummary(), "resultSummaryChanged");
    emitIfChanged("resultReport", resultReport(), "resultReportChanged");
    // v3.18.5：结构化多人结果 + 搜索快照 meta 的变更通知。
    // 签名同时覆盖状态、用时、方案数和原始报告（onBest 的实时更新也会触发）。
    {
        const QString multiSig = m_window->m_multiResultState + QLatin1Char('|') +
                                 QString::number(m_window->m_multiResultElapsedMs) + QLatin1Char('|') +
                                 QString::number(static_cast<int>(m_window->m_multiPlans.size())) +
                                 QLatin1Char('|') + resultReport() +
                                 (multiResultMeta().value(QStringLiteral("stale")).toBool()
                                      ? QStringLiteral("|stale")
                                      : QStringLiteral("|fresh"));
        if (multiSig != m_lastMultiResultSig) {
            m_lastMultiResultSig = multiSig;
            emit multiResultChanged();
        }
    }
    emitIfChangedInt("ringScanMode", ringScanMode(), "ringScanModeChanged");
    emitIfChangedBool("minCoverageEnabled", minCoverageEnabled(), "coverageChanged");
    emitIfChanged("minCoverage", minCoverage(), "coverageChanged");
    emitIfChangedInt("bedrockSimDistance", bedrockSimDistance(), "bedrockSimDistanceChanged");
    emitIfChangedInt("multiCenterX", multiCenterX(), "multiChanged");
    emitIfChangedInt("multiCenterZ", multiCenterZ(), "multiChanged");
    emitIfChangedInt("multiSearchHalf", multiSearchHalf(), "multiChanged");
    emitIfChangedInt("multiScatterHalf", multiScatterHalf(), "multiChanged");
    emitIfChangedInt("multiPortalCount", multiPortalCount(), "multiChanged");
    emitIfChanged("multiTimeHours", multiTimeHours(), "multiChanged");
    emitIfChangedBool("multiInfiniteTime", multiInfiniteTime(), "multiChanged");
    emitIfChangedInt("multiMode", multiMode(), "multiChanged");
    emitIfChanged("multiEstimate", multiEstimate(), "multiChanged");
    emitIfChanged("multiHint", multiHint(), "multiChanged");
        emitIfChanged("multiSimQ", multiSimQ(), "multiSimChanged");
        emitIfChanged("multiSimUpper", multiSimUpper(), "multiSimChanged");
        emitIfChanged("multiSimPercent", multiSimPercent(), "multiSimChanged");
        emitIfChanged("multiSimRatio", multiSimRatio(), "multiSimChanged");
    emitIfChanged("multiSimPrevious", multiSimPrevious(), "multiSimChanged");
    emitIfChanged("multiSimGap", multiSimGap(), "multiSimChanged");
    emitIfChanged("multiSimWarning", multiSimWarning(), "multiSimChanged");
    emitIfChanged("multiSimModel", multiSimModel(), "multiSimChanged");

    emitIfChanged("progressLog", progressLog(), "activityChanged");
    emitIfChanged("feedbackLog", feedbackLog(), "activityChanged");
    emitIfChanged("logText", logText(), "activityChanged");
    emitIfChanged("resourceText", resourceText(), "activityChanged");
    emitIfChangedBool("gpuProbing", gpuProbing(), "gpuProbeChanged");
    emitIfChangedBool("gpuAvailable", gpuAvailable(), "gpuProbeChanged");
    emitIfChanged("gpuStatusText", gpuStatusText(), "gpuProbeChanged");
    emitIfChanged("gpuDevice", gpuDevice(), "gpuProbeChanged");
    emitIfChanged("gpuVram", gpuVram(), "gpuProbeChanged");
    emitIfChanged("gpuCompute", gpuCompute(), "gpuProbeChanged");

    if (m_window->m_w->resultView) {
        const QString text = m_window->m_w->resultView->toPlainText();
        if (text != m_lastResultText) {
            m_lastResultText = text;
            rebuildResults();
        }
    }
}

void QmlUiBridge::rebuildResults()
{
    m_results.clear();
    if (!m_window || !m_window->m_hasLastOutcome) {
        emit resultsChanged();
        return;
    }

    const auto& results = m_window->m_lastOutcome.results;
    const size_t shown = std::min<size_t>(results.size(), 5000);
    const bool ring = !m_window->m_lastAfk.empty();

    for (size_t i = 0; i < shown; ++i) {
        const MatchResult& r = results[i];
        qlonglong blockX = static_cast<qlonglong>(r.minX + r.maxX + 1) * 8;
        qlonglong blockZ = static_cast<qlonglong>(r.minZ + r.maxZ + 1) * 8;
        bool hasY = false;
        qlonglong blockY = 0;
        double coverage = 0.0;
        qlonglong area = 0;
        QString bestArch;
        if (ring && i < m_window->m_lastAfk.size()) {
            const auto& afk = m_window->m_lastAfk[i];
            blockX = afk.x;
            blockZ = afk.z;
            if (afk.hasUsableArea) {
                coverage = afk.usablePercent;
                area = static_cast<qlonglong>(afk.usableBlocks);
                bestArch = QString::fromStdString(afk.bestArchitecture);
            } else {
                coverage = afk.coveragePercent;
                area = static_cast<qlonglong>(afk.coveredBlocks);
            }
            if (afk.hasHeight) {
                hasY = true;
                blockY = afk.afkBaseY + afk.bestHeight;
            }
        }
        const double distance = std::hypot(
            static_cast<double>(blockX >> 4) - static_cast<double>(m_window->m_lastInfo.startX),
            static_cast<double>(blockZ >> 4) - static_cast<double>(m_window->m_lastInfo.startZ));

        QVariantMap row;
        row.insert(QStringLiteral("index"), static_cast<int>(i + 1));
        row.insert(QStringLiteral("x"), blockX);
        row.insert(QStringLiteral("z"), blockZ);
        row.insert(QStringLiteral("y"), blockY);
        row.insert(QStringLiteral("hasY"), hasY);
        row.insert(QStringLiteral("distance"), distance);
        row.insert(QStringLiteral("coverage"), coverage);
        row.insert(QStringLiteral("area"), area);
        row.insert(QStringLiteral("bestArchitecture"), bestArch);
        row.insert(QStringLiteral("usableArea"), ring && i < m_window->m_lastAfk.size() &&
                                                  m_window->m_lastAfk[i].hasUsableArea);
        row.insert(QStringLiteral("command"), m_window->cacheCommandFor(r));
        row.insert(QStringLiteral("ring"), ring);
        row.insert(QStringLiteral("platform"), platform());
        row.insert(QStringLiteral("javaVersion"), javaVersion());
        row.insert(QStringLiteral("seed"), static_cast<qlonglong>(m_window->m_lastInfo.options.worldSeed));
        m_results << row;
    }
    emit resultsChanged();
}

} // namespace slime
