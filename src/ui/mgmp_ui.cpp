#include "mgmp_ui.h"
#include "mgmp_menu_flow.h"
#include "mgmp_menu_skin.h"
#include "mgmp_menu_inspect.h"
#include "mgmp_item_text.h"
#include "mgmp_route_label.h"
#include "mgmp_gpak.h"
#include <cstdlib>

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <string>
#include <vector>

#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_opengl3.h"

#include "mgmp_config.h"
#if defined(MGMP_LOCAL_HOME_PROBE) && defined(MGMP_LIVE_CONTROL)
#include "mgmp_control.h"
#endif
#include "mgmp_build.h"
#include "mgmp_tuning.h"
#include "mgmp_log.h"
#include "mgmp_net.h"
#include "mgmp_steam.h"
#include "mgmp_session.h"
#include "mgmp_expedition.h"
#include "mgmp_continuity.h"
#include "mgmp_savefile.h"
#include "mgmp_lockstep.h"
#include "mgmp_battleid.h"   // kNoBattle
#include "mgmp_follow.h"
#include "mgmp_invsync.h"
#include "mgmp_combatlock.h"
#include "mgmp_leave.h"
#include "mgmp_house.h"

// Declared by imgui_impl_win32.h's owner rather than the header itself.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

typedef HDC(__stdcall* fn_wglGetCurrentDC)(void);

namespace mgmp {
namespace {

// --- state ------------------------------------------------------------------

struct UI {
    bool     enabled   = false;   // ui = 1 and the subclass installed
    bool     player_ui = false;
    bool     visible   = false; // diagnostics only
    unsigned captured_buttons = 0;
    bool     captured_keys[256]{};
    bool     ready     = false;   // ImGui context + backends alive
    bool     failed    = false;   // init tried and lost; do not retry every frame
    uint32_t toggle_vk = 0x70;

    HWND     hwnd      = nullptr;
    WNDPROC  prev_wndproc = nullptr;

    // The pane's own copy of the log. Fed from log_ring_fetch by cursor, so a
    // quiet frame copies nothing.
    std::deque<LogEntry> lines;
    uint32_t cursor  = 0;
    uint32_t dropped = 0;      // lines that fell out of the ring unseen

    // Filters.
    bool show_level[5] = { false, true, true, true, true };   // Trace off by default
    ImGuiTextFilter text_filter;
    // Tags seen so far, in first-seen order, and whether each is shown.
    std::vector<std::string> tags;
    std::vector<bool>        tag_on;
    bool autoscroll = true;

    float font_scale = 1.0f;
    bool show_log = false;
    bool chinese = false, chinese_font = false;

    // Seeded from mgmp.json at ui_init, so the fields already hold whatever the
    // launch was configured for and a reconnect is one click.
    char addr[64] = "127.0.0.1";
    int  port     = 27600;

    // Reused every frame so the filtered pass allocates nothing after warm-up.
    std::vector<uint32_t> filtered;

