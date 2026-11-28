#include "text.hpp"
#include <utility>

namespace ud {
std::string diagnostic_text(Language language, std::string value) {
    if(language == Language::Chinese) return value;
    static constexpr std::pair<std::string_view,std::string_view> translations[]{
        {"无法发起版本查询，可手动输入","Could not start version lookup; enter a version manually"},
        {"无法连接版本服务，可手动输入","Could not connect to the version service; enter a version manually"},
        {"无法建立版本请求，可手动输入","Could not create the version request; enter a version manually"},
        {"版本查询超时，可直接手动输入","Version lookup timed out; enter a version manually"},
        {"版本响应过大，可手动输入版本号","Version response was too large; enter a version manually"},
        {"版本表格式异常，可手动输入版本号","Invalid version table; enter a version manually"},
        {"版本表缺少版本列，可手动输入版本号","Version table has no version column; enter a version manually"},
        {"版本表行不完整，可手动输入版本号","Incomplete version-table row; enter a version manually"},
        {"线上版本号格式异常，可手动输入版本号","Invalid online version format; enter a version manually"},
        {"版本表中 ","Version table: "}, {" 有多条记录，可手动输入"," has multiple rows; enter a version manually"},
        {"无法打开文件：","Could not open file: "},
        {"文件大小超过读取范围","File exceeds the supported read size"},
        {"文件未完整读取","File was not completely read"},
        {"PE 文件头无效","Invalid PE header"}, {"当前支持 Windows x64 PE","A Windows x64 PE image is required"},
        {"请选择 x64 PE Dump、采集目录或保存的结果","Choose an x64 PE Dump, capture or saved result"},
        {"PE 节文件数据被截断：","Truncated PE section data: "},
        {"JSON 字段应为布尔值：","Expected a JSON boolean: "},
        {"JSON 字段应为数组：","Expected a JSON array: "},
        {"JSON 字段应为文本：","Expected a JSON string: "},
        {"JSON 整数格式错误","Invalid JSON integer"},
        {"JSON 整数超出范围或含有无效字符","JSON integer is out of range or contains invalid characters"},
        {"JSON 文件为空","JSON file is empty"}, {"JSON 根节点应为对象","Expected a JSON object"},
        {"结果的地区名称无效","Invalid region in saved result"},
        {"结果的 PE 身份无效","Invalid PE identity in saved result"},
        {"结果的代码覆盖范围无效","Invalid code coverage in saved result"},
        {"结果列表格式无效","Invalid lists in saved result"},
        {"结果字段名称无效或重复","Invalid or duplicate field name in saved result"},
        {"结果证据列表无效","Invalid evidence list in saved result"},
        {"结果解码名称无效","Invalid decode method name in saved result"},
        {"结果解码依赖列表无效","Invalid decode dependencies in saved result"},
        {"结果依赖名称无效","Invalid dependency name in saved result"},
        {"结果说明应为文本","Result notes must be strings"},
        {"导出文件未完整写入，请检查剩余空间","Export was incomplete; check available disk space"},
        {"无法新建导出文件：","Could not create export file: "},
        {"无法创建新的导出目录","Could not create a new export directory"},
        {"无法加载 DMA 运行库，请检查旁边的 vmm / leechcore / FTD3XX","Could not load DMA runtime; check the bundled vmm / leechcore / FTD3XX files"},
        {"另一个 V2 正在使用 DMA；关闭它的连接后重试","Another V2 instance is using DMA; disconnect it and retry"},
        {"DMA 初始化失败，请检查设备或先退出占用程序后重试","DMA initialization failed; check the device or close its other owner and retry"},
        {"未找到可读取的 Overwatch.exe，请确认目标正在运行","No readable Overwatch.exe found; check that the target is running"},
        {"找到多个 Overwatch.exe，请先保留一个目标","Multiple Overwatch.exe processes found; keep one target and retry"},
        {"无法定位 Overwatch.exe 模块","Could not locate the Overwatch.exe module"},
        {"当前只支持 x64 目标","Only x64 targets are supported"},
        {"目标 PE 文件头未完整读取，请重试","Target PE header read was incomplete; retry"},
        {"采集期间目标模块变化，本次结果未合并；请重新连接后扫描","Target module changed during capture; reconnect and scan again"},
        {"DMA 读取 ","DMA read "}, {"，代码覆盖 ",", code coverage "},
        {"代码定位通过；未进行游戏行为验证","Located in code; gameplay behavior not tested"},
        {"命中窗口完整；缺页或取消导致全局唯一性未确认","Matched complete instructions; global uniqueness is unconfirmed due to gaps or cancellation"},
        {"由本次两个字段的相对位置计算","Derived from the relative position of two extracted fields"},
        {"所依赖的字段尚未定位","Required fields were not located"},
        {"已取消；该项未完成","Cancelled; field was not completed"},
        {"当前字节中未找到该方法","Method not found in this input"},
        {"找到多个代码窗口，未选择其中一个","Multiple matching code windows; none was selected"},
        {"方法各代码段的相对位置不一致","Method code blocks have inconsistent relative positions"},
        {"依赖字段未完整定位，未输出旧公式","Dependencies are incomplete; previous formulas were not substituted"},
        {"按本次指令参数展开；静态方法，行为未验证","Expanded from the current instructions; gameplay behavior not tested"},
        {"打开已有 Dump，或连接 DMA 后开始扫描","Open a Dump, or connect DMA to begin"},
        {"候选已更新，选择本次使用的线路；手填版本已保留","Candidates updated; select a region. Manual versions were kept"},
        {"本线路提取方法待接入，输入信息已按版本保存","Extraction is not yet available for this region; input details were archived"},
        {"分析完成，已按版本保存到本地","Analysis complete; saved locally by region and version"},
        {"分析完成，未找到已支持的字段；结果已保存","Analysis complete; no supported fields found. Result saved"},
        {"已取消，保留部分结果","Cancelled; partial results retained"},
        {"分析完成，正在保存","Analysis complete; saving"},
        {"已打开保存结果","Saved result opened"},
        {"已选择输入，选择线路和版本后开始分析","Input selected; choose a region and version to begin"},
        {"获取 CN / World / Nexon 最新版本…","Fetching CN / World / Nexon versions…"},
        {"连接 DMA，读取目标文件头","Connecting DMA and reading the target header"},
        {"DMA 已连接，点击开始扫描","DMA connected; start analysis"},
        {"连接已取消","Connection cancelled"}, {"DMA 已断开","DMA disconnected"},
        {"断开 DMA","Disconnect DMA"}, {"开始分析","Start analysis"},
        {"正在取消，保留已取得的部分结果","Cancelling; collected results will be retained"},
        {"保存结果","Save result"}, {"打开输入","Open input"},
        {"已选择 ","Selected "}, {"，可修改版本后开始分析","; edit the version or start analysis"},
        {"已导出：","Exported: "}, {"读取 PE Dump","Reading PE Dump"},
        {"读取采集 ","Reading capture "}, {"定位 ","Locating "},
        {"扫描完成","Scan complete"},
        {"版本查询失败或超时，可直接手动输入","Version lookup failed or timed out; enter a version manually"},
        {"版本服务暂不可用，可直接手动输入","Version service unavailable; enter a version manually"},
        {"线上版本表没有 ","No version-table row for "}, {" 项，可直接手动输入","; enter a version manually"},
        {"JSON 缺少字段：","Missing JSON field: "}, {"JSON 无法解析：","Invalid JSON: "},
        {"这不是 V2 扫描结果；采集报告请作为扫描输入打开","Not a V2 result; open capture reports as scan input"},
        {"采集文件头与报告不匹配","Capture header does not match its report"},
        {"当前线路的提取方法尚未接入","Extraction for this region is not available yet"},
        {"记录偏移超出有效数据","Record offset is outside valid data"},
        {"代码字符串特征不唯一","Code string anchor is missing or ambiguous"},
        {"未找到语义骨架匹配","No semantic skeleton match was found"},
        {"语义骨架提取值不唯一","Semantic skeleton capture is ambiguous"},
        {"CALL 目标不存在","CALL target was not found"},
        {"构造函数中未找到 vtable LEA","No vtable LEA was found in the constructor"},
        {"语义骨架步骤无效","Invalid semantic skeleton steps"},
        {"交叉来源不一致或缺少次级证据，未回填旧值","Cross-source evidence conflicts or is missing; no previous value was reused"},
        {"交叉引用名称无效","Invalid corroboration field name"},
        {"未支持的契约占位字段","Unsupported contract placeholder"},
        {"数据区唯一字符串引用已定位；行为未验证","Unique data string reference located; behavior not tested"},
        {"已取消；字符串特征未完成","Cancelled; string anchor search is incomplete"},
        {"未找到数据字符串特征","Data string anchor was not found"},
        {"数据字符串特征不唯一","Data string anchor is ambiguous"},
        {"未找到指向数据字符串的记录引用","No record reference to the data string was found"},
        {"指向数据字符串的记录引用不唯一","Record reference to the data string is ambiguous"},
        {"输入不包含可执行节","Input has no executable sections"},
        {"可执行节没有有效字节","Executable sections contain no valid bytes"},
        {"代码覆盖不完整；局部命中不等于全局唯一","Code coverage is incomplete; local matches do not prove global uniqueness"},
        {"当前输入未匹配已支持的方法，未回填任何旧值","No supported methods matched; no previous values were substituted"},
        {"提取指令种类改变","Extraction instruction mnemonic changed"},
        {"提取操作数缺失或有歧义","Extraction operand is missing or ambiguous"},
        {"指令窗口未完整读取","Instruction window was not fully read"},
        {"指令无法解码","Instruction could not be decoded"},
        {"相对引用超出当前模块","Relative reference is outside the current module"},
        {"结构成员偏移为负","Structure member offset is negative"},
        {"规则的提取指令越界","Extraction instruction is outside the rule window"},
        {"替换表初始化指令改变","Lookup table initialization instruction changed"},
        {"替换表不是 4 位排列","Lookup table is not a 4-bit permutation"},
        {"各替换表初始化值不一致","Lookup table initialization values disagree"}
    };
    for(const auto& [from,to]:translations) {
        size_t at=0;
        while((at=value.find(from,at))!=std::string::npos) { value.replace(at,from.size(),to); at+=to.size(); }
    }
    // Preserve unrecognized user/profile text losslessly in English exports.
    // Known diagnostics are translated above; remaining CJK uses Unicode escapes.
    std::string escaped;
    static constexpr char digits[] = "0123456789ABCDEF";
    for (size_t index = 0; index < value.size();) {
        const auto first = static_cast<unsigned char>(value[index]);
        if ((first & 0xF0) == 0xE0 && index + 2 < value.size()) {
            const auto second = static_cast<unsigned char>(value[index + 1]), third = static_cast<unsigned char>(value[index + 2]);
            const auto code = ((first & 15u) << 12) | ((second & 63u) << 6) | (third & 63u);
            if ((second & 0xC0) == 0x80 && (third & 0xC0) == 0x80 && code >= 0x4E00 && code <= 0x9FFF) {
                escaped += "\\u";
                for (int shift = 12; shift >= 0; shift -= 4) escaped += digits[(code >> shift) & 15u];
                index += 3; continue;
            }
        }
        escaped += value[index++];
    }
    return escaped;
}
}
