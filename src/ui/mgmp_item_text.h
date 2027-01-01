#pragma once
// Presentation only. Packet contents, item identity and draft indices always
// use the original names. Resolve this installation's strings once per game.
#include <array>
#include <charconv>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mgmp {
struct ItemText {
    using S=std::string;
    using V=std::string_view;
    std::unordered_map<S,std::array<S,2>> text,keys;
    std::unordered_map<S,S> route_areas;
    // Slot stamps are presentation only. Never infer ownership or equip
    // eligibility from this installation's item definitions.
    std::unordered_map<S,int> slots;
    int item_slot(const S& id) const {
        const auto it=slots.find(id);
        return it==slots.end()?-1:it->second;
    }
    struct SkillKeys { S name, desc, upgraded, base; };
    struct Skill { S name, desc; int rank=0; };
    std::unordered_map<S,SkillKeys> active_keys,passive_keys;
    using Stats=std::array<int,7>;
    std::unordered_map<S,Stats> gear_stats,collar_stats;

    template<class Read> void load(Read read) {
        if (!csv(read("data/text/combined.csv"))) return;
        for (auto file:{"face_items","neck_items","head_items","trinkets","weapons",
             "consumables","cursed_items","special_class_items","legendary_items",
             "beanies_quest_items","legacy_quest_items","parasites"})
            definitions(read(S("data/items/")+file+".gon"));
        // Skill IDs and translation keys often differ. The ability definition
        // also points at the base name of its upgraded variant.
        for (auto job:{"colorless","butcher","druid","fighter","hunter","jester","mage",
                       "medic","monk","necromancer","psychic","tank","thief","tinkerer","util"}) {
            skill_definitions(read(S("data/abilities/")+job+"_abilities.gon"),false);
            skill_definitions(read(S("data/passives/")+job+"_passives.gon"),true);
        }
        skill_definitions(read("data/abilities/basic_movement.gon"),false);
        skill_definitions(read("data/abilities/basic_attacks.gon"),false);
        skill_definitions(read("data/abilities/event_abilities.gon"),false);
        skill_definitions(read("data/passives/disorders.gon"),true);
    }