    // Centre the node list on the marker: once automatically when the map first
    // appears, and again whenever the button is pressed. A 100-node map is
    // otherwise a hunt for the one row that matters.
    bool     scroll_to_marker = true;
    uint32_t last_node_count  = 0;
};

UI g;

const Config& cfg() { return config(); }
const char* tr(const char* en, const char* zh) { return g.chinese ? zh : en; }

// Show common actionable errors in the panel language. The original error
// remains available in Diagnostics and in the trace. Unknown errors pass through.
const char* problem(const char* text) {
    if (!g.chinese || !text) return text;
    static constexpr struct { const char* key; const char* message; } translations[] = {
        {"Original Steam accounts", "请用原来的双方账号、主客角色、连接方式和游戏版本继续。"},
        {"Resume requires", "请开启独立带猫和原生冒险箱，用原角色和原连接方式重连。"},
        {"Adventure journal changed", "等待重连时联机记录发生变化。请关闭另一实例，重新选档。"},
        {"Suspended adventure handshake", "双方断点核对失败。请确认选择了同一局和相同版本。"},
        {"Could not send co-op checkpoint", "断点发送失败。请重新选择原存档并连接队友。"},
        {"Invalid joint checkpoint", "断点中的存档或队伍信息不完整，已停止继续。"},
        {"Invalid checkpoint", "收到的断点信息不完整，已停止加载。"},
        {"Checkpoint transfer interrupted", "传输断点时连接中断，请双方从原存档重连。"},
        {"Checkpoint sequence", "双方断点编号不一致。重连后会检查最近的共同断点。"},
        {"Checkpoint changed before", "投票期间存档或断点发生变化。已停止读档，请检查本地文件。"},
        {"Cannot stage the pre-battle", "无法创建战斗开始前的临时副本。请检查磁盘空间或文件占用。"},
        {"Cannot stage the verified resume", "无法创建续玩副本。请检查存档目录、可用空间和文件占用。"},
        {"Could not close the verified", "双方已结算，暂未解锁。请重新选档核对写档记录。"},
        {"Could not verify both", "无法核实双方写档记录，暂不解锁。"},
        {"Cannot abandon", "存档有变化或已开始结算，无法直接放弃。"},
        {"Missing a confirmed settlement", "返程记录不完整，已阻止回到冒险阶段。"},
        {"Cannot re-read the final", "无法读取已保存的返程记录。请保留本机和队友的备份。"},
        {"No commit for a prepared", "等待双方执行读档超时。请重新选择存档并重连。"},
        {"Battle changed during", "投票期间战斗已变化，请从最近的共同断点重连。"},
        {"Reloaded node", "重载后节点或种子发生变化，已停止进入。"},
        {"Map node type or seed", "双方地图节点或随机种子不一致，已停止进入。"},
        {"Map receipt mismatch", "两边加载的地图断点不同，已停止进入。"},
        {"Left before settlement", "离开时尚未完成结算。请重新选择同一存档继续。"},
        {"Both players must choose", "请双方先选择同一场未完成的冒险。"},
        {"Box changed before departure", "确认后猫咪或装备有变动。请从原存档重新组队。"},
        {"House changed before private prep", "整备前住宅记录有变动，或无法载入副本。请重新选档。"},
        {"Cannot verify departure gear", "出发装备与本机库存不符，或同一件物品被重复使用。已中止合队，原档保留。"},
        {"Quest items cannot depart", "任务物品不能带入共同冒险。请重新整备，原档保留。"},
        {"Original slot differs", "本地存档已变化，不会覆盖。"},
        {"Local slot differs", "本地存档与出发或已确认结算记录不同，不会覆盖。"},
        {"No verified map", "本地已无完整地图断点，未打开原档。"},
        {"Missing or damaged local", "本地断点缺失或损坏，已停止加载。"},
        {"No common verified", "未找到两边都完整的断点，已保留原档。"},
        {"Partner cannot prove", "对方未通过原冒险身份校验，请核对账号与存档。"},
        {"Different settlement", "双方轮选记录冲突，已停止结算。"},
        {"Partner disconnected", "队友已断开，请用原来的槽位重连。"},
        {"Disconnected or out of sync", "联机中断或失步，请重连并选择原槽位。"},
        {"Partner cancelled", "对方已离开或中止本局。"},
        {"Cannot verify the local adventure journal", "联机记录写入或校验失败。请检查磁盘空间及存档是否被占用。"},
        {"Checkpoint timed out", "等待双方断点校验超时，请重连。"},
        {"Map node or full RNG", "节点或随机种子不一致，已停止进入。"},
        {"Invalid room code", "房间码无效，请核对全部 24 个字符。"},
        {"system clock incorrect", "房间码已过期或系统时间不准。请核对时间后重新建房。"},
        {"Room expired", "房间已过期，请重新创建。"},
        {"Room closed", "房间已关闭或房间码过期。"},
        {"Room or request list full", "房间或申请列表已满。"},
        {"host declined", "房主拒绝了这次申请。"},
        {"join your own room", "不能加入自己创建的房间。"},
        {"Room request expired", "申请已过期或 Steam 暂时不可用。"},
        {"Steam timed out", "Steam 连接超时，请双方重新连接。"},
        {"Steam friend disconnected", "对方已断开 Steam 联机。"},
        {"Steam friend unavailable", "Steam 好友不可用，请刷新好友列表。"},
        {"Steam unavailable", "请登录 Steam 后刷新。"},
        {"Steam API not loaded", "请先启动 Steam，再通过模组加载器启动游戏。"},
        {"Missing Steam API", "缺少 Steam 接口，请检查游戏版本和安装文件。"},
        {"opposite Steam roles", "双方选了同一个角色。先断开联机，再让一人点「作为房主」，另一人点「加入好友」。"},
        {"Could not contact the Steam room", "未能向房主发送申请。请双方断开联机，由房主重新建房并分享新码。"},
        {"Steam connection failed", "Steam 连接失败。请双方先断开联机，然后一人作为房主，另一人加入。"},
        {"Steam connection lost", "Steam 连接中断。请双方回到主菜单重新组队。"},
        {"Run mgmp_preflight", "请退出游戏，运行 mgmp_preflight 生成独立测试副本。"},
        {"same Own cats", "双方的「独立带猫」设置不同。请统一设置后重连。"},
        {"Required save hooks unavailable", "存档读写所需的游戏接口未就绪。请检查游戏版本后重启。"},
        {"Host handshake timed out", "等待房主核验超时，请检查两端模组版本。"},
        {"Unverified house checkpoint", "临时住宅存档未通过队伍校验。"},
        {"Own cats requires UI", "独立带猫需要启用面板、跟随房主和自动控制。"},
        {"requires a fresh session", "独立带猫需要双方重新联机。"},
        {"different Mewgenics build", "双方游戏版本不同。"},
        {"different resources.gpak", "双方游戏资源包不同。"},
        {"this build speaks", "协议版本不匹配，请双方使用同一份模组。"},
        {"session is full", "房间已满。"},
        {"Empty slot.", "空槽位"},
        {"Select your own save and connect", "先选自己的存档，回到住宅后再联机。冒险箱内最多保留两只猫。"},
        {"Local save is busy", "存档仍在保存，请稍后在住宅重试。"},
        {"Choose a native campaign", "请选择本机战役存档。"},
        {"Could not identify the local account", "无法核对本机账号或存档槽位。"},
        {"Own cats requires Windows SQLite", "独立带猫需要 Windows SQLite 3.37 或更高版本。"},
        {"outside an adventure", "未在家，请先单机完成冒险。"},
        {"Choose an existing", "请选已有存档，且猫咪已经回家、没有正在进行的冒险。"},
        {"Need two adult", "至少需要两只成年且未退役的猫，成年流浪猫也可以。"},
        {"Cannot verify checkpoint backup", "本次检查点备份未通过校验，未写入结算。"},
        {"Wait for two cats", "请等双方各放入两只猫，再点击游戏里的出发按钮。"},
        {"Cannot identify original gear", "无法核对旧物品归属，已停止结算并保留原档。"},
        {"Cat is not eligible", "无法核对这只猫的出发资格。请选择本家满 2 岁且未退役的猫，成年流浪猫也可以。"},
        {"Select the same starting route", "起始路线不一致，已保留原档。请重连后双方选相同的路线。"},
        {"Chosen chapter differs", "实际章节与双方约定不同，已保留原档。请回主菜单重新组队。"},
        {"Route selection cancelled", "已取消共同选路，保留原档。请回主菜单重新组队。"},
        {"Invalid route agreement", "双方选路信息不一致，已保留原档。请回主菜单重新组队。"},
        {"Route agreement timed out", "共同选路确认超时，已保留原档。请回主菜单重新组队。"},
        {"Cannot open private prep", "无法打开原版整备界面，已保留原档。请回主菜单重新组队。"},
        {"Private launch timed out", "两人整备或载入地图超时，已保留原档。"},
        {"Unsupported private start", "未识别双猫出发记录，已保留原档。请保留双方日志。"},
        {"Private map is not at", "未确认双方都在首章起点，已停止合队并保留原档。"},
        {"Preparation cancelled", "已取消整备，原档保留。请回主菜单重连。"},
        {"Invalid box or loadout", "猫箱或整备数据不匹配，已停止冒险。"},
        {"Slot changed", "存档已变化，请重新选择。"},
        {"Slot busy", "存档被占用、存在硬链接或数据库日志未清理。请检查存档后重试。"},
        {"Local slot changed", "出发后原档发生了变化，已停止写入。"},
        {"Could not verify the local backup", "备份校验失败，未写入原档。"},
        {"Could not replace the slot", "替换存档失败，请检查备份和文件占用后重试。"},
        {"Cannot reopen home", "暂时无法返回住宅。请回主菜单后重新选档。"},
        {"Unsupported or damaged", "存档格式不支持或文件损坏，已保留原档。"},
        {"Unrecognized inventory", "物品格式或分配结果异常，已保留原档。"},
        {"Equipment draft mismatch", "双方的装备分配记录不一致，已保留原档。"},
        {"Settlement verification failed", "结算副本与分配清单不符，已停止写入。"},
        {"The four departing cats", "出发队伍与锁定的四只猫不一致。"},
        {"Cat identity or party", "猫的身份或队伍与记录不匹配。"},
        {"Adventure failed", "冒险失败，本次不结算。"},
        {"Partner cancelled", "队友已取消本次冒险。"},
        {"Disconnected after saving locally", "联机已断开。本地已保存，备份在对应存档旁的 mgmp_backups 目录。"},
        {"Partner disconnected. Original preserved. Start", "队友已断开联机。原档已保留，请重新组队。"},
        {"Partner disconnected", "队友已断开联机。"},
        {"Host left the run", "房主已离开冒险。"},
        {"Day advanced before departure", "出发前跳过了一天，请重新组队。"},
        {"Guest offered an invalid", "客机选择的猫未通过核验。"},
        {"Missing expedition checkpoint", "缺少冒险存档。"},
        {"Unexpected expedition message", "收到不匹配的冒险信息或存档。"},
        {"Timed out waiting for the same checkpoint", "等待同步存档超时。"},
        {"Return summary mismatch", "两端返程奖励摘要不同，本局未写入。请保留双方日志。"},
        {"Conflicting return checkpoint", "收到不同的返程检查点，原档保留。"},
        {"Decision delivery timed out", "队友未收到分配决定，本机未写入。请保留双方日志。"},
        {"Selection delivery timed out", "选猫消息未获房主确认，原档已保留。请回主菜单重新连接。"},
        {"Selection timed out", "等待组队超过 10 分钟，原档已保留。请回主菜单重新连接。"},
        {"Selection acknowledgement mismatch", "房主收到的猫咪与本机不一致，原档已保留。"},
        {"Could not send the checkpoint", "未能发送冒险存档。"},
        {"Could not queue the temporary checkpoint", "未能暂存新的联机存档。"},
        {"Return before loading the party", "队伍尚未加载就已返程，已中止本次结算。"},
        {"Could not stage the temporary home", "未能保存临时住宅。"},
        {"Expedition transfer failed", "冒险存档传输失败。"},
        {"Could not stage the result", "未能准备结算文件，原档和备份均保留。"},
        {"Temporary copy changed", "临时存档在加载前被改动，已取消载入。"},
        {"Saved locally, but", "本地已保存，未能通知队友。"},
    };
    for (const auto& item : translations)
        if (std::strstr(text,item.key)) return item.message;
    return text;
}

// --- colours ----------------------------------------------------------------
//
// The five the user reads by shape before they read the words: gray is volume,
// white is the normal run, green is something agreeing or completing, yellow is
// odd-but-continuing, red is a halt or a feature switching itself off.

ImVec4 level_colour(LogLevel lv) {
    switch (lv) {
        case LogLevel::Trace: return ImVec4(0.50f, 0.50f, 0.52f, 1.0f);
        case LogLevel::Good:  return ImVec4(0.40f, 0.85f, 0.45f, 1.0f);
        case LogLevel::Warn:  return ImVec4(0.95f, 0.80f, 0.25f, 1.0f);
        case LogLevel::Error: return ImVec4(1.00f, 0.35f, 0.35f, 1.0f);
        case LogLevel::Info:
        default:              return ImVec4(0.88f, 0.88f, 0.90f, 1.0f);
    }
}

const char* level_name(LogLevel lv) {
    switch (lv) {
        case LogLevel::Trace: return "trace";
        case LogLevel::Good:  return "good";
        case LogLevel::Warn:  return "warn";
        case LogLevel::Error: return "error";
        default:              return "info";
    }
}

// A stable colour per tag, so LOCKSTEP and SAVEFILE are told apart at a glance
// in an interleaved log. Hashed rather than tabled: there are 24 tags today and
// a table would need editing every time one is added, which is exactly the kind
// of maintenance that silently stops happening.
ImVec4 tag_colour(const char* tag) {
    static const ImVec4 kPalette[] = {
        ImVec4(0.45f, 0.72f, 1.00f, 1.0f),  ImVec4(0.98f, 0.62f, 0.40f, 1.0f),
        ImVec4(0.60f, 0.85f, 0.60f, 1.0f),  ImVec4(0.85f, 0.60f, 0.95f, 1.0f),
        ImVec4(0.40f, 0.85f, 0.85f, 1.0f),  ImVec4(0.95f, 0.80f, 0.50f, 1.0f),
        ImVec4(0.75f, 0.75f, 0.45f, 1.0f),  ImVec4(0.55f, 0.65f, 0.95f, 1.0f),
        ImVec4(0.95f, 0.55f, 0.65f, 1.0f),  ImVec4(0.50f, 0.90f, 0.70f, 1.0f),
    };
    uint32_t h = 2166136261u;                       // FNV-1a
    for (const char* p = tag; *p; ++p) { h ^= (uint8_t)*p; h *= 16777619u; }
    return kPalette[h % (sizeof(kPalette) / sizeof(kPalette[0]))];
}

// --- pulling the ring -------------------------------------------------------

void note_tag(const char* tag) {
    if (!tag[0]) return;
    for (const auto& t : g.tags) if (t == tag) return;
    g.tags.emplace_back(tag);
    g.tag_on.push_back(true);
}

bool tag_shown(const char* tag) {
    if (!tag[0]) return true;   // banner lines have no tag and are always shown
    for (size_t i = 0; i < g.tags.size(); ++i)
        if (g.tags[i] == tag) return g.tag_on[i];
    return true;
}

void pump_log() {
    LogEntry batch[256];
    uint32_t dropped = 0;
    for (;;) {
        uint32_t n = log_ring_fetch(g.cursor, batch, 256, &dropped);
        g.dropped += dropped;
        for (uint32_t i = 0; i < n; ++i) {
            note_tag(batch[i].tag);
            g.lines.push_back(batch[i]);
        }
        if (n < 256) break;   // drained
    }
    while (g.lines.size() > tune::kUiLogLines) g.lines.pop_front();
}

// --- the log window ---------------------------------------------------------

void draw_log() {
    const auto screen = ImGui::GetIO().DisplaySize;
    const float x = screen.x >= 1000 ? 594.0f : 30.0f;
    ImGui::SetNextWindowSize(ImVec2((std::min)(980.0f, screen.x-x-20),
                                   (std::min)(460.0f, screen.y-40)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(x, 20), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("mgmp -- log",&g.show_log)) { ImGui::End(); return; }

    // Severity row. Each checkbox is drawn in its own colour, so the legend and
    // the control are the same widget.
    for (int i = 0; i < 5; ++i) {
        if (i) ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, level_colour((LogLevel)i));
        ImGui::Checkbox(level_name((LogLevel)i), &g.show_level[i]);
        ImGui::PopStyleColor();
    }

    ImGui::SameLine();
    ImGui::Checkbox("autoscroll", &g.autoscroll);
    ImGui::SameLine();
    if (ImGui::Button("clear view")) g.lines.clear();
    ImGui::SameLine();
    ImGui::TextDisabled("(the file keeps everything)");

    g.text_filter.Draw("filter", 240.0f);

    if (ImGui::TreeNode("tags")) {
        for (size_t i = 0; i < g.tags.size(); ++i) {
            if (i && (i % 6)) ImGui::SameLine();
            bool on = g.tag_on[i];
            ImGui::PushStyleColor(ImGuiCol_Text, tag_colour(g.tags[i].c_str()));
            if (ImGui::Checkbox(g.tags[i].c_str(), &on)) g.tag_on[i] = on;
            ImGui::PopStyleColor();
        }
        ImGui::NewLine();
        if (ImGui::SmallButton("all"))  for (size_t i = 0; i < g.tag_on.size(); ++i) g.tag_on[i] = true;
        ImGui::SameLine();
        if (ImGui::SmallButton("none")) for (size_t i = 0; i < g.tag_on.size(); ++i) g.tag_on[i] = false;
        ImGui::TreePop();
    }

    if (g.dropped) {
        ImGui::PushStyleColor(ImGuiCol_Text, level_colour(LogLevel::Warn));
        ImGui::Text("%u line(s) were written faster than this pane read them and "
                    "fell out of the ring", g.dropped);
        ImGui::PopStyleColor();
    }

    ImGui::Separator();

    // Rebuilt every frame rather than cached against a filter signature: the
    // predicate is three comparisons over at most ui_log_lines entries, and a
    // cache whose invalidation is wrong shows stale lines during a desync,
    // which is precisely when the pane has to be trusted.
    g.filtered.clear();
    for (uint32_t i = 0; i < (uint32_t)g.lines.size(); ++i) {
        const LogEntry& e = g.lines[i];
        if (!g.show_level[(int)e.level]) continue;
        if (!tag_shown(e.tag)) continue;
        if (g.text_filter.IsActive() &&
            !g.text_filter.PassFilter(e.text) && !g.text_filter.PassFilter(e.tag))
            continue;
        g.filtered.push_back(i);
    }

    ImGui::BeginChild("scroll", ImVec2(0, 0), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4, 1));

