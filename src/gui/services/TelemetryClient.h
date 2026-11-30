// TelemetryClient.h - 匿名统计客户端（默认关闭；用户主动开启后才发送）
//
// 隐私边界：
//   * 发送：版本/语言、系统/CPU/GPU/内存档位、游戏平台、Java 世界种子（基岩版为空）、
//     搜索范围/起点、结果数量与前 5 条结果坐标、耗时/缓存构建信息；
//   * 不发送存档路径、日志内容、账号或持久设备 ID；服务端不保存 IP；详见 docs/privacy.md；
//   * 服务端不保存 IP；详见 docs/privacy.md。
#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>

namespace slime::gui {

class TelemetryClient : public QObject {
public:
    explicit TelemetryClient(QObject* parent = nullptr);

    void load();
    bool enabled() const noexcept { return m_enabled; }
    QString endpoint() const { return m_endpoint; }

    // 由“匿名统计”对话框调用；写入 telemetry.json
    void setSettings(bool enabled, const QString& endpoint);
    void save() const;

    // 启动事件（每次运行最多一次）
    void reportAppStart(const QString& version);

    // 搜索完成/取消/失败事件（search 已包含种子/设置/结果/速度/状态，详见 docs/privacy.md）
    void reportSearchDetailed(const QString& version, const QString& gpuName, const QJsonObject& search);

    // 缓存构建完成事件
    void reportCacheBuild(const QString& version, int64_t areaChunks,
                          double durationMs, int64_t builtEntries, bool cancelled, bool hitBudget);

private:
    QJsonObject hardware() const;
    QJsonObject base(const QString& version) const;
    void post(const QJsonObject& event);
    static QString configPath();
    static int bucketLog10(int64_t v);
    static int bucketCount(int64_t v);

    bool m_enabled = false;
    QString m_endpoint;
    bool m_appStartReported = false;
};

} // namespace slime::gui
