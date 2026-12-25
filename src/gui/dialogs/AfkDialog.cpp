// v3.5.2（任务 1 的界面）：挂机点（环形覆盖）对话框 —— 实现
#include "i18n/UiText.h"
#include "gui/dialogs/AfkDialog.h"
#include "core/HeightRefiner.h"
#include "core/BedrockFarm.h"

#include <QApplication>
#include <QClipboard>
#include <QAbstractItemView>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace {
slime::SlimeChunkPredicate makePredicate(int version, int64_t seed)
{
    const slime::Version v = (version == 1) ? slime::Version::Bedrock : slime::Version::Java;
    return [v, seed](int cx, int cz) { return slime::SlimeEngine::isSlimeChunk(v, seed, cx, cz); };
}
} // namespace

QString AfkDialog::commandFor(const slime::AfkCandidate& c)
{
    // v3.15.x：高度相对平台顶面；旧版本平台顶面 Y=1，1.18+ 为 -63。
    const int y = c.hasHeight ? (c.afkBaseY + c.bestHeight) : 100;
    // AFK X/Z are block coordinates whose reference point is the block centre
    // (the 24 check uses the actual player feet).
    return QStringLiteral("/tp @s %1 %2 %3")
        .arg(static_cast<double>(c.x) + 0.5, 0, 'f', 1)
        .arg(y)
        .arg(static_cast<double>(c.z) + 0.5, 0, 'f', 1);
}

QString AfkDialog::cellTextFor(const slime::AfkCandidate& c)
{
    QString text = slime::ui::t("ui.d5a72d5948cc")
        .arg(c.x)
        .arg(c.z)
        .arg(c.chunkX)
        .arg(c.chunkZ)
        .arg(static_cast<long long>(c.coveredBlocks))
        .arg(c.coveredChunks)
        .arg(QString::number(c.coveragePercent, 'f', 1));
    if (c.hasHeight) {
        text += QStringLiteral("  |  ") + slime::ui::t("ui.afk_height_suffix")
                                                 .arg(c.bestHeight)
                                                 .arg(QString::number(c.effectiveArea, 'f', 1));
    }
    return text;
}

AfkDialog::AfkDialog(const Context& ctx, QWidget* parent) : QDialog(parent), m_ctx(ctx)
{
    setWindowTitle(slime::ui::t("ui.b6de53b59039"));
    setMinimumSize(760, 460);

    auto* lay = new QVBoxLayout(this);

    auto* top = new QHBoxLayout();
    top->addWidget(new QLabel(slime::ui::t("ui.c6a32c203a5a"), this));
    m_radius = new QSpinBox(this);
    m_radius->setRange(32, 512);
    m_radius->setSingleStep(16);
    m_radius->setValue(128);
    m_radius->setToolTip(slime::ui::t("ui.ed1b4230d88b"));
    top->addWidget(m_radius);
    top->addSpacing(12);
    top->addWidget(new QLabel(slime::ui::t("ui.0fbc1a0a534e"), this));
    m_topN = new QSpinBox(this);
    m_topN->setRange(1, 20);
    m_topN->setValue(5);
    top->addWidget(m_topN);
    top->addSpacing(12);
    top->addSpacing(12);
    top->addWidget(new QLabel(slime::ui::t("ui.3541a097fb69"), this));
    m_platform = new QComboBox(this);
    m_platform->addItem(slime::ui::t("ui.8accf0fe2eed"), 0);
    m_platform->addItem(slime::ui::t("ui.618fd37c0c01"), 1);
    top->addWidget(m_platform);
    top->addSpacing(12);
    top->addWidget(new QLabel(slime::ui::t("ui.257d31e37e28"), this));
    m_version = new QComboBox(this);
    for (const auto& v : slime::javaVersionOptions()) m_version->addItem(QString::fromUtf8(v.label), v.id);
    m_version->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_version->setMinimumWidth(150);
    if (m_version->view()) m_version->view()->setMinimumWidth(230);
    top->addWidget(m_version);
    auto* btnRe = new QPushButton(slime::ui::t("ui.3635d74e2884"), this);
    top->addWidget(btnRe);
    top->addStretch();
    lay->addLayout(top);

    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    lay->addWidget(m_summary);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(12);
    m_table->setHorizontalHeaderLabels({ QStringLiteral("#"), QStringLiteral("X"), QStringLiteral("Z"),
                                         slime::ui::t("ui.3da82d85c5de"), slime::ui::t("ui.6e1a9b47c22b"),
                                         slime::ui::t("ui.30c8ff494553"), slime::ui::t("ui.d5d366170935"),
                                         slime::ui::t("ui.d5f4497fa38f"), slime::ui::t("ui.977c87ae5b09"),
                                         slime::ui::t("ui.afk_height"),
                                         slime::ui::t("ui.afk_effective_area"),
                                         slime::ui::t("ui.afk_y") });
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    lay->addWidget(m_table, 1);

    auto* bottom = new QHBoxLayout();
    auto* btnCopy = new QPushButton(slime::ui::t("ui.6ef6643d1733"), this);
    auto* btnCopyAll = new QPushButton(slime::ui::t("ui.b55b79e1c9e9"), this);
    auto* btnClose = new QPushButton(slime::ui::t("ui.6c14bd7f6f9e"), this);
    bottom->addWidget(btnCopy);
    bottom->addWidget(btnCopyAll);
    bottom->addStretch();
    bottom->addWidget(btnClose);
    lay->addLayout(bottom);

    connect(btnRe, &QPushButton::clicked, this, [this]() { recompute(); });
    connect(m_platform, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { recompute(); });
    connect(m_version, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { recompute(); });
    connect(m_radius, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { recompute(); });
    connect(m_topN, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { recompute(); });
    connect(btnClose, &QPushButton::clicked, this, &QDialog::accept);
    connect(btnCopy, &QPushButton::clicked, this, [this]() {
        const int row = m_table->currentRow();
        if (row >= 0 && row < static_cast<int>(m_results.size()))
            QApplication::clipboard()->setText(commandFor(m_results[static_cast<size_t>(row)]));
    });
    connect(btnCopyAll, &QPushButton::clicked, this, [this]() {
        QStringList lines;
        for (const auto& c : m_results) {
            lines << QStringLiteral("%1   // %2").arg(commandFor(c), cellTextFor(c));
        }
        QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
    });

    recompute();
}