    ImGuiListClipper clipper;
    clipper.Begin((int)g.filtered.size());
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const LogEntry& e = g.lines[g.filtered[row]];

            ImGui::TextDisabled("%06u", e.seq);
            ImGui::SameLine();
            ImGui::TextDisabled("%04u", e.turn);
            ImGui::SameLine();

            ImGui::PushStyleColor(ImGuiCol_Text, tag_colour(e.tag));
            ImGui::Text("%-9s", e.tag);
            ImGui::PopStyleColor();
            ImGui::SameLine();

            ImGui::PushStyleColor(ImGuiCol_Text, level_colour(e.level));
            ImGui::TextUnformatted(e.text);
            ImGui::PopStyleColor();
        }
    }
    clipper.End();

    ImGui::PopStyleVar();
    if (g.autoscroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
        ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();

    ImGui::End();
}

// --- the session window -----------------------------------------------------

const char* state_name(NetState s) {
    switch (s) {
        case NetState::Idle:       return tr("Offline","未连接");
        case NetState::Listening:  return tr("Listening","等待加入");
        case NetState::Connecting: return tr("Connecting","连接中");
        case NetState::Connected:  return tr("Checking versions","核验版本中");
        case NetState::Ready:      return tr("Ready","已就绪");
        case NetState::Failed:     return tr("Failed","连接失败");
        case NetState::Closed:     return tr("Closed","连接已关闭");
    }
    return "?";
}

ImVec4 state_colour(NetState s) {
    switch (s) {
        case NetState::Ready:                             return level_colour(LogLevel::Good);
        case NetState::Failed:  case NetState::Closed:    return level_colour(LogLevel::Error);
        case NetState::Idle:                              return level_colour(LogLevel::Trace);
        default:                                          return level_colour(LogLevel::Warn);
    }
}

void row(const char* label, const char* fmt, ...) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextDisabled("%s", label);
    ImGui::TableSetColumnIndex(1);
    va_list ap;
    va_start(ap, fmt);
    ImGui::TextV(fmt, ap);
    va_end(ap);
}

