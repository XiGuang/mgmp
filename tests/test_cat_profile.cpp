#include "cat_profile_fixture.h"
using namespace fixture;

namespace {
Bytes encode(const Bytes& raw) {
    Bytes record;
    CHECK(preview_record(raw,record));
    return record;
}
}

int main() {
    const ProfileSample s;
    const auto record=encode(s.raw);
    CatProfile p;
    CHECK(cat_profile(record,p));
    for (int i=0;i<7;++i) {
        CHECK(p.base[i]==5+i);
        CHECK(p.growth[i]==i);
        CHECK(p.injury[i]==-i);
    }
    CHECK(p.hp==23 && !p.full_hp());
    CHECK(p.basic[0]=="DefaultMove" && p.basic[1]=="BasicAttack");
    CHECK(p.active[0]=="Jump" && p.active[1].empty() && p.active[2]=="Spin" && p.active[3].empty());
    CHECK(p.inherited[0]=="Inherited" && p.inherited[1].empty());
    CHECK(p.passive[0]=="Smash" && p.passive_rank[0]==2);
    CHECK(p.mutation[0]=="Fangs" && p.mutation_rank[0]==1);
    CHECK(p.mutation[1].empty() && p.mutation_rank[1]==0);
    auto raw=s.raw;
    const int32_t full=0x3fffffff;
    std::memcpy(raw.data()+s.hp,&full,4);
    CHECK(cat_profile(encode(raw),p) && p.full_hp());
    raw[s.hp+4]=1;
    CHECK(cat_profile(encode(raw),p) && !p.full_hp() && p.hp==0);

    // Malformed optional fields cannot be interpreted as newer details.
    // Even when a key is bad the established name and equipment must work.
    auto reject=[&](Bytes bytes) {
        Details info;
        Outfit gear;
        const auto bad=encode(bytes);
        CHECK(describe(bad,info,&gear) && info.level==3 && gear[2].name=="Fig");
        p.hp=71;
        CHECK(!cat_profile(bad,p) && p.hp==71 && p.active[2]=="Spin");
    };
    for (const auto pos:{s.voice+7,s.stats+3,s.mods+2,s.skill+7,s.hp+4,s.equipment-1}) {
        raw=s.raw;
        raw[pos]=0x7f;
        reject(raw);
    }
    raw=s.raw;
    raw[s.skill+8]=0;
    reject(raw);
    raw=s.raw;
    raw.insert(raw.begin()+s.equipment,0);
    reject(raw);
    raw=s.raw;
    raw.erase(raw.begin()+s.equipment-1);
    reject(raw);
    CHECK(!cat_profile({},p));
    CHECK(!cat_profile(cat(117,0),p)); // older fixture omits the stat/ability prefix
    for (size_t end=0;end<record.size();++end)
        CHECK(!cat_profile(Bytes(record.begin(),record.begin()+end),p));
}
