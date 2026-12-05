# FileIndexer · 本地文件索引器

只读的本地文件搜索器：手动收录若干目录（递归），按**文件名 / 拼音（全拼、首字母、一位纠错）/ 时间 / 文本正文**找文件。
不修改被收录的任何文件，只申请读权限。

## 特性

- **只收录你指定的目录**：界面多选或把文件夹拖进窗口；清单存在缓存里，随时可加可删。
- **可删目录**：侧栏「收录目录」每行右侧有垃圾桶，右键也有「从收录中移除」，移除只影响索引、不碰磁盘文件。
- **文件名搜索**：子串匹配 + 拼音全拼（`baogao`）、首字母（`ndbg`）、最多一位纠错、子序列。
- **正文搜索**（可选勾选「搜内容」）：两级过滤 —— 先按名字/时间/后缀/分组筛候选，再现场读候选正文，命中给出行号与上下文。
- **分组侧栏**：后缀（.md/.cpp/.jpg…）、修改时间（今天/7天/30天/更早）、类别、大小、标签、收录目录；点一下即筛选。
- **设置面板**（右上角齿轮）：排除名单（按目录名/文件名，忽略大小写）、正文读取上限、超大文件跳过阈值、空闲落盘分钟数，保存即生效、下次扫描应用。
- **内存常驻 + 空闲落盘**：元数据只在内存里，20 分钟无交互自动写 `index.json`（原子替换），退出时也写。
- **右键菜单**：打开、打开所在文件夹、复制完整路径、打标签、从索引移除。

## 构建

依赖两个自研库：`VCUI`（界面）与 `cpploclib`（XGstudio-cpp-Core，提供 `xgfs / xgcfg / xgthread`）。

```bat
call "%VS%\VC\Auxiliary\Build\vcvars64.bat"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release ^
      -DVCUI_DIR=D:/XGstudio/VCUI -DXGCORE_DIR=D:/XGstudio/cpploclib
cmake --build build --parallel
```

产物：`build\bin\FileIndexer.exe`，缓存与它同目录的 `index.json`。

## 拼音码表

`src\pinyin_data.h` 由 `tools\gen_pinyin.py` + `tools\pinyin.txt`（来自 pinyin-data，MIT）生成：
406 个音节、20992 个汉字。要更新直接重跑脚本，不需要改编译配置。

## 结构

```
src/main.cpp      界面、交互、搜索调度、缓存时机
src/Indexer.*     Record/Store、递归扫描、JSON 读写
src/Pinyin.*      全拼/首字母/纠错/打分
src/TextFile.*    编码识别（BOM/UTF-8/GBK）、前缀读取、逐行查找
tools/            码表生成、拼音单测、截图脚本
```

## 已知限制

- 目录监听（xgwatch）尚未接入，目前是「启动时自动扫描 + 手动重新扫描」。
- 单个文件超过 50 MB（可调）只记元数据、不读正文；一轮正文搜索总量有预算上限，超出就停。
- 拼音纠错只容忍一位错字，且查询长度需 ≥3。
