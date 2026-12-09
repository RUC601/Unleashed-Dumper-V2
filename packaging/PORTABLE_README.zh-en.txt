Unleashed Dumper v2.5 — Windows x64

使用
1. 完整解压 ZIP 到可写文件夹，双击 UnleashedDumperV2.exe。不要只复制 EXE。
2. 偏移分析：选择 CN（国服）、World（普通国际服）或 Nexon（韩国 Nexon），手填版本或点击“获取最新”。
3. 打开已有 PE Dump / report.json 后点击“开始分析”；需要现场采集或导出 PE 镜像才点击“连接 DMA”。
4. 输出默认保存在程序旁 output\<日期>\<版本号>\ 文件夹。result.json 可重新打开；UN_UPDATE.md、offsets.generated.hpp、forum.txt 和 cmf_override.json 均归档在同一目录。
5. 资产提取：切换顶部“资产提取”页，选择本地 Overwatch 客户端目录与目标资产目录后点击“扫描差异”即可增量提取英雄头像、技能图标、C++ 脚手架与地图碰撞 .tri。若当日新版本暂未内置 CMF 密钥，先在“偏移分析”页导出/分析当日 PE，系统会自动生成并回填 cmf_override.json。
6. verify-package.ps1 只校验文件 SHA-256、运行库加载与离线命令行启动，不连接 DMA 硬件。

说明
- 字段“已定位”表示静态提取，并不代表三服现场读取或行为均已验证。
- 未支持的方法或字段会逐项说明；版本候选与手填版本不证明输入所属地区。
- 存在缺页的 PE 镜像会保留为局部候选（不补零升级）；命令行扫描保存结果后返回退出码 3 不等于崩溃。
- 连接 DMA 前请退出其他占用同一设备的程序；打开离线文件会释放本程序已有连接。
- 出现问题请提供：所选地区、游戏版本、出错步骤、完整错误文字、manifest.json，以及可提供时的 result.json。

Use
1. Extract the whole ZIP into a writable folder and launch UnleashedDumperV2.exe. Keep all accompanying files (including tools/asset-sync/, assets/, licenses/, and DLLs).
2. Offset Analysis: select CN, World, or Nexon and enter a version or retrieve latest candidates.
3. Open a PE dump or capture report.json and click Analyze. Connect DMA only for live acquisition or PE dumping.
4. Outputs are archived under output\<YYYYMMDD>\<version>\ beside the program. Open result.json to restore a previous run; UN_UPDATE.md, offsets.generated.hpp, forum.txt, and cmf_override.json are saved together.
5. Static Asset Sync: switch to the Assets tab, choose the local Overwatch client folder and target assets folder, and click Scan Diff to incrementally extract hero avatars, ability icons, C++ scaffolds, and map collision .tri meshes. For Day-0 client builds without a built-in CMF key, analyze or dump today's PE in Offsets to auto-generate and link cmf_override.json.
6. verify-package.ps1 checks SHA-256 hashes, native library loading, and offline CLI startup only. It does not connect to hardware.

Notes
- Located fields are static findings; live acquisition and gameplay behavior require independent verification per region.
- Unsupported items are listed explicitly. A selected or typed version does not prove the region of an input file.
- PE dumps with missing pages remain candidates rather than being zero-filled; CLI exit code 3 after saving such results is expected and not a crash.
- Close other programs using the same DMA device before connecting. Opening an offline file releases this program's existing device session.
- For issue reports, include region, game version, failing step, full error text, manifest.json, and result.json when available.