void AfkDialog::recompute()
{
    m_results.clear();
    const int radius = m_radius ? m_radius->value() : 128;
    const int topN = m_topN ? m_topN->value() : 5;

    // v3.16.x: both platforms need a 3D biome map; Bedrock uses Java parity for 1.18+.
    const int platform = m_platform ? m_platform->currentData().toInt() : 0;
    const int versionId = m_version ? m_version->currentData().toInt() : slime::defaultJavaVersionId();
    slime::WorldGenOptions wg = m_ctx.worldGen;
    if (platform == 1 || !slime::isWorldGenSupportedForVersion(versionId, wg.type))
        wg = slime::WorldGenOptions{};
    if (wg.type == slime::WorldGenType::SingleBiome &&
        !slime::isSingleBiomeValidForVersion(versionId, wg.singleBiomeId))
        wg = slime::WorldGenOptions{};
    m_biome.init(versionId, m_ctx.seed, wg);
    m_weighted = (platform == 0 && m_biome.valid());

    // 范围保护：窗口过大时在中心收窄；加权模式窗口上限更小（planner 限 1024 方块）
    int minX = m_ctx.minX, maxX = m_ctx.maxX, minZ = m_ctx.minZ, maxZ = m_ctx.maxZ;
    const int kMaxChunks = m_weighted ? 40 : 64;
    QString clampNote;
    if (maxX - minX + 1 > kMaxChunks || maxZ - minZ + 1 > kMaxChunks) {
        const int cx = (minX + maxX) / 2, cz = (minZ + maxZ) / 2;
        minX = cx - kMaxChunks / 2; maxX = minX + kMaxChunks - 1;
        minZ = cz - kMaxChunks / 2; maxZ = minZ + kMaxChunks - 1;
        clampNote = slime::ui::t("ui.5d620800ad53")
                        .arg(kMaxChunks)
                        .arg(m_weighted ? slime::ui::t("ui.ba3ffefed9ce") : QString());
    }

    slime::AfkPlanOptions o;
    o.area = slime::Rect{ minX, maxX, minZ, maxZ };
    o.radius = radius;
    o.innerRadius = 24;
    o.topN = topN;
    o.minSeparation = 24;
    o.coarseStep = 4;
    o.version = (platform == 1) ? slime::Version::Bedrock : slime::Version::Java;
    o.worldSeed = m_ctx.seed;
    o.worldGen = wg;
    if (m_weighted) {
        o.weightAt = [this](int bx, int bz) { return weightAtBlock(bx, bz); };
    }
    const auto pred = makePredicate(m_ctx.version, m_ctx.seed);
    m_results = slime::AfkPlanner::plan(o, pred);

    // v3.16.x: final scoring.
    //   Java: height-aware single-layer ring model, biome sampled at the farm layer.
    //   Bedrock: fixed footprint + full Y<40 stack average efficiency, with
    //            simulated-chunk mask, per-layer 3D biome mask and sulfur-cube
    //            weight competition (formal 26.30+).
    if (!m_results.empty()) {
        const slime::Version ver = (m_ctx.version == 1) ? slime::Version::Bedrock : slime::Version::Java;
        const slime::Platform plat = (platform == 1) ? slime::Platform::Bedrock : slime::Platform::Java;
        if (platform == 1 && m_biome.valid()) {
            slime::BedrockFarmOptions fo;
            fo.innerRadius = 24;
            fo.outerRadius = radius;
            fo.simDistance = m_ctx.simDistance;
            fo.biomeVersionId = versionId;
            fo.seed = m_ctx.seed;
            fo.versionLabel = m_ctx.bedrockVersionLabel.toStdString();
            for (auto& c : m_results) {
                fo.centerX = c.x;
                fo.centerZ = c.z;
                const auto fr = slime::BedrockFarmAnalyzer::analyze(fo, m_biome, pred);
                if (!fr.valid) continue;
                c.bedrockLayered = true;
                c.farmCenterX = c.x;
                c.farmCenterZ = c.z;
                c.x = fr.afkX;
                c.z = fr.afkZ;
                c.chunkX = c.x >= 0 ? c.x / 16 : -((-c.x + 15) / 16);
                c.chunkZ = c.z >= 0 ? c.z / 16 : -((-c.z + 15) / 16);
                c.hasHeight = true;
                c.afkBaseY = 0;
                c.bestHeight = fr.afkY;
                c.heightBandLo = c.heightBandHi = fr.afkY;
                c.farmLayers = fr.layers;
                c.farmValidLayers = fr.validLayers;
                c.farmActiveLayers = fr.activeLayers;
                c.farmSulfurLayers = fr.sulfurLayers;
                c.farmAverageEfficiency = fr.averageEfficiency;
                c.effectiveArea = fr.averageEfficiency;
                c.coveredWeight = fr.averageEfficiency;
                c.coveredBlocks = static_cast<int64_t>(std::llround(fr.averageEfficiency));
                c.heightBlocks = c.coveredBlocks;
            }
            std::stable_sort(m_results.begin(), m_results.end(), [](const auto& a, const auto& b) {
                if (a.bedrockLayered != b.bedrockLayered) return a.bedrockLayered;
                return a.farmAverageEfficiency > b.farmAverageEfficiency;
            });
        } else {
            slime::HeightRefiner refiner(ver, m_ctx.seed, versionId, plat, m_weighted, 39, wg);
            if (refiner.valid()) {
                const int baseY = slime::afkBaseYForVersion(versionId, platform == 1);
                for (auto& c : m_results) {
                    auto r = refiner.refine(c.x, c.z, 24, radius, 16);
                    if (!r.valid) continue;
                    if (platform != 1) {
                        slime::HeightRefiner farmLayerRefiner(ver, m_ctx.seed, versionId, plat, m_weighted,
                                                              baseY + r.bestHeight, wg);
                        const auto r2 = farmLayerRefiner.refine(c.x, c.z, 24, radius, 16);
                        if (r2.valid) r = r2;
                    }
                    c.hasHeight = true;
                    c.bestHeight = r.bestHeight;
                    c.heightBandLo = r.bandLo;
                    c.heightBandHi = r.bandHi;
                    c.effectiveArea = r.effectiveArea;
                    c.heightBlocks = r.coveredBlocks;
                    c.afkBaseY = baseY;
                    c.x = r.x;
                    c.z = r.z;
                    c.chunkX = c.x >= 0 ? c.x / 16 : -((-c.x + 15) / 16);
                    c.chunkZ = c.z >= 0 ? c.z / 16 : -((-c.z + 15) / 16);
                }
                slime::AfkPlanner::measureStrictForCandidates(m_results, o, pred, versionId,
                                                              m_ctx.seed, m_weighted);
                std::stable_sort(m_results.begin(), m_results.end(), [](const auto& a, const auto& b) {
                    if (a.hasHeight != b.hasHeight) return a.hasHeight;
                    if (std::abs(a.effectiveArea - b.effectiveArea) > 1e-9)
                        return a.effectiveArea > b.effectiveArea;
                    return a.coveredWeight > b.coveredWeight;
                });
            }
        }
    }

    fillTable();

    if (m_summary) {
        const int64_t totalBlocks = slime::AfkPlanner::slimeBlocksInArea(o.area, pred);
        const int64_t blocks = static_cast<int64_t>(o.area.maxX - o.area.minX + 1) * (o.area.maxZ - o.area.minZ + 1) * 256;
        if (m_results.empty()) {
            m_summary->setText(slime::ui::t("ui.a3dc656d9638")
                                   .arg(m_ctx.source, clampNote));
        } else {
            const QString mode = m_weighted
                                     ? slime::ui::t("ui.33f83b437991")
                                           .arg(QString::fromUtf8(slime::BiomeMap::labelForVersionId(versionId)))
                                     : slime::ui::t("ui.c004ab47a6a1");
            m_summary->setText(slime::ui::t("ui.92d2032a130f")
                                   .arg(m_ctx.source, clampNote)
                                   .arg(blocks > 0 ? QString::number(double(totalBlocks) * 100.0 / double(blocks), 'f', 1)
                                                   : QStringLiteral("-"))
                                   .arg(cellTextFor(m_results.front()))
                                   .arg(mode));
            if (m_results.front().farmLayers == 16)
                m_summary->setText(m_summary->text() + QStringLiteral("  |  ") +
                                   slime::ui::t("ui.bedrock_checker_arch_note"));
        }
    }
    std::fprintf(stderr, "[挂机点] R=%d 候选=%d 区域=[%d..%d]x[%d..%d] 结果=%zu\n", radius, topN,
                 o.area.minX, o.area.maxX, o.area.minZ, o.area.maxZ, m_results.size());
}

