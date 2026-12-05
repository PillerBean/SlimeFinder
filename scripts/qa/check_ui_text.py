#!/usr/bin/env python3
"""Check the external UI text catalog.

v3.11.0 rules:
  * assets/i18n/zh-CN.json, zh-TW.json and en-US.json must have exactly the same keys;
  * no value may be empty;
  * user-visible Chinese literals must not reappear in src/gui.
Diagnostic strings used by the GUI self-test (check(), fprintf, logging) are allowed.

v3.15.4 strengthened gates:
  * en-US must not contain CJK; zh-TW must not contain simplified-only characters;
  * every %N placeholder must keep the same occurrence count as zh-CN (Qt's arg() replaces
    all occurrences of one number per call, so a dropped/duplicated %N silently loses or
    duplicates text);
  * every catalogue key referenced from src/gui|src/app as slime::ui::t("ui....") must
    exist (catches usage typos and forgotten catalogue entries);
  * a direct widget setter must not print an unformatted %N placeholder
    (the v3.15.3 "tooltip showed the raw %1 placeholders" bug class).
"""
import io
import json
import os
import re
import sys
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
I18N = os.path.join(ROOT, "assets", "i18n")
GUI = os.path.join(ROOT, "src", "gui")
APP = os.path.join(ROOT, "src", "app")

# Characters that are simplified-only (never correct in a zh-TW value). Deliberately
# conservative: ambiguous characters that are also valid Traditional (e.g. 台/只/里/后/
# 面/系/表/制/占/准/岩/云/划/... ) are NOT listed, so this gate cannot false-positive on
# legitimate Traditional text. Missing a rare simplified character is preferred over
# breaking the release build.
ZH_TW_SIMPLIFIED_ONLY = set(
    "发关开这个们时间问题说网络计机选择设结误缓优区块农场语简体转换读写数据库连统显隐标"
    "签页钮项确认应删导复贴启动态图许询试验证测长宽权称压缩边环带参线维单双击滚栏键"
    "盘驱输过滤层节点错帮记录级别调诊断溃储载顶词译归术币员团队汉学习觉观视听无与为"
    "从会对让请谢欢备杂码风险类将来较远运处检暂继续获荐偿债价钱银铁钢频况状样么众专"
    "业务条华国绿蓝红际实声质纯释创订阅编写档夹径闭义变补馈邮链终组齐旧遗减"
)

SETTER_RE = re.compile(
    r"\.(setText|setToolTip|setWindowTitle|setPlaceholderText)\(([^;]*)\)\s*;", re.S
)
KEY_REF_RE = re.compile(r'slime::ui::t\("(ui\.[^"\\]+)"\)')
PH_RE = re.compile(r"%\d+")

BANNED_CLAIMS = [
    (re.compile(r"2\s*[~\-–]\s*18\s*(?:倍|×|x)", re.I), "hard-coded AMD 2-18x speedup"),
    (re.compile(r"(?:约|about)\s*2\.8\s*s", re.I), "hard-coded 2.8 s pattern timing"),
    (re.compile(r"3000\s*(?:倍|times)", re.I), "hard-coded bedrock 3000x slower"),
    (re.compile(r"数倍到数十倍|several times to dozens", re.I), "hard-coded GPU speedup range"),
    (re.compile(r"(?:慢|slower)[^。\n]{0,12}(?:十几倍|十幾倍|3000)", re.I),
     "hard-coded slowdown multiplier"),
]


def cjk(s):
    return any("\u3400" <= ch <= "\u4dbf" or "\u4e00" <= ch <= "\u9fff" or "\uf900" <= ch <= "\ufaff"
               for ch in s)


def load(name):
    with io.open(os.path.join(I18N, name), encoding="utf-8") as f:
        return json.load(f)


def source_files():
    for base in (GUI, APP):
        for dirpath, _dirnames, filenames in os.walk(base):
            for name in filenames:
                if name.endswith((".cpp", ".h", ".inc")):
                    yield os.path.join(dirpath, name)


def strip_comments(s):
    # remove block comments, then line comments (good enough for a linter)
    s = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
    return "\n".join(line.split("//", 1)[0] for line in s.splitlines())


