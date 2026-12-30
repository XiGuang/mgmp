#pragma once
#include "expedition_fixtures.h"
namespace fixture {
struct ProfileSample {
    Bytes raw;
    size_t voice,stats,hp,mods,skill,equipment;
    ProfileSample(uint64_t id=41,int64_t birthday=19,const std::string& name="",
                  const std::string& job="Hunter",uint32_t level=3,const std::string& neck="Fig") {
        append<uint32_t>(raw,19);
        append<uint64_t>(raw,id);
        const std::u16string label=name.empty()?u"\u5c0f\u732b":std::u16string(name.begin(),name.end());
        append<uint64_t>(raw,label.size());
        for (auto c:label) append<uint16_t>(raw,c);
        str(raw,"");
        append<uint64_t>(raw,1);
        append<uint64_t>(raw,0);
        str(raw,"None");
        append<uint32_t>(raw,0);
        for (int i=0;i<8;++i) append(raw,double(i));
        for (int i=0;i<3;++i) append(raw,i);
        for (int i=0;i<14;++i) for (int j=0;j<5;++j) append(raw,j);
        append<uint64_t>(raw,0);
        voice=raw.size();
        str(raw,"Kitten");
        append(raw,1.0);
        stats=raw.size();
        for (int i=0;i<7;++i) append(raw,5+i);
        for (int i=0;i<7;++i) append(raw,i);
        for (int i=0;i<7;++i) append(raw,-i);
        str(raw,"spd");
        hp=raw.size();
        append(raw,23);
        raw.insert(raw.end(),6,0);
        mods=raw.size();
        append<uint32_t>(raw,2);
        str(raw,"str");
        append(raw,1);
        str(raw,"lck");
        append(raw,-1);
        str(raw,"DefaultMove");
        str(raw,"BasicAttack");
        skill=raw.size();
        for (const char* s:{"Jump","None","Spin","","Inherited","none","None","None"})
            str(raw,s);
        for (const char* s:{"Smash","None","Fangs","None"}) {
            str(raw,s);
            append(raw,s[0]=='S'?2:1);
        }
        equipment=raw.size();
        for (int i=0;i<5;++i) {
            const Bytes b=i==2 && !neck.empty() ? gear(neck,neck=="Fig"?2:-1).bytes : Bytes{5,0,0,0,0};
            raw.insert(raw.end(),b.begin(),b.end());
        }
        str(raw,job);
        append<uint32_t>(raw,level);
        append<uint64_t>(raw,0);
        append<int64_t>(raw,birthday);
        append<int64_t>(raw,-1);
        raw.resize(raw.size()+87);
    }
};
} // namespace fixture