// The map, and a button to enter any node on it.
//
// This EDITS THE RUN, which nothing else on this panel does, and it is here
// under protest: the reason it exists is that a run can end up standing at a
// node it has already entered but not resolved, unable to go in and unable to
// move on. Re-entering that node is the way out.
//
// Host only -- entering a node is a run decision. It goes through the ordinary
// EnterNode hook, so it publishes ENTERNODE and the client follows exactly as
// if the node had been clicked; and it is applied at the tail of
// MapScreen::update, the site the game's own UI callback uses.
void draw_nodes() {
    if (net_role() == NetRole::Client) return;   // the host owns the run

    const uint32_t count = follow_node_count();
    if (!ImGui::CollapsingHeader("map nodes")) return;

    if (!count) {
        ImGui::TextDisabled("no map screen yet -- the nodes appear once the run "
                            "is on the map");
        return;
    }

    // Three different answers to "which node", and they disagree in exactly the
    // situation the panel exists for.
    //
    //   marker    where the cats are STANDING -- read live from the game, so it
    //             is right for a run that was just loaded from disk
    //   selected  what is highlighted on the map
    //   entered   what this module watched somebody enter THIS SESSION, which
    //             is nothing at all after a reload
    uint32_t marker = 0, selected = 0, entered = 0;
    const bool have_marker   = follow_marker_node(marker);
    const bool have_selected = follow_selected_node(selected);
    const bool have_entered  = follow_current_node(entered);

    // A new map (different node count) re-arms the auto-centre.
    if (count != g.last_node_count) {
        g.last_node_count  = count;
        g.scroll_to_marker = true;
    }

    if (have_marker) {
        ImGui::TextColored(level_colour(LogLevel::Good),
                           "cats are standing at node %u of %u", marker, count);
        ImGui::SameLine();
        if (ImGui::SmallButton("scroll to")) g.scroll_to_marker = true;
    }
    if (!have_marker)
        ImGui::TextDisabled("marker node unknown (map not up, or the offset drifted)");

    if (have_selected && (!have_marker || selected != marker))
        ImGui::Text("selected: node %u", selected);
    if (have_entered && (!have_marker || entered != marker))
        ImGui::TextDisabled("last entered this session: node %u", entered);

    ImGui::TextColored(level_colour(LogLevel::Warn),
                       "entering a node from here is not a move the player made");

    if (!follow_on_map()) {
        ImGui::TextColored(level_colour(LogLevel::Trace),
                           "the map is not ticking -- a node is in progress; "
                           "finish it before jumping");
    }

    ImGui::BeginChild("nodes", ImVec2(0, 200), ImGuiChildFlags_Borders);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t    type = 0;
        uint64_t    seed = 0;
        const char* name = "?";
        if (!follow_node_info(i, type, seed, &name)) continue;

        ImGui::PushID((int)i);
        if (ImGui::SmallButton("enter")) {
            follow_request_jump(i);
            log_line_lvl(LogLevel::Warn, "UI",
                         "panel requested a jump to node %u (%s)", i, name);
        }
        ImGui::SameLine();

        // The marker wins the colour: it is the one that answers "where am I".
        const bool is_marker   = have_marker   && i == marker;
        const bool is_selected = have_selected && i == selected;
        const bool is_entered  = have_entered  && i == entered;

        char mark[40] = {};
        if (is_marker)   strcat_s(mark, "  <== CATS ARE HERE");
        if (is_selected) strcat_s(mark, is_marker ? " (selected)" : "  <- selected");
        if (is_entered && !is_marker) strcat_s(mark, "  (entered)");

        const ImVec4 col = is_marker   ? level_colour(LogLevel::Good)
                         : is_selected ? level_colour(LogLevel::Warn)
                                       : level_colour(LogLevel::Info);
        ImGui::TextColored(col, "%3u  %-16s %016llx%s", i, name,
                           (unsigned long long)seed, mark);
        if (is_marker && g.scroll_to_marker) {
            ImGui::SetScrollHereY(0.5f);
            g.scroll_to_marker = false;
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

// Compatibility UI for a session established before choosing a slot.
void draw_slots(const SaveSlotPanel& panel, int selected) {
    ImGui::TextUnformatted(cfg().test_copy ? tr("Lab copy only","仅测试副本") : tr("Local saves","本机存档"));
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Refresh slots","刷新存档"))) savefile_refresh_slots();
    for (uint32_t i = 0; i < panel.count; ++i) {
        const auto& slot = panel.slots[i];
        char label[64];
        if (cfg().test_copy) strcpy_s(label,tr("Lab save","测试存档"));
        else sprintf_s(label, tr("Slot %u","存档 %u"), i + 1);
        ImGui::PushID(int(i));
        ImGui::BeginDisabled(slot.issue != nullptr);
        if (ImGui::Button(label)) savefile_request_slot(i);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (slot.issue) {
            ImGui::PushStyleColor(ImGuiCol_Text,ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s",problem(slot.issue));
            ImGui::PopStyleColor();
        } else {
            ImGui::Text(tr("Day %lld   %u eligible cats","第 %lld 天   可选 %u 只猫"),
                        (long long)slot.day,slot.eligible);
            if (int(i) == selected) {
                ImGui::SameLine();
                ImGui::TextColored(level_colour(LogLevel::Good),"%s",tr("Selected","已选择"));
            }
        }
        ImGui::PopID();
    }
}

const ItemText& item_text() {
    static const auto catalog=[] {
        ItemText result;
        GpakReader archive;
        auto read=[&](const std::string& name) {return archive.text(name);};
        result.load(read);
        menu::index_route_names(result,read);
        result.definitions(read("data/classes/classes.gon"),true);
        result.definitions(read("data/classes/advanced_classes.gon"),true);
        log_line("UI","catalog loaded keys=%zu definitions=%zu routes=%zu",result.text.size(),result.keys.size(),
                 result.route_areas.size());
        return result;
    }();
    return catalog;
}
std::string item_label(const std::string& name) {
    return item_text().lookup(name,false,g.chinese);
}
std::string item_list(const std::vector<std::string>& names) {
    std::string s;
    for (const auto& n:names) {
        if (!s.empty()) s+=" / ";
        s+=item_label(n);
    }
    return s.empty()?tr("Empty","空"):s;
}
std::string loot_label(const expedition::Item& item) {
    std::string text = item_label(item.name);
    int32_t uses = -1;
    if (item.bytes.size() >= 18) {
        std::memcpy(&uses,item.bytes.data()+item.bytes.size()-18,4);
        if (uses >= 0) text += tr("   Uses ","   次数 ") + std::to_string(uses);
        if (item.bytes.back()) text += tr("   Condition ","   状态 ") + std::to_string(item.bytes.back());
    }
    return text;
}

void draw_loot(const expedition::Trip& t) {
    using namespace expedition;
    const auto& r = t.result();
    auto player = [&](int owner) {
        if (owner==0) return t.guest()?tr("Host","房主"):tr("Host (you)","房主（我）");
        return t.guest()?tr("Guest (you)","客机（我）"):tr("Guest","客机");
    };
    if (!r.worn.empty()) {
        ImGui::SeparatorText(tr("Gear by wearer","随猫带回的装备"));
        for (const auto& award : r.worn) {
            ImGui::TextWrapped("%s  /  %s    %s",player(award.cat/2),
                t.party().cats[award.cat].name.c_str(),loot_label(award.item).c_str());
        }
    }
    if (!r.choices.empty()) {
        ImGui::SeparatorText(tr("Loot draft","轮流选取"));
        if (t.drafting()) {
            ImGui::TextColored(level_colour(t.my_turn()?LogLevel::Good:LogLevel::Trace),
                tr("Pick %u of %u   /   %s","第 %u 件，共 %u 件    /    %s"),
                unsigned(t.picked()+1),unsigned(r.choices.size()),
                t.my_turn()?tr("Your turn","轮到你选"):tr("Partner's turn","等待队友选取"));
            ImGui::TextWrapped("%s",tr("Guest picks first. Each pick is final.",
                                       "客机先选，每次一件。选定后不能撤回。"));
            if (awaiting_delivery())
                ImGui::TextWrapped("%s",tr("Waiting for pick receipt.","正在等待队友收到上次选取结果。"));
        }
        const float height = (std::min)(ImGui::GetMainViewport()->WorkSize.y*.36f,
            (ImGui::GetFrameHeightWithSpacing()+ImGui::GetTextLineHeightWithSpacing()*2) *
            float((std::min)(size_t(4),r.choices.size()))+18);
        if (ImGui::BeginChild("loot",ImVec2(0,height),ImGuiChildFlags_Borders)) {
            for (size_t i=0; i<r.choices.size(); ++i) {
                const auto& c = r.choices[i];
                ImGui::PushID(int(i));
                if (c.owner == -1) {
                    ImGui::BeginDisabled(!t.my_turn() || awaiting_delivery());
                    if (ImGui::SmallButton(tr("Pick","选取"))) request_pick(uint32_t(i));
                    ImGui::EndDisabled();
                } else ImGui::TextColored(level_colour(c.owner==int(t.guest())?
                               LogLevel::Good:LogLevel::Trace),"%s",player(c.owner));
                ImGui::SameLine();
                ImGui::TextWrapped("#%u  %s",unsigned(i+1),loot_label(c.item).c_str());
                const auto desc=item_text().lookup(c.item.name,true,g.chinese);
                ImGui::Indent(12.f);
                ImGui::PushStyleColor(ImGuiCol_Text,ImVec4(.74f,.84f,.86f,1));
                ImGui::TextWrapped("%s",desc.empty()?tr("No description available.","本机没有这件物品的说明"):desc.c_str());
                ImGui::PopStyleColor();
                ImGui::Unindent(12.f);
                if (i+1<r.choices.size()) ImGui::Separator();
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
    }
    if (t.drafting()) return;
    if (r.choices.empty() && r.worn.empty())
        ImGui::TextDisabled("%s",tr("No new equipment to divide.","本次没有可分配的新装备。"));
    if (!r.stored.empty() || !r.overflow.empty()) {
        ImGui::SeparatorText(tr("Your inventory","我的物品去向"));
        for (const auto& item : r.stored)
            ImGui::TextWrapped(tr("Storage   %s","仓库    %s"),loot_label(item).c_str());
        if (!r.overflow.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text,level_colour(LogLevel::Warn));
            ImGui::TextWrapped("%s",tr("Storage full. Rescue these from trash before ending the day.",
                                       "仓库空间不足。以下物品进入垃圾箱，请在结束当天前取出。"));
            for (const auto& item : r.overflow) ImGui::TextWrapped("  %s",loot_label(item).c_str());
            ImGui::PopStyleColor();
        }
    }
    if (t.stage()!=Stage::Review || ready_to_write()) return;
    if (awaiting_delivery()) {
        ImGui::TextWrapped("%s",tr("Waiting for delivery confirmation. Stay connected.",
                                  "正在等队友收到分配结果，请保持连接。"));
        return;
    }
    if (!t.approved()) {
        if (t.remote_approved()) ImGui::TextDisabled("%s",tr("Partner approved.","队友已确认。"));
        if (ImGui::Button(tr("Approve split","确认分配方案"))) request_approval();
        ImGui::TextWrapped("%s",tr("Both players must approve before either can save.",
                                    "双方确认分配后，才能各自备份并写入存档。"));
    } else ImGui::TextDisabled("%s",tr("Waiting for approval from your partner.","已确认，正在等队友确认。"));
}

void draw_rewards(const expedition::Trip& t) {
    using namespace expedition;
    const auto stage=t.stage();
    if (stage == Stage::Review || stage == Stage::Applied) {
        const auto& r = t.result();
        ImGui::TextColored(level_colour(LogLevel::Good), tr("Your share   +%u gold   +%u food","你的奖励    金币 +%u    食物 +%u"),
                           r.gold, r.food);
        if (!r.permanent.milestones.empty() && ImGui::TreeNode("milestones",tr("Joint milestones (%zu)","共同冒险节点（%zu 项）"),r.permanent.milestones.size())) {
            for (const auto& item:r.permanent.milestones) {
                const bool clear=item.compare(0,6,"clear ")==0;
                ImGui::BulletText("%s  %s",clear?tr("Cleared","通关"):tr("Visited","到达"),item.c_str()+6);
            }
            ImGui::TreePop();
        }
        if (!r.permanent.entries.empty() && ImGui::TreeNode("progress",tr("Your local progress (%zu)","本地永久进度（%zu 项）"),r.permanent.entries.size())) {
            for (const auto& item:r.permanent.entries) ImGui::BulletText("%s",item.c_str());
            ImGui::TreePop();
        }
        if (r.permanent.partial)
            ImGui::TextWrapped("%s",tr("Some goals could not be verified. Personal quests and dialogue stay local.",
                "部分节点没有可靠的达成记录。个人任务和对话保留本地进度。"));
        for (int i=0; i<2; ++i) {
            const auto key = t.selected()[i].key;
            const auto& before = t.party().cats[(t.guest()?2:0)+i];
            const auto& after = r.returned[i];
            if (!r.survivor[i])
                ImGui::TextWrapped("#%llu  %s    %s",key,before.name.c_str(),tr("Keep original","保留原猫"));
            else {
                ImGui::TextWrapped("#%llu  %s    %s    %s",key,before.name.c_str(),
                    tr("Returned with growth","带回成长"),after.retired()?tr("(retired)","（已退役）"):"");
                ImGui::TextWrapped("    %s Lv.%u  ->  %s Lv.%u",before.job.c_str(),before.level,
                                   after.job.c_str(),after.level);
            }
        }
        draw_loot(t);
        if (stage == Stage::Applied) {
            ImGui::TextWrapped(tr("Backup  %s","备份  %s"), t.backup().filename().u8string().c_str());
            if (session_native_box() && t.remote_applied() && !awaiting_delivery()) {
                if (continuity::reviewing_from_menu()) {
                    if (ImGui::Button(tr("Finish and unlock this slot","完成结算并解锁存档"))) back_home();
                    ImGui::TextWrapped("%s",tr("Both players must click. Then select your slot to enter your home.",
                        "双方都点击后结束联机。重新选择自己的存档即可进入住宅。"));
                } else {
                    if (ImGui::Button(tr("Ready to return home","返回自己的住宅"))) back_home();
                    ImGui::TextWrapped("%s",tr("Both players must click to return.","双方都点击后返回各自住宅，可继续下一次冒险。"));
                }
                return;
            }
            if (session_native_box() && t.remote_applied() && awaiting_delivery()) {
                ImGui::TextWrapped("%s",tr("Waiting for your partner to acknowledge your save. Stay connected.",
                    "双方均已写档，正在等待队友确认收到本机回执，请保持连接。"));
                return;
            }
            ImGui::TextWrapped("%s", t.remote_applied() ? tr("Both saved. Return to menu and disconnect.","双方都已保存，可以回菜单并断开联机。")
                        : net_peer_count() == 2 ? tr("Wait for your partner to save before leaving.","请等队友也保存后再退出。")
                                                : tr("Disconnected. Partner's save status unknown.","连接已断开，无法确认队友是否保存。"));
        } else {
            if (!ready_to_write()) return;
            if (t.remote_applied()) ImGui::TextDisabled(tr("Partner has saved.","队友已保存。"));
            const bool lab = cfg().test_copy;
            auto popup = lab ? tr("Confirm lab result###local_result","确认测试结算###local_result")
                             : tr("Confirm local result###local_result","确认本地结算###local_result");
            if (ImGui::Button(lab ? tr("Apply to test copy...","结算到测试副本…")
                                  : tr("Apply to my save...","结算到我的存档…"))) ImGui::OpenPopup(popup);
            if (ImGui::BeginPopupModal(popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
                if (lab) {
                    ImGui::TextColored(ImVec4(1,.8f,.3f,1),"%s",
                        tr("Back up and update only the lab copy?","仅备份并更新测试副本？"));
                    ImGui::TextUnformatted("mgmp-lab/<SteamID>/campaign01.sav");
                } else {
                    ImGui::Text(tr("Update %s?","更新 %s？"), t.path().filename().u8string().c_str());
                    ImGui::TextUnformatted(tr("A backup will be verified before replacement.","先备份并验证原档，再写入结算结果。"));
                }
                if (!r.overflow.empty())
                    ImGui::TextColored(level_colour(LogLevel::Warn),
                        tr("%u item(s) will go to trash. Retrieve them today.","有 %u 件装备将进入垃圾箱，请在当天取出。"),
                        unsigned(r.overflow.size()));
                ImGui::TextUnformatted(tr("Wait for both players to apply before leaving.","请等双方都确认保存后再离开。"));
                if (ImGui::Button(tr("Back up and apply","备份并写入"))) {
                    request_apply();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button(tr("Go back","返回"))) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
        }
    }
}

// Compatibility path for the old temporary-house workflow, and native
// selection for configurations that auto-connect before picking a home.
void draw_legacy_expedition() {
    using namespace expedition;
    const auto& t=trip();
    const auto stage=t.stage();
    const auto* panel=stage==Stage::Picking ? savefile_slot_panel() : nullptr;
    if (session_native_box()) {
        if (panel) draw_slots(*panel,t.slot());
        else ImGui::TextWrapped("%s",tr("Click Play and choose your own save.","请点开始游戏，选择自己的存档。"));
        if (status_is_error()) ImGui::TextWrapped("%s",problem(status()));
        return;
    }
    const char* guide = nullptr;
    switch (stage) {
        case Stage::Picking: guide = "点游戏里的「开始游戏」，选择在家的存档，然后在这里勾选两只猫。"; break;
        case Stage::Locked:
            guide = !t.guest() ? "已锁定，正在等待客机的两只猫。"
                  : t.offer_acknowledged() ? "房主已收到你的两只猫，正在等待组队。"
                                           : "已发送选猫信息，等待房主自动回执。未送达将自动重试。";
            break;
        case Stage::Staging: guide = "正在核对双方的临时存档。"; break;
        case Stage::House: guide = "临时住宅已就绪。请房主带这四只猫一起出发。"; break;
        case Stage::Adventure: guide = "出发队伍已验证。成功回家后，请等待共同结算界面。"; break;
        case Stage::Prepared:
        case Stage::Confirming: guide = "正在核对返程存档，未收到回执会自动重试。请保持连接，不要过夜或退出。"; break;
        case Stage::Review: guide = "已核对返程结果，尚未保存。轮选后双方都要确认分配，再分别点「备份并写入」。"; break;
        case Stage::Applied: guide = cfg().test_copy
            ? "测试副本已更新，备份在 mgmp-lab/账号/mgmp_backups。"
            : "本地存档已更新，备份在 saves/mgmp_backups。"; break;
        case Stage::Aborted: guide = "本次联机已中止，原存档保留。"; break;
        default: break;
    }
    if (panel) {
        ImGui::TextWrapped("%s",t.slot()>=0
            ? tr("Choose two cats, then lock your selection.","请在下面选择两只猫，确认后锁定。")
            : tr("Pick a home save. The preview is read-only.","选择一个在家的存档。预览只读，不会修改原档。"));
        draw_slots(*panel,t.slot());
    } else if (g.chinese && guide) ImGui::TextWrapped("%s",guide);
    if (status_is_error()) {
        ImGui::PushStyleColor(ImGuiCol_Text,level_colour(LogLevel::Error));
        ImGui::TextWrapped("%s",problem(status()));
        ImGui::PopStyleColor();
    } else if (!g.chinese && !panel) ImGui::TextWrapped("%s",status());
    if (stage == Stage::Aborted) {
        if (expedition::private_map_pending())
            ImGui::TextWrapped(tr("Unmerged map locked. Press Esc to return to the menu, then disconnect and reselect your save.",
                "双猫临时地图已锁定。按 Esc 回主菜单，断开联机后重新选档。"));
        else
            ImGui::TextWrapped(tr("Return to the menu and disconnect to start over.","回主菜单并断开联机，再重新组队。"));
        return;
    }
    if (t.slot() >= 0 && cfg().test_copy)
        ImGui::Text(tr("Lab copy  /  day %lld","测试副本  /  第 %lld 天"), (long long)t.home().day);
    else if (t.slot() >= 0)
        ImGui::Text(tr("Local slot %d  /  day %lld  /  %s","本地存档 %d  /  第 %lld 天  /  %s"), t.slot()+1,
                    (long long)t.home().day, t.path().filename().u8string().c_str());
    if (stage == Stage::Picking) {
        if (!t.guest() && t.remote_locked()) ImGui::TextDisabled(tr("Guest selection locked.","队友已锁定。"));
        if (!panel || t.home().cats.empty()) return;
        const bool full = t.selected()[0].key && t.selected()[1].key;
        const auto height = ImGui::GetTextLineHeightWithSpacing() *
                            float((std::min)(size_t(6), t.home().cats.size())) + 12;
        if (ImGui::BeginChild("cats",ImVec2(0,height),ImGuiChildFlags_Borders)) {
            for (size_t i=0; i<t.home().cats.size(); ++i) {
                const auto& c = t.home().cats[i];
                const auto id = c.cat.key;
                const bool picked = t.selected()[0].key == id || t.selected()[1].key == id;
                ImGui::PushID(int(i));
                ImGui::BeginDisabled(full && !picked);
                const auto label = "#" + std::to_string(id) + "  " + c.info.name + "   " +
                                   c.info.job + "   Lv." + std::to_string(c.info.level) +
                                   tr("   age ","   猫龄 ") + std::to_string(t.home().day-c.info.birthday);
                if (ImGui::Selectable(label.c_str(), picked)) toggle(i);
                ImGui::EndDisabled();
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::TextWrapped("%s",tr("Survivors keep growth and new worn gear. Take turns choosing other loot. "
                              "Full gold and 80% of food gained per player. Dead or missing cats stay unchanged.",
                              "成功回家的猫带回成长和新穿戴的装备，剩余战利品轮流选。每人获得全部新增金币和 80% 的新增食物，死亡或失踪保留原猫。"));
        ImGui::BeginDisabled(!full);
        if (ImGui::Button(tr("Lock my two cats","锁定我的两只猫"))) request_lock();
        ImGui::EndDisabled();
        ImGui::SetItemTooltip(tr("Guest sends two records. Host sends the temporary campaign.",
                                 "客机发送两只猫的数据，房主发送临时存档副本。"));
        return;
    }
    if (stage==Stage::House || stage==Stage::Adventure) {
        if (stage==Stage::Adventure) {
            if (const auto* bag=invsync_preview(follow_here_seed()))
                ImGui::TextWrapped(tr("Host backpack   %s","房主背包    %s"),item_list(bag->items).c_str());
        }
        const auto& party = t.party();
        for (int side=0; side<2; ++side) {
            const auto i=side*2;
            ImGui::TextWrapped("%s    #%llu %s    #%llu %s",
                side==int(t.guest()) ? tr("Yours","我方") : tr("Partner","队友"),
                party.keys[i],party.cats[i].name.c_str(),party.keys[i+1],party.cats[i+1].name.c_str());
        }
    }
    if (!session_native_box()) draw_rewards(t);
}

void draw_debug_controls() {
    // ARM THE LEAVE PATH BY HAND. This exists because the feature has three
    // stages that fail identically from the outside -- the host never announced,
    // the client declined, or the client armed and never saw the button -- and
    // pressing this skips the first two. If the pause menu is open and this does
    // nothing, the fault is the click; if it works, the fault is upstream.
    if (ImGui::Button("arm leave")) leave_request_local();
    ImGui::SetItemTooltip("Pretend the host announced that it left the run:"
                          " open the pause menu and the mod presses Quit To Menu."
                          " A test of the click half on its own.");
    ImGui::SameLine();
    // Live, beside the button, because every stage of this fails invisibly and
    // reading it out of the log afterwards has already cost two rounds of "it
    // did not work" with no way to say which half.
    char leave[192];
    leave_status(leave, sizeof(leave));
    ImGui::TextDisabled("%s", leave);

    char hstat[192];
    house_status(hstat, sizeof(hstat));
    ImGui::TextDisabled("House: %s", hstat);

    // Reconnect is the one open item with no live evidence behind it, and the
    // order below is the part that is easy to get wrong: a client that only
    // lost its socket DECLINES the host's save and keeps its run, so testing
    // the save transfer needs a peer whose process actually restarted.
    if (ImGui::TreeNode("what to expect")) {
        ImGui::TextWrapped(
            "Reconnect (socket only): the client keeps its run and declines the "
            "save. The host flushes its live run to disk, then sends CATDATA, "
            "INVENTORY, an ENTERNODE for the node the run is standing in, and "
            "every ACTION of the battle in progress. A joiner visibly replays "
            "the fight from turn 0.\n\n"
            "If turn 0 disagrees, check first whether CatData is written during "
            "a battle -- the replay rebuilds the fight from the cats as pushed, "
            "and nobody has confirmed the game leaves CatData alone mid-fight.");
        ImGui::TreePop();
    }
}

void draw_diagnostics() {
    const auto display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSize(ImVec2((std::min)(554.0f, display.x-40),
                                   (std::min)(666.0f, display.y-40)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(tr("mgmp   /   Diagnostics###session","mgmp   /   联机诊断###session"))) { ImGui::End(); return; }

    const auto count = net_peer_count();
    const bool aborted = expedition::trip().stage() == expedition::Stage::Aborted;
    const bool waiting = net_role() == NetRole::Host && !steam::active() &&
                         net_active() && count < 2;
    const NetState st = session_ready() ? NetState::Ready :
                        waiting ? NetState::Listening : net_state();
    ImGui::AlignTextToFramePadding();
    if (aborted)
        ImGui::TextColored(level_colour(LogLevel::Error), "%s", tr("Run cancelled","本次已中止"));
    else if (expedition::trip().stage() == expedition::Stage::Applied && !session_ready())
        ImGui::TextColored(level_colour(LogLevel::Warn), "%s", tr("Saved locally","本地已保存"));
    else ImGui::TextColored(state_colour(st), "%s", state_name(st));
    if (count) {
        ImGui::SameLine();
        ImGui::TextDisabled(count == 1 ? tr("%u player","%u 人") : tr("%u players","%u 人"),unsigned(count));
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Log","日志"))) g.show_log = !g.show_log;
    if (g.chinese_font) {
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("中文","English"))) g.chinese = !g.chinese;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s",kBuildLabel);
    if (net_active()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s",net_role()==NetRole::Host ? tr("Host","房主") : tr("Guest","客机"));
    }
    const char* action = session_last_action();
    if (!net_active() && strcmp(session_status(),"off")) {
        ImGui::PushStyleColor(ImGuiCol_Text,level_colour(LogLevel::Error));
        ImGui::TextWrapped("%s",problem(session_status()));
        ImGui::PopStyleColor();
    } else if (net_active() && action[0]=='!') ImGui::TextWrapped("%s",problem(action));
    else if (net_active() && !steam::active() && net_role()==NetRole::Host)
        ImGui::TextDisabled("%s",config().net_loopback_only ? tr("TCP on this PC only","TCP 仅限本机") :
                           tr("TCP host","TCP 房主"));

    if (lockstep_halted())
        ImGui::TextColored(level_colour(LogLevel::Error),
                           tr("HALTED — clients are out of sync","游戏已失步，联机暂停"));

    ImGui::SeparatorText(tr("Diagnostics","联机诊断"));
    ImGui::TextWrapped("%s",session_status());
    if (expedition::status()[0]) ImGui::TextWrapped("%s",expedition::status());
    if (session_last_action()[0]) {
        const char* a = session_last_action();
        ImGui::PushStyleColor(ImGuiCol_Text,level_colour(a[0]=='!' ? LogLevel::Error : LogLevel::Good));
        ImGui::TextWrapped("%s",a);
        ImGui::PopStyleColor();
    }
    draw_debug_controls();
    ImGui::SeparatorText("Connection details");

    const NetStats s = net_stats();
    if (ImGui::BeginTable("session", 2, ImGuiTableFlags_SizingStretchProp)) {
        const NetRole r = net_role();
        row("role", "%s", r == NetRole::Host   ? "host"
                        : r == NetRole::Client ? "client" : "off");

        // "id 1" and NOT "1 of 2". The id is an identity, not an ordinal, and
        // the ordinal reading is wrong in a way that looks like a bug: peer 0
        // is ALWAYS the host, so a client correctly showing id 1 reads as
        // "1 of 2" -- which sounds like it is the first of two rather than the
        // second peer. The count belongs on its own row.
        row("this peer", "id %u%s", (unsigned)net_self(),
            net_self() == kHostPeer ? "  (peer 0 is always the host)" : "");

        uint8_t ids[8] = {};
        if (net_peer_ids(ids, 8) && net_peer_count()) {
            char buf[64]; int n = 0;
            for (uint8_t i = 0; i < net_peer_count() && i < 8; ++i)
                n += _snprintf_s(buf + n, sizeof(buf) - n, _TRUNCATE,
                                 i ? ", %u" : "%u", (unsigned)ids[i]);
            row("session", "%u peer(s): [%s]", (unsigned)net_peer_count(), buf);
        } else {
            row("session", "%u peer(s)", (unsigned)net_peer_count());
        }

        // Not the id. Once anyone has disconnected the two diverge, and it is
        // this -- the position in the sorted membership list -- that the
        // control split is computed from, so the two are worth showing apart.
        row("split index", "%u", (unsigned)net_peer_pos());

        row("messages", "%u sent / %u received / %u dropped",
            s.sent, s.received, s.dropped);
        row("bytes", "%llu out / %llu in",
            (unsigned long long)s.bytes_sent, (unsigned long long)s.bytes_received);

        ImGui::EndTable();
    }

    ImGui::SeparatorText("battle");

    if (ImGui::BeginTable("battle", 2, ImGuiTableFlags_SizingStretchProp)) {
        const bool active = lockstep_active();
        row("lockstep", "%s", active ? "active" : "idle");
        // The node seed, which is what battle identity IS -- both peers read it
        // out of MapNode+0x118 entering the same node. Two peers showing
        // different ids here are in different battles, and that alone explains
        // most "the battle just sits there" reports.
        const uint64_t bid = lockstep_battle_id();
        if (active && bid != kNoBattle) row("battle id", "%016llx", (unsigned long long)bid);
        else                            row("battle id", "--");
        row("turn", "%u", log_turn());
        row("local actor", "%s", lockstep_local_actor() ? "yes -- this peer decides"
                                                        : "no");
        // Reads the LAST combat-menu tick, not the current frame -- the scope
        // the Button hook runs in is closed by the time the panel draws. Out of
        // a battle it holds whatever the last bar said.
        row("ability bar", "%s", combatlock_engaged()
                                     ? "greyed (a peer owns this cat)" : "live");
        row("map input", "%s", follow_suppresses_local_input()
                                   ? (session_native_box()?"suggest route to host":"suppressed (following the host)")
                                   : "local");
        ImGui::EndTable();
    }

    draw_nodes();

    ImGui::SeparatorText("panel");
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::SliderFloat("scale", &g.font_scale, 0.75f, 2.5f, "%.2f"))
        ImGui::GetStyle().FontScaleMain = g.font_scale;
    ImGui::TextDisabled("VK 0x%02X toggles this panel", (unsigned)g.toggle_vk);

    ImGui::End();
}

void draw_resume_lobby(const continuity::View& v) {
    ImGui::TextWrapped("%s",v.guest ?
        tr("You joined this run. Join the same host again.","你是这次冒险的客机，请重新加入原房主。"):
        tr("You hosted this run. Wait for the same partner.","你是这次冒险的房主，请等待原来的队友。"));
    if (v.steam) {
        ImGui::Text(tr("Original partner   %llu","原队友 Steam ID   %llu"),v.partner);
        if (net_active() || steam::active()) {
            menu::Lobby reconnect;
            reconnect.page=menu::Page::Waiting;
            reconnect.partner=v.partner;
            menu::draw_lobby(reconnect);
        }
        else {
            ImGui::BeginDisabled(session_request_pending());
            if (v.guest && steam::invited_by()==v.partner &&
                menu::skin::button(tr("Accept partner's invite","接受原队友的邀请")))
                session_request_steam(false,v.partner);
            if (menu::skin::button(v.guest?tr("Join friend","加入原好友"):tr("Host for friend","作为房主等待好友")))
                session_request_steam(!v.guest,v.partner);
            ImGui::SeparatorText(tr("Or use a new room code","也可以使用新房间码"));
            if (!v.guest) {
                if (menu::skin::button(tr("Create new room","创建新房间"))) session_request_room(nullptr);
                ImGui::TextWrapped("%s",tr("Approve your original partner in this window.",
                    "将新房间码发给原队友，收到申请后仍需手动批准。"));
            } else {
                static char code[96]{};
                ImGui::SetNextItemWidth(-1);
                ImGui::InputTextWithHint("##resume_code",tr("New room code","输入新房间码"),code,sizeof code);
                if (menu::skin::button(tr("Paste","粘贴"),menu::skin::Style::Quiet,115)) {
                    if (const auto* clip=ImGui::GetClipboardText()) strncpy_s(code,clip,_TRUNCATE);
                }
                ImGui::SameLine();
                steam::room::Code parsed{};
                const auto error=steam::room::decode(code,uint64_t(std::time(nullptr)),parsed);
                ImGui::BeginDisabled(error || parsed.host!=v.partner);
                if (menu::skin::button(tr("Request to join","申请加入"))) session_request_room(code);
                ImGui::EndDisabled();
                if (code[0] && error) ImGui::TextWrapped("%s",problem(error));
                if (!error && parsed.host!=v.partner)
                    ImGui::TextWrapped("%s",tr("This room belongs to a different player.","房间码与原房主不匹配。"));
            }
            ImGui::EndDisabled();
        }
    } else {
        ImGui::SeparatorText(tr("Direct TCP","TCP 直连"));
        ImGui::BeginDisabled(net_active() || session_request_pending());
        if (v.guest) ImGui::InputText(tr("Address","房主地址"),g.addr,sizeof(g.addr));
        ImGui::InputInt(tr("Port","端口"),&g.port,0,0);
        g.port=(std::clamp)(g.port,1,65535);
        if (menu::skin::button(v.guest?tr("Join host","加入原房主"):tr("Host again","重新创建主机"))) {
            if (v.guest) session_request_join(g.addr,uint16_t(g.port));
            else session_request_host(uint16_t(g.port));
        }
        ImGui::EndDisabled();
        if (net_active() && menu::skin::button(tr("Disconnect","断开连接"))) session_request_disconnect();
    }
    const auto status=problem(session_status());
    if (strcmp(status,"off")) ImGui::TextWrapped("%s",status);
    const auto action=session_last_action();
    if (action[0]=='!' && strcmp(problem(action),status)) ImGui::TextWrapped("%s",problem(action));
}

// These notices must never absorb clicks on the real Next / Close buttons.
void draw_map_notice(bool finish,const RouteHint* route,const BagPreview* bag) {
    const auto vp=ImGui::GetMainViewport();
    const auto flags=ImGuiWindowFlags_NoDecoration|ImGuiWindowFlags_AlwaysAutoResize|
        ImGuiWindowFlags_NoMove|ImGuiWindowFlags_NoSavedSettings|ImGuiWindowFlags_NoInputs|
        ImGuiWindowFlags_NoFocusOnAppearing;
    if (finish || route) {
        if (finish) menu::skin::note(tr("Finish this screen or close inventory. Rejoin automatically on the map.",
            "请点完事件、关闭背包或完成当前选择，回到地图后自动同步。"));
        else {
            const char* types[]={"","", "入口","出口","回家","战斗","困难战斗","小头目","首领",
                "事件","可选事件","特殊事件","商店","宝箱","家具","食物","奖励","空地"};
            const char* en[]={"","", "Entrance","Exit","Home","Battle","Hard","Miniboss","Boss",
                "Event","Optional","Special","Shop","Treasure","Furniture","Food","Bonus","Empty"};
            const auto n=route->type;
            const auto* label=n<sizeof(types)/sizeof(types[0])?tr(en[n],types[n]):"";
            const auto* x=route->dx>0?tr("Right ","右"):route->dx<0?tr("Left ","左"):"";
            const auto* y=route->dy>0?tr("Down ","下"):route->dy<0?tr("Up ","上"):"";
            char caption[192]{};
            sprintf_s(caption,"%s   %s%s  %s  #%u",expedition::trip().guest()?
                tr("Suggested to host","已向房主推荐"):tr("Partner suggests","队友推荐"),x,y,label,route->index+1);
            menu::skin::note(caption);
        }
    }
    if (!bag) return;
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x+vp->WorkSize.x-14,vp->WorkPos.y+vp->WorkSize.y-14),
        ImGuiCond_Always,ImVec2(1,1));
    const auto width=(std::min)(410.f,vp->WorkSize.x*.42f);
    ImGui::SetNextWindowSizeConstraints(ImVec2(width,0),ImVec2(width,vp->WorkSize.y*.5f));
    if (ImGui::Begin("##received_gear",nullptr,flags)) {
        ImGui::TextColored(ImVec4(.58f,.92f,.97f,1),"%s",tr("Host loadout  /  read only","房主同步的装备和背包 · 只读"));
        for (const auto& cat:bag->cats) if (!cat.name.empty())
            ImGui::TextWrapped("%s    %s",cat.name.c_str(),item_list(cat.gear).c_str());
        ImGui::Separator();
        ImGui::TextWrapped("%s",item_list(bag->items).c_str());
        ImGui::TextDisabled("%s",tr("Return to map to refresh native slots.","回地图后刷新原生格子"));
    }
    ImGui::End();
}

void draw_continuity(bool escape) {
    using continuity::Panel;
    using continuity::Action;
    using menu::skin::Style;
    const auto v=continuity::view();
    const bool sync=v.panel==Panel::Sync || v.panel==Panel::Leaving;
    if (escape && (v.panel==Panel::Slot || v.panel==Panel::Abandon || v.panel==Panel::Damaged ||
                   v.panel==Panel::Finished || v.panel==Panel::Lobby)) {
        continuity::request(Action::Back);
        return;
    }
    auto button=[](const char* title,Action action) {
        const auto style=action==Action::Yes || action==Action::Resume?Style::Primary:
            action==Action::ConfirmAbandon?Style::Danger:
            action==Action::Back || action==Action::Abandon?Style::Quiet:Style::Normal;
        if (menu::skin::button(title,style)) continuity::request(action);
    };
    {
        const char* title=tr("Suspended co-op adventure","未完成的联机冒险");
        switch (v.panel) {
        case Panel::Vote:
            title=v.retry?tr("Retry this battle?","重新挑战本场战斗？"):tr("Save and exit together?","双方保存并退出？");break;
        case Panel::Lobby: title=tr("Reconnect with your partner","与原队友重连");break;
        case Panel::Damaged: title=tr("Check the co-op record","联机记录无法读取");break;
        case Panel::Abandon: title=tr("Abandon this run?","确认放弃本次冒险？");break;
        case Panel::Finished: title=tr("Unlock without reconnecting?","不重连，直接解锁存档？");break;
        case Panel::Lost: title=tr("Adventure paused","联机已中断");break;
        case Panel::Leaving: title=tr("Returning to the menu","正在返回主菜单");break;
        case Panel::Sync:
            title=v.peer_busy?tr("Waiting for partner to finish and return to map…","等队友完成事件或关闭背包，回到地图…"):
                  continuity::awaiting_map()?tr("Loading the verified map…","正在加载已核对的共同地图…"):
                  continuity::entry_pending()?tr("Entering the saved node…","正在进入已核对的节点…"):
                  tr("Verifying the joint checkpoint…","正在核对双方断点…");
            break;
        default:break;
        }
        if (sync) {
            if (v.panel==Panel::Leaving)
                title=v.waiting_menu?tr("Waiting for your partner to reach the main menu.","本机已回到菜单，正在等待队友退出。"):
                    continuity::manual_exit()?tr("Press Esc and choose Quit to Menu, not Give Up.",
                        "请按 Esc 打开暂停菜单，点「返回主菜单」，请勿放弃冒险。"):
                    tr("Returning to the main menu. Keep the game in the foreground.","正在返回主菜单，请保持游戏窗口在前台。");
            menu::skin::note(v.error && !continuity::manual_exit()?problem(v.error):title);
            return;
        }
        const auto id="##checkpoint-"+std::to_string(int(v.panel));
        menu::skin::begin(id.c_str(),title,660,v.panel==Panel::Lobby?610.f:465.f,false);
        if (v.slot>=0) {
            ImGui::TextDisabled(tr("Slot %d   /   %s   /   checkpoint %llu","存档 %d   ·   %s   ·   断点 %llu"),
                v.slot+1,v.guest?tr("Guest","客机"):tr("Host","房主"),v.generation);
        }
        ImGui::Separator();
        if (v.panel==Panel::Slot) {
            ImGui::TextWrapped("%s",v.review?
                tr("Return confirmed. Continue the shared draft and check each local payment.",
                   "本局已返程。继续同步装备轮选，并核对双方的写档记录。"):
                v.target.battle()?tr("Resume at the start of this battle with its original seed and gear.",
                   "从本场战斗开始前续玩，保留当时的装备、消耗品和随机种子。"):
                tr("Resume from the last shared map. Unfinished choices return to before the node.",
                   "从双方最后共同保存的地图继续。未完成的事件、商店和升级将回到进入节点前。"));
            ImGui::TextWrapped("%s",tr("This slot is reserved. Other slots remain independent.",
                "此槽位在续玩或放弃前保留。其他槽位可照常单机游玩。"));
            button(v.review?tr("Continue settlement","继续合作返程"):tr("Continue co-op adventure","继续联机冒险"),Action::Resume);
            if (v.done) button(tr("Verify both receipts and unlock","核对双方写档记录并解锁"),Action::Close);
            if (!v.paid) button(tr("Abandon and keep the original home","放弃冒险，保留出发前的存档"),Action::Abandon);
        } else if (v.panel==Panel::Damaged) {
            ImGui::TextWrapped("%s",tr("The co-op journal is incomplete, busy or incompatible. No save has been opened.",
                "联机记录损坏、正被占用或版本不匹配。已阻止加载此槽位，请保留 mgmp_runs 和 mgmp_returns 以便排查。"));
        } else if (v.panel==Panel::Finished) {
            ImGui::TextWrapped("%s",tr("Both saves are recorded here. If your partner still needs your receipt, cancel and reconnect first. Only unlock if both PCs offer this option or the other slot is already unlocked. Rewards will not be applied again.",
                "本机已收到双方写档记录。若队友还缺回执，请取消并重连。仅当两台电脑都显示可解锁，或另一方已解锁时才继续。解锁不会再次发放奖励。"));
            button(tr("Cancel","取消"),Action::Back);
            button(tr("Confirm both sides are done and unlock","确认双方均已完成，解锁本机存档"),Action::ConfirmUnlock);
        } else if (v.panel==Panel::Abandon) {
            if (v.review) ImGui::TextWrapped("%s",tr("Confirm that neither side has saved. Reconnect first if you are unsure.",
                "请先与队友核对双方都尚未写入。若不确定，请取消并重连确认。"));
            ImGui::TextWrapped("%s",tr("This ends your ability to resume together. No progress or rewards will be applied. Your partner must also abandon locally.",
                "放弃后双方便无法再继续这场冒险。本机原档保持不变，不发放奖励。请告知队友也在本机放弃。"));
            button(tr("Confirm abandonment","确认放弃本次冒险"),Action::ConfirmAbandon);
            button(tr("Cancel","取消"),Action::Back);
        } else if (v.panel==Panel::Lobby) draw_resume_lobby(v);
        else if (v.panel==Panel::Vote) {
            ImGui::TextWrapped("%s",v.retry?
                tr("Both players will replay this battle. Damage, deaths and items used in this attempt will be rolled back.",
                   "双方将一起读回本场战斗开始前。撤销这次尝试中的伤害、死亡与消耗。可改变打法，随机种子保持不变。"):
                tr("Both players will return to the menu. A battle resumes at its start. Other unfinished nodes resume on the map.",
                   "双方一起返回菜单。战斗会从本场开始前重打，未完成的其他节点回到进入前的地图。"));
            ImGui::Text(tr("Time remaining   %u s","剩余 %u 秒"),v.seconds);
            if (v.approved)
                ImGui::TextWrapped("%s",tr("Waiting for your partner and both disk checks…","已同意，等待队友确认及双方断点校验…"));
            else {
                button(tr("Agree","同意"),Action::Yes);
                button(tr("Decline and continue","拒绝，继续游玩"),Action::No);
            }
        } else if (v.panel==Panel::Lost) {
            ImGui::TextWrapped("%s",tr("Return to the menu and choose this slot again. Existing local receipts are preserved.",
                "请返回菜单，重新选择原来的存档。已保存的断点和结算凭据会保留。"));
            button(tr("Return to menu","返回主菜单"),Action::Close);
        }
        if (v.error) ImGui::TextWrapped("%s",problem(v.error));
        if (v.panel==Panel::Slot || v.panel==Panel::Damaged || v.panel==Panel::Lobby)
            button(tr("Back to save selection","返回存档选择"),Action::Back);
    }
    menu::skin::end();
}

// Open the game's own pause sidebar once, only on our foreground game
// window. No system-wide input, foreground switches or cached native actors.
void pump_pause_key() {
    static bool sent=false;
    static ULONGLONG release_at=0;
    if (release_at && (GetTickCount64()>=release_at || !continuity::leaving())) {
        if (g.hwnd) PostMessageW(g.hwnd,WM_KEYUP,VK_ESCAPE,LPARAM(0xc0010001u));
        release_at=0;
    }
    if (!continuity::leaving()) {sent=false;return;}
    if (sent || !g.hwnd || GetForegroundWindow()!=g.hwnd) return;
    if (!continuity::should_open_pause() || continuity::manual_exit()) return;
    if (PostMessageW(g.hwnd,WM_KEYDOWN,VK_ESCAPE,LPARAM(0x00010001))) {
        sent=true;
        release_at=GetTickCount64()+90;
    }
}

// --- input ------------------------------------------------------------------

LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // The toggle is read before ImGui sees anything, so the panel can always be
    // dismissed even if it has somehow captured the keyboard.
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && wp == (WPARAM)g.toggle_vk) {
        if (lp & (1LL << 30)) return 0; // a held key is still one toggle
        g.visible = !g.visible;
        if (g.ready) {
            // Drop any half-finished input state, or a button held when the
            // panel was dismissed stays held when it comes back.
            ImGui::GetIO().ClearInputKeys();
            ImGui::GetIO().ClearInputMouse();
        }
        return 0;
    }

    // The native pause sidebar owns the synthetic Escape and the entire
    // manual fallback. Never trap someone on a failed departure.
    if (continuity::manual_exit() || (wp==VK_ESCAPE && continuity::leaving() &&
        (msg==WM_KEYDOWN || msg==WM_KEYUP)))
        return CallWindowProcW(g.prev_wndproc,hwnd,msg,wp,lp);

    const bool down=msg==WM_LBUTTONDOWN || msg==WM_LBUTTONDBLCLK ||
        msg==WM_RBUTTONDOWN || msg==WM_RBUTTONDBLCLK || msg==WM_MBUTTONDOWN ||
        msg==WM_MBUTTONDBLCLK || msg==WM_XBUTTONDOWN || msg==WM_XBUTTONDBLCLK;
    const bool up=msg==WM_LBUTTONUP || msg==WM_RBUTTONUP || msg==WM_MBUTTONUP || msg==WM_XBUTTONUP;
    const bool wheel=msg==WM_MOUSEWHEEL || msg==WM_MOUSEHWHEEL;
    const bool keydown=msg==WM_KEYDOWN || msg==WM_SYSKEYDOWN;
    const bool keyup=msg==WM_KEYUP || msg==WM_SYSKEYUP;
    const bool private_map=(down || (msg==WM_KEYDOWN && wp!=VK_ESCAPE)) && expedition::private_map_blocks_input();
    const bool modal=menu::modal() || expedition::native_review() || continuity::blocks_input();
    const bool feed=g.ready && (g.visible || g.player_ui || modal || g.captured_buttons ||
        (keyup && wp<256 && g.captured_keys[wp]));
    if (feed && ImGui_ImplWin32_WndProcHandler(hwnd,msg,wp,lp)) return 1;
    if (msg==WM_KILLFOCUS) {
        g.captured_buttons=0;
        memset(g.captured_keys,0,sizeof(g.captured_keys));
    }
    // Match releases to the consumer of the press. In particular, moving
    // onto the tab mid-drag must not strand a native drag, and the mouse-up
    // dismissing the sheet must not also select the cat underneath.
    if (down || up || wheel || msg==WM_MOUSEMOVE) {
        POINT pt{short(LOWORD(lp)),short(HIWORD(lp))};
        if (wheel) ScreenToClient(hwnd,&pt);
        const bool claimed=modal || private_map || menu::hit(float(pt.x),float(pt.y)) ||
            (g.visible && g.ready && ImGui::GetIO().WantCaptureMouse);
        const unsigned mask=msg>=WM_XBUTTONDOWN && msg<=WM_XBUTTONDBLCLK ?
            (HIWORD(wp)==XBUTTON1?8u:16u):msg>=WM_MBUTTONDOWN?4u:msg>=WM_RBUTTONDOWN?2u:1u;
        if (down && claimed) {g.captured_buttons|=mask; return 1;}
        if (up && (g.captured_buttons&mask)) {g.captured_buttons&=~mask; return 1;}
        if (wheel && claimed) return 1;
        if (msg==WM_MOUSEMOVE && (g.captured_buttons || (claimed &&
            !(wp&(MK_LBUTTON|MK_RBUTTON|MK_MBUTTON|MK_XBUTTON1|MK_XBUTTON2))))) return 1;
    }
    const bool keyboard=modal || private_map || (wp==VK_ESCAPE && menu::inspection_pinned() && ui_partner_visible()) ||
                        (g.visible && g.ready && ImGui::GetIO().WantCaptureKeyboard);
    if (keydown && wp<256 && keyboard) {g.captured_keys[wp]=true; return 1;}
    if (keyup && wp<256 && g.captured_keys[wp]) {g.captured_keys[wp]=false; return 1;}
    if (msg==WM_CHAR && keyboard) return 1;
    return CallWindowProcW(g.prev_wndproc, hwnd, msg, wp, lp);
}

// --- bring-up ---------------------------------------------------------------

HWND game_window() {
    HMODULE ogl = GetModuleHandleA("opengl32.dll");
    if (!ogl) return nullptr;
    auto get_dc = (fn_wglGetCurrentDC)GetProcAddress(ogl, "wglGetCurrentDC");
    if (!get_dc) return nullptr;
    HDC dc = get_dc();
    return dc ? WindowFromDC(dc) : nullptr;
}

// Runs on the first swap, because that is the first moment a GL context is
// current -- the font atlas is a texture and cannot be built before one exists.
bool bring_up() {
    g.hwnd = game_window();
    if (!g.hwnd) {
        log_line("UI", "!! no window behind the current GL DC -- the panel is OFF");
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();

    // No imgui.ini. The working directory is the game's, and the loopback test
    // runs two instances out of it -- they would fight over one settings file
    // and each would restore the other's window layout.
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;

    // The game hides the OS cursor and draws its own from textures/cursor/*.png
    // (see glaiel::SetCursor), so an OS-cursor-driven pointer would be
    // invisible over the panel. ImGui draws its own instead.
    io.MouseDrawCursor = true;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;

    // Use a scalable UI font on high-resolution displays. Only offer the
    // translated panel when a suitable local font is present. ImGui 1.92
    // loads the glyphs for individual names and menu labels on demand.
    wchar_t win[MAX_PATH]{};
    bool have_font = false;
    if (GetWindowsDirectoryW(win, MAX_PATH)) {
        for (auto file : {L"msyh.ttc", L"Deng.ttf", L"simhei.ttf", L"segoeui.ttf"}) {
            auto path = std::filesystem::path(win) / L"Fonts" / file;
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
            if (io.Fonts->AddFontFromFileTTF(path.u8string().c_str(), 19.0f)) {
                have_font = true;
                g.chinese_font = wcscmp(file,L"segoeui.ttf") != 0;
                g.chinese = g.chinese_font && PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
                break;
            }
        }
    }
    if (!have_font) io.Fonts->AddFontDefault();
    if (g.chinese_font) {
        const auto kai=std::filesystem::path(win)/L"Fonts"/L"simkai.ttf";
        if (GetFileAttributesW(kai.c_str())!=INVALID_FILE_ATTRIBUTES)
            menu::skin::heading_font(io.Fonts->AddFontFromFileTTF(kai.u8string().c_str(),34.f));
    }
    ImGui::StyleColorsDark();
    auto& style = ImGui::GetStyle();
    style.FontScaleMain = g.font_scale;
    style.WindowPadding = {15,13};
    style.FramePadding = {9,6};
    style.ItemSpacing = {9,8};
    style.WindowRounding = 10;
    style.FrameRounding = 5;
    style.GrabRounding = 4;
    style.Colors[ImGuiCol_WindowBg] = {0.075f,0.090f,0.115f,0.97f};
    style.Colors[ImGuiCol_TitleBgActive] = {0.14f,0.28f,0.32f,1.0f};
    style.Colors[ImGuiCol_Header] = {0.14f,0.26f,0.30f,1.0f};
    style.Colors[ImGuiCol_Button] = {0.15f,0.33f,0.38f,1.0f};
    style.Colors[ImGuiCol_ButtonHovered] = {0.18f,0.44f,0.51f,1.0f};
    style.Colors[ImGuiCol_ButtonActive] = {0.12f,0.28f,0.32f,1.0f};
    style.Colors[ImGuiCol_CheckMark] = {0.48f,0.91f,0.76f,1.0f};

    if (!ImGui_ImplWin32_Init(g.hwnd)) {
        log_line("UI", "!! ImGui_ImplWin32_Init failed -- the panel is OFF");
        ImGui::DestroyContext();
        return false;
    }
    // GLSL 150 -- ApplicationBase::RefreshWindow asks for a CORE 3.2 context,
    // and core profile has no compatibility fallback to fall back to.
    if (!ImGui_ImplOpenGL3_Init("#version 150")) {
        log_line("UI", "!! ImGui_ImplOpenGL3_Init failed -- the panel is OFF");
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        return false;
    }

    log_line("UI", "panel up -- imgui %s, win32 + gl3 core, hwnd %p, VK 0x%02X toggles",
             IMGUI_VERSION, (void*)g.hwnd, (unsigned)g.toggle_vk);
    return true;
}

} // namespace

// ---------------------------------------------------------------------------

namespace menu {
const char* tr(const char* en,const char* zh) { return mgmp::tr(en,zh); }
const char* problem(const char* text) { return mgmp::problem(text); }
bool chinese() { return g.chinese; }
std::string loot_label(const expedition::Item& item) { return mgmp::loot_label(item); }
const ItemText& catalog() { return item_text(); }
std::string item_description(const std::string& name) { return item_text().lookup(name,true,g.chinese); }
void draw_legacy() { draw_legacy_expedition(); }
}

void ui_init() {
    g.enabled   = cfg().ui;
    g.visible   = false;
    menu::init(cfg().net_addr,int(cfg().net_port));
    g.toggle_vk = cfg().ui_key;
    _snprintf_s(g.addr, sizeof(g.addr), _TRUNCATE, "%s", cfg().net_addr);
    g.port = (int)cfg().net_port;

    if (!g.enabled) {
        log_line("UI", "panel OFF (set ui.enabled in mgmp.json)");
        return;
    }

    // The diagnostic toggle must work even before a drawable scene is ready.
    HWND hwnd = game_window();
    if (!hwnd) {
        // Not fatal: ui_on_swap retries, and on the very first frames there may
        // be no current DC on this thread yet.
        log_line("UI", "window not resolvable yet -- input hookup deferred to the first swap");
        return;
    }
    g.hwnd = hwnd;
    g.prev_wndproc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)&wndproc);
    if (!g.prev_wndproc)
        log_line("UI", "!! could not subclass the game window -- the panel will draw"
                       " but will not take input");
}

void ui_shutdown() {
    // The WndProc is deliberately NOT restored, for the same reason
    // overlay_shutdown leaves the SDL slot alone: a session can end and begin
    // again inside one process, and a panel that silently loses its input the
    // second time is the asymmetry that is easy to write and hard to notice.
    // The mod is injected and never unloaded.
    //
    // The ImGui context is left standing too -- destroying it frees GL objects,
    // and shutdown can run from a thread with no current context.
    g.visible = false;
    menu::clear_hit();
}

bool ui_captures_input() {
    if (continuity::manual_exit()) return false;
    if (continuity::blocks_input() || expedition::native_review() || menu::modal() || g.captured_buttons) return true;
    if (!g.ready) return false;
    const auto& io=ImGui::GetIO();
    return menu::hit(io.MousePos.x,io.MousePos.y) || (g.visible && (io.WantCaptureMouse || io.WantCaptureKeyboard));
}

void ui_on_swap(void* window) {
    (void)window;
    if (!g.enabled || g.failed) return;

    // Deferred from ui_init when there was no current DC then.
    if (!g.prev_wndproc) {
        HWND hwnd = game_window();
        if (hwnd) {
            g.hwnd = hwnd;
            g.prev_wndproc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC,
                                                        (LONG_PTR)&wndproc);
            if (g.prev_wndproc)
                log_line("UI", "input hooked up on the first swap (hwnd %p)", (void*)hwnd);
        }
    }

    const bool halted = lockstep_halted();
#if defined(MGMP_LOCAL_HOME_PROBE) && defined(MGMP_LIVE_CONTROL)
    if (!control::owns_pause()) // Only CLI votes have a separate foreground Escape sender.
#endif
        pump_pause_key();
    const bool resume=continuity::blocks_input();
    const bool rewards=expedition::native_review();
    if (resume || rewards || expedition::route_view().active()) g.visible=false;
    const auto* prep=house_spectator_prep();
    g.player_ui=menu::update(resume || rewards || g.visible);
    RouteHint route{};
    const auto* hint=follow_route_hint(route)?&route:nullptr;
    const bool finish=continuity::view().finish_screen;
    const auto* bag=invsync_guest_bag();
    const auto layer=menu::layer(resume,rewards,g.visible,
        halted || prep || g.player_ui || hint || finish || bag);
    if (layer==menu::Layer::None) return;

    if (!g.ready) {
        if (!bring_up()) { g.failed = true; return; }
        g.ready = true;
    }

    // Cheap, and it keeps the pane current even on frames where nothing is
    // drawn because a window is collapsed.
    pump_log();

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    const bool escape=ImGui::IsKeyPressed(ImGuiKey_Escape,false) && !ImGui::GetIO().WantTextInput;
    if (layer==menu::Layer::Diagnostics) {
        draw_diagnostics();
        if (g.show_log) draw_log();
    } else if (layer==menu::Layer::Checkpoint) draw_continuity(escape);
    else if (layer==menu::Layer::Return) menu::draw_rewards(escape);
    else {
        if (g.player_ui) menu::draw(escape);
        if (!menu::modal()) {
            if (halted) menu::skin::note(tr("Battle out of sync. Reconnect from the original save.",
                "战斗已失步，请返回主菜单并从原存档重连。"));
            else if (hint || finish || bag) draw_map_notice(finish,hint,bag);
        }
    }
    if (prep && prep->count && !resume && !rewards && !menu::modal()) {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 16.0f,
                                       vp->WorkPos.y + vp->WorkSize.y - 16.0f),
                                ImGuiCond_Always, ImVec2(0.0f, 1.0f));
        ImGui::SetNextWindowBgAlpha(0.88f);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoSavedSettings;
        if (ImGui::Begin("##mgmp_adventure_party", nullptr, flags)) {
            ImGui::SeparatorText("Host's party");
            for (uint8_t i = 0; i < prep->count; ++i) {
                const auto& cat = prep->cats[i];
                ImGui::Text("Cat %u   %s", static_cast<unsigned>(i + 1),
                            cat.cat_class[0] ? cat.cat_class : "-");
                if (cat.eq_summary[0]) {
                    ImGui::SameLine();
                    ImGui::PushTextWrapPos(vp->WorkSize.x * 0.45f);
                    ImGui::TextDisabled("%s", cat.eq_summary);
                    ImGui::PopTextWrapPos();
                }
            }
        }
        ImGui::End();
    }
    // Keep the game cursor alone on passive notes and around the folded tab.
    const auto mouse=ImGui::GetIO().MousePos;
    ImGui::GetIO().MouseDrawCursor=!continuity::manual_exit() && (g.visible || rewards ||
        (resume && continuity::view().panel!=continuity::Panel::Sync && !continuity::leaving()) ||
        menu::hit(mouse.x,mouse.y));
    ImGui::Render();
    // RenderDrawData backs up and restores the GL state it touches, which is
    // the same discipline mgmp_overlay follows by hand -- the game's next frame
    // inherits whatever is left behind.
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

} // namespace mgmp
