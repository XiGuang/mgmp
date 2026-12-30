#pragma once
#include "mgmp_item_text.h"
#include "mgmp_menu.h"

namespace mgmp::menu {

// Map selection uses chapter filenames. Keep them byte-for-byte in the
// loadout and resolve only local, known starting maps for display. Never
// use a name supplied by the other player as an archive path.
template<class Read> void index_route_names(ItemText& db,Read read) {
    db.route_areas.clear();
    if (db.text.empty()) return;
    for (const char* file:{"alley.gon","desert.gon","lab.gon"}) {
        const auto data=read(std::string("data/maps/")+file);
        std::string_view header(data);
        header=header.substr(0,header.find('{'));
        while (!header.empty()) {
            const auto end=header.find_first_of("\r\n");
            auto line=header.substr(0,end);
            const auto first=line.find_first_not_of(" \t");
            if (first!=line.npos) line.remove_prefix(first);
            const auto space=line.find_first_of(" \t");
            if (space!=line.npos && line.substr(0,space)=="area_name") {
                const auto start=line.find_first_not_of(" \t",space);
                if (start==line.npos) break;
                auto token=line.substr(start);
                token=token.substr(0,token.find_first_of(" \t"));
                if (token.substr(0,10)=="AREA_NAME_" && token.size()<=80) {
                    auto key=ItemText::fold(token);
                    if (db.text.count(key)) db.route_areas.emplace(file,std::move(key));
                }
                break;
            }
            if (end==header.npos) break;
            header.remove_prefix(end+1);
        }
    }
}

inline std::string route_label(const std::string& raw) {
    const auto& db=catalog();
    auto file=raw;
    if (file.compare(0,10,"data/maps/")==0) file.erase(0,10);
    if (file.find('.')==file.npos) file+=".gon";
    const auto it=db.route_areas.find(file);
    if (it==db.route_areas.end()) return raw;
    const auto label=db.translated(it->second,chinese());
    return label.empty()?raw:label;
}

inline std::string route_conflict(const std::string& mine,const std::string& theirs) {
    if (mine.empty() || theirs.empty() || mine==theirs) return {};
    auto a=route_label(mine),b=route_label(theirs);
    // The merge checks exact filenames even when translations coincide.
    if (a==b) {a=mine;b=theirs;}
    return chinese()?"路线不同 · 我方 "+a+"，队友 "+b+"。请回主菜单重新组队，选同一路线。":
        "Routes differ · You chose "+a+", your partner chose "+b+". Return to the menu and regroup.";
}

} // namespace mgmp::menu
