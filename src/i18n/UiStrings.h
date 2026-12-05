#pragma once

// v3.11.0：UI 文案全部来自 assets/i18n/*.json；这里只保留语言枚举和兼容 API。
// 新代码请直接使用 slime::ui::t("ui....")。

#include <QHash>
#include <QString>
#include <QStringList>

namespace slime {
namespace ui {

enum class Language { Chinese = 0, English = 1, Traditional = 2 };

enum class Key {
    // v3.15.x（UI 修复）：ModePattern 已随密度引擎删除，但枚举值仍占 0 号位，
    //   导致 kKeyTextKeys[] 与 Key 错位一格（环形扫描 combo 第 3 项显示整段提示文案，
    //   把搜索页左栏撑到 800+ px、触发横向滚动条）。移除后与文案表一一对应。
    ShapeSquare = 0,
    ShapeRing,
    ShapeSquareTip,
    ShapeRingTip,
    RingScanFast,
    RingScanExact,
    RingScanTip,
    SmartRange,
    SmartRangeTip,
    AdvancedParamsTitle,
    RingCoarseStep,
    RingCoarseStepTip,
    StatBands,
    StatBandsTip
};

QString text(Key k);
QString tr(const QString& zh);
const QHash<QString, QString>& zhToEn();

Language& currentLanguageRef();
void setLanguage(Language lang);
Language language();
bool isEnglish();
bool isTraditional();

} // namespace ui
} // namespace slime