    static S fold(V s) {
        S result;
        for (char c:s) if (c!='_') result+=c>='a' && c<='z'?char(c-32):c;
        return result;
    }
    static S plain(V s,bool zh) {
        S out;
        for (size_t i=0;i<s.size();) {
            if (s.substr(i,3)=="\xe2\x80\x8b") {i+=3;continue;}
            if (s[i]=='[') {
                const auto end=s.find(']',i);
                if (end!=V::npos && end-i<36) {
                    const auto tag=s.substr(i+1,end-i-1);
                    if (tag.substr(0,4)=="img:") {
                        static const char* icons[][2]={{"str","力量"},{"dex","敏捷"},{"con","体质"},
                            {"int","智力"},{"cha","魅力"},{"lck","幸运"},{"spd","速度"},
                            {"shield","护盾"},{"divineshield","神圣护盾"}};
                        V label=tag.substr(4);
                        if (zh) for (auto& x:icons) if (label==x[0]) {label=x[1];break;}
                        out+=label.substr(0,1)=="{"?(zh?"属性":"stat"):S(label);
                        i=end+1;continue;
                    }
                    if (tag.substr(0,2)=="s:" || tag=="/s") {i=end+1;continue;}
                }
            }
            if (s.substr(i,4)=="{he}") {
                out+=zh?"它":"They";
                i+=4;continue;
            }
            if (s[i]=='{') {
                auto end=s.find('}',i);
                if (end!=V::npos && end-i<=48) {
                    out+=zh?"（依实例而定）":"(varies)";
                    i=end+1;continue;
                }
            }
            char c=s[i++];
            if (c=='\r') continue;
            if (c=='\n') c=' ';
            out+=c;
        }
        return out;
    }
    static bool supported(V key) {
        if (key.substr(0,10)=="AREA_NAME_") return true;
        if (key.size()<5) return false;
        const auto suffix=key.substr(key.size()-5);
        if (suffix!="_NAME" && suffix!="_DESC" &&
            (key.size()<12 || key.substr(key.size()-12)!="_DESCRIPTION")) return false;
        for (V prefix:{"ITEM_","ARMOR_","PARASITE_","CAT_CLASS_","ABILITY_","PASSIVE_","MUTATION_"})
            if (key.substr(0,prefix.size())==prefix) return true;
        return false;
    }
    // Quoted commas, embedded CRLF and escaped double quotes occur in
    // combined.csv. Locate languages by header, never by column number.
    bool csv(V input) {
        size_t en=0,zh=0;
        std::vector<S> row(1);
        bool quoted=false;
        for (size_t i=0;i<=input.size();++i) {
            const char c=i<input.size()?input[i]:'\n';
            if (c=='"') {
                if (quoted && i+1<input.size() && input[i+1]=='"') {row.back()+='"';++i;}
                else quoted=!quoted;
            } else if (!quoted && c==',') row.emplace_back();
            else if (!quoted && c=='\n') {
                if (!en) {
                    for (size_t n=1;n<row.size();++n) {
                        if (row[n]=="en") en=n;
                        if (row[n]=="zh-cn" || (!zh && row[n]=="zh")) zh=n;
                    }
                    if (!en || !zh) return false;
                } else if (row.size()>en && row.size()>zh && supported(row[0])) {
                    text[fold(row[0])]={plain(row[en],false),plain(row[zh],true)};
                }
                row.resize(1);row[0].clear();
            } else if (c!='\r') row.back()+=c;
        }
        return !quoted && !text.empty();
    }
    // Visit the root declaration, direct fields and one named sub-block.
    // Ignore deeper triggers, nested labels and conditional stat changes.
    template<class Visit> static void fields(V data,Visit visit) {
        S id;
        V prev,section;
        int depth=0;
        for (size_t i=0;i<data.size();) {
            if (data.substr(i,2)=="//") {i=data.find('\n',i);continue;}
            char c=data[i++];
            if (c=='{') {
                if (!depth) {
                    id=prev;
                    if (!id.empty()) visit(id,0,V{},V{},V{},false);
                } else if (depth==1) section=prev;
                ++depth;prev={};continue;
            }
            if (c=='}') {
                if (depth==2) section={};
                if (depth) --depth;
                prev={};continue;
            }
            if (c=='"') {
                size_t start=i;
                while (i<data.size() && data[i]!='"') {
                    if (data[i]=='\\' && i+1<data.size()) ++i;
                    ++i;
                }
                if (i>=data.size()) return;
                if (!id.empty() && depth>0 && depth<=2)
                    visit(id,depth,section,prev,data.substr(start,i-start),true);
                ++i;prev={};continue;
            }
            if (c<=' ') continue;
            auto start=i-1;
            while (i<data.size() && data[i]>' ' && data[i]!='{' && data[i]!='}' && data[i]!='"') ++i;
            auto token=data.substr(start,i-start);
            if (!id.empty() && depth>0 && depth<=2) visit(id,depth,section,prev,token,false);
            prev=token;
        }
    }
    void definitions(V data,bool collar=false) {
        auto& bonuses=collar?collar_stats:gear_stats;
        static constexpr V stats[]={"str","dex","con","int","spd","cha","lck"};
        fields(data,[&](const S& id,int depth,V section,V key,V value,bool quoted) {
            if (!depth) { bonuses[id]={};if (!collar) slots.erase(id);return; }
            if (collar ? depth!=2 || section!="stat_mods" : depth!=1) return;
            if (!collar && key=="kind") {
                static constexpr V kinds[]={"head","face","neck","weapon","trinket"};
                for (int i=0;i<5;++i) if (value==kinds[i]) slots[id]=i;
            }
            if (quoted) {
                if (!collar && (key=="name" || key=="desc")) keys[id][key=="desc"]=fold(value);
                return;
            }
            for (size_t k=0;k<7;++k) if (key==stats[k]) {
                int n=0;
                const auto end=value.data()+value.size();
                auto parsed=std::from_chars(value.data(),end,n);
                if (parsed.ec==std::errc{} && parsed.ptr==end && n>=-999 && n<=999)
                    bonuses[id][k]=n;
            }
        });
    }
    void skill_definitions(V data,bool passive) {
        auto& db=passive?passive_keys:active_keys;
        fields(data,[&](const S& id,int depth,V section,V key,V value,bool quoted) {
            if (!passive && depth==1 && key=="variant_of") db[id].base=value;
            if (!quoted || (key!="name" && key!="desc")) return;
            if (passive && depth==2 && section=="2" && key=="desc") db[id].upgraded=fold(value);
            if (passive ? depth==1 : depth==2 && section=="meta") {
                auto& entry=db[id];
                (key=="name"?entry.name:entry.desc)=fold(value);
            }
        });
    }
    S translated(const S& key,bool zh) const {
        if (key.empty()) return {};
        auto it=text.find(key);
        if (it==text.end()) return {};
        const auto& pair=it->second;
        return pair[zh && !pair[1].empty()];
    }
    Skill skill(V category,const S& id,int rank,bool zh) const {
        const bool active=category=="ABILITY";
        const auto& db=active?active_keys:passive_keys;
        const auto found=db.find(id);
        const auto* k=found!=db.end()?&found->second:nullptr;
        const auto code=fold(id);
        S prefix=S(category)+code;
        // Mutation slots also contain regular passives. Prefer a genuine
        // mutation entry if present, including one with no standalone name.
        if (category=="MUTATION" && !text.count(prefix+"NAME") && !text.count(prefix+"DESC"))
            prefix="PASSIVE"+code;
        else if (category=="MUTATION") k=nullptr;
        Skill s;
        s.rank=rank;
        s.name=translated(k && !k->name.empty()?k->name:prefix+"NAME",zh);
        if (active && k && !k->base.empty()) {
            if (id==k->base+"2") s.rank=2;
            if (s.name.empty()) {
                const auto base=db.find(k->base);
                s.name=translated(base!=db.end() && !base->second.name.empty()?
                    base->second.name:"ABILITY"+fold(k->base)+"NAME",zh);
            }
        }
        if (s.name.empty()) s.name=id;
        // A missing upgraded description must never use a rank-one value.
        const bool upgraded=!active && rank>1;
        if (k) s.desc=translated(upgraded?k->upgraded:k->desc,zh);
        if (s.desc.empty()) {
            if (upgraded) prefix+="2";
            s.desc=translated(prefix+"DESC",zh);
            if (s.desc.empty()) s.desc=translated(prefix+"DESCRIPTION",zh);
        }
        return s;
    }
    S term(V category,const S& id,bool zh) const {
        auto it=text.find(S(category)+fold(id)+"NAME");
        if (it==text.end()) return id;
        const auto& pair=it->second;
        return zh && !pair[1].empty()?pair[1]:!pair[0].empty()?pair[0]:id;
    }
    S lookup(const S& id,bool desc,bool zh) const {
        if (auto it=keys.find(id);it!=keys.end()) {
            auto label=translated(it->second[desc],zh);
            if (!label.empty()) return label;
        }
        auto suffix=fold(id)+(desc?"DESC":"NAME");
        for (auto prefix:{"ITEM","ARMOR","PARASITE"}) {
            auto label=translated(prefix+suffix,zh);
            if (!label.empty()) return label;
        }
        return desc?S{}:id;
    }
};
} // namespace mgmp