// v3.5.2（任务 3）：方块 → 群系权重（1:16 采样并缓存，避免逐块查询）
double AfkDialog::weightAtBlock(int blockX, int blockZ)
{
    static int64_t lastKey = (std::numeric_limits<int64_t>::min)();
    static double lastVal = 1.0;
    const int64_t key = (static_cast<int64_t>(blockX >> 4) << 32) ^ static_cast<uint32_t>(blockZ >> 4);
    if (key == lastKey) return lastVal;
    const int id = m_biome.biomeAtY(blockX, 39, blockZ, 16);
    lastVal = slime::spawnWeight(id, slime::Platform::Java);
    lastKey = key;
    return lastVal;
}

void AfkDialog::fillTable()
{
    if (!m_table) return;
    m_table->setRowCount(static_cast<int>(m_results.size()));
    for (int i = 0; i < static_cast<int>(m_results.size()); ++i) {
        const auto& c = m_results[static_cast<size_t>(i)];
        m_table->setItem(i, 0, new QTableWidgetItem(QString::number(i + 1)));
        m_table->setItem(i, 1, new QTableWidgetItem(QString::number(c.x)));
        m_table->setItem(i, 2, new QTableWidgetItem(QString::number(c.z)));
        m_table->setItem(i, 3, new QTableWidgetItem(QStringLiteral("%1,%2").arg(c.chunkX).arg(c.chunkZ)));
        m_table->setItem(i, 4, new QTableWidgetItem(QString::number(static_cast<long long>(c.coveredBlocks))));
        m_table->setItem(i, 5, new QTableWidgetItem(QString::number(c.coveredChunks)));
        m_table->setItem(i, 6, new QTableWidgetItem(QStringLiteral("%1%").arg(QString::number(c.coveragePercent, 'f', 1))));
        m_table->setItem(i, 7, new QTableWidgetItem(QString::number(c.coveredWeight, 'f', 0)));
        m_table->setItem(i, 8, new QTableWidgetItem(QString::number(c.avgWeight, 'f', 2)));
        m_table->setItem(i, 9, new QTableWidgetItem(c.hasHeight ? QString::number(c.bestHeight) : QStringLiteral("-")));
        m_table->setItem(i, 10, new QTableWidgetItem(c.hasHeight ? QString::number(c.effectiveArea, 'f', 1) : QStringLiteral("-")));
        m_table->setItem(i, 11, new QTableWidgetItem(c.hasHeight ? QString::number(c.afkBaseY + c.bestHeight) : QStringLiteral("-")));
        if (c.onChunkCorner) {
            m_table->item(i, 1)->setToolTip(slime::ui::t("ui.c327477ff7e5"));
        }
    }
    if (!m_results.empty()) m_table->selectRow(0);
}