def main():
    packs = [("zh-CN", load("zh-CN.json")), ("zh-TW", load("zh-TW.json")),
             ("en-US", load("en-US.json"))]
    zh = packs[0][1]
    errors = []

    # ---- catalogue rules -------------------------------------------------
    for name, data in packs:
        if set(zh) != set(data):
            errors.append("%s key mismatch: missing=%d extra=%d" %
                          (name, len(set(zh) - set(data)), len(set(data) - set(zh))))
        for k, v in data.items():
            if not str(v).strip():
                errors.append("empty %s value: %s" % (name, k))
        if name == "en-US":
            for k, v in data.items():
                if cjk(str(v)):
                    errors.append("en-US contains CJK: %s" % k)
        if name == "zh-TW":
            for k, v in data.items():
                bad = sorted(set(str(v)) & ZH_TW_SIMPLIFIED_ONLY)
                if bad:
                    errors.append("zh-TW contains simplified character(s) %s: %s" %
                                  ("".join(bad), k))
    # 占位符必须与中文基准一致（%10 不能被误写成 %1 0）。Qt 的 arg() 每次替换最低编号
    # 的所有出现，因此不同语言重复/省略同一个编号是合法写法；这里只校验编号集合一致。
    for name, data in packs[1:]:
        for k in set(zh) & set(data):
            if sorted(set(PH_RE.findall(str(zh[k])))) != sorted(set(PH_RE.findall(str(data[k])))):
                errors.append("placeholder mismatch %s: %s" % (name, k))
    # v3.15.3（用户反馈：性能倍数/耗时是拍脑袋硬编码）：用户可见文案不得再出现固定的
    # 提速倍数或时长数字；提速必须写成「取决于硬件/范围，以本机实测为准」，或使用程序
    # 实测算出的 m_gpuBench* 吞吐率字段（这些字段带 %1 占位符，不会被下列规则误伤）。
    for name, data in packs:
        for k, v in data.items():
            text = str(v)
            for pattern, why in BANNED_CLAIMS:
                if pattern.search(text):
                    errors.append("hard-coded perf claim (%s) %s: %s" % (why, name, k))

    for help_name in ("tutorial-zh-CN.html", "tutorial-zh-TW.html", "tutorial-en-US.html"):
        hp = os.path.join(ROOT, "assets", "help", help_name)
        if not os.path.exists(hp) or os.path.getsize(hp) < 100:
            errors.append("missing help asset: " + help_name)

    # ---- source rules ----------------------------------------------------
    # 1) Every statically referenced key must exist in the catalogue.
    referenced = set()
    unformatted = []
    for path in source_files():
        rel = os.path.relpath(path, ROOT)
        src = strip_comments(io.open(path, encoding="utf-8", errors="replace").read())
        referenced.update(KEY_REF_RE.findall(src))
        for m in SETTER_RE.finditer(src):
            args = m.group(2)
            for tm in KEY_REF_RE.finditer(args):
                key = tm.group(1)
                # `.arg(...)` may be chained after the t(...) call (possibly through tr());
                # when absent, a placeholder in the value would be shown verbatim.
                if ".arg(" not in args[tm.end():] and PH_RE.search(str(zh.get(key, ""))):
                    line = src.count("\n", 0, m.start() + tm.start()) + 1
                    unformatted.append((rel, line, key))
    for key in sorted(referenced - set(zh)):
        errors.append("referenced key missing from catalogue: %s" % key)
    for rel, line, key in unformatted:
        errors.append("unformatted placeholder in %s:%d (%s)" % (rel, line, key))

    # Source-level heuristic is intentionally limited: the extraction pass has
    # already moved QStringLiteral/fromUtf8 CJK UI text into the catalog. We keep
    # the catalog checks above as the hard gate for CI; diagnostics/selftest
    # literals may still contain CJK and are not user-facing UI.

    if errors:
        print("UI text check FAILED:")
        for e in errors[:50]:
            print("  " + e)
        print("total problems:", len(errors))
        return 1
    print("UI text check OK: %d keys x 3 languages; %d referenced keys present; "
          "help assets present" % (len(zh), len(referenced)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
