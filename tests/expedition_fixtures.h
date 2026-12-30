#pragma once
#include "mgmp_expedition_store.h"
#include <windows.h>
#include <winsqlite/winsqlite3.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)
#define OK(x) do { auto failure = (x); if (failure) { std::fprintf(stderr, "%s:%d: %s (%s)\n", __FILE__, __LINE__, failure, #x); std::exit(1); } } while (0)

namespace fixture {
using namespace mgmp::expedition;
template<class T> void append(Bytes& b, T t) {
    size_t start = b.size();
    b.resize(start + sizeof(t));
    std::memcpy(b.data()+start, &t, sizeof(t));
}
inline void str(Bytes& b, const std::string& text) {
    append<uint64_t>(b, text.size());
    b.insert(b.end(), text.begin(), text.end());
}
inline Item gear(const std::string& name, int32_t charges=-1, uint8_t condition=0) {
    Bytes bytes{5,0,0,0,1};
    str(bytes,name); str(bytes,"");
    append(bytes,charges);
    append<uint32_t>(bytes,0); append<uint32_t>(bytes,0);
    append<uint32_t>(bytes,9999999);
    bytes.push_back(0xff); bytes.push_back(condition);
    return {name,bytes};
}
inline Bytes bucket(const Items& items) {
    Bytes b;
    append<uint32_t>(b,uint32_t(items.size()));
    for (const auto& item : items) b.insert(b.end(),item.bytes.begin(),item.bytes.end());
    return b;
}
inline Bytes cat(uint64_t id, int64_t birthday, uint32_t level=0, uint64_t flags=0,
                 const std::string& item="") {
    Bytes b;
    append<uint32_t>(b,19);
    append(b,id);
    append<uint64_t>(b,2);
    append<uint16_t>(b,0x732b);
    append<uint16_t>(b,'A');
    b.resize(b.size()+16);
    append(b,flags);
    b.resize(735);
    for (int i=0;i<5;++i) {
        const bool occupied = !item.empty() && i==2;
        const auto bytes = occupied ? gear(item).bytes : Bytes{5,0,0,0,0};
        b.insert(b.end(),bytes.begin(),bytes.end());
    }
    str(b,level ? "Fighter" : "Colorless");
    append(b,level);
    append<uint64_t>(b,0);
    append(b,birthday);
    append<int64_t>(b,-1);
    b.resize(b.size()+87);
    Bytes encoded;
    append<uint32_t>(encoded,uint32_t(b.size()));
    encoded.push_back(0xf0);
    size_t n=b.size()-15;
    while(n>=255) {encoded.push_back(255); n-=255;}
    encoded.push_back(uint8_t(n));
    encoded.insert(encoded.end(),b.begin(),b.end());
    return encoded;
}
inline Bytes with_passive(Bytes record,const std::string& name,uint32_t rank) {
    Details info;
    Bytes raw,slots;
    CHECK(describe(record,info) && preview_raw(record,info.identity,raw));
    for (int i=0;i<4;++i) {
        str(slots,i?"None":name);
        append<uint32_t>(slots,i?1:rank);
    }
    CHECK(slots.size()<735 && raw.size()>735);
    std::copy(slots.begin(),slots.end(),raw.begin()+735-slots.size());
    CHECK(preview_record(raw,record));
    return record;
}
inline Item grant() {
    auto it=gear("Stick",4);
    it.bytes[it.bytes.size()-10]=6;
    return it;
}
inline Bytes room(const std::vector<uint64_t>& keys, uint64_t stray=0) {
    Bytes b;
    append<uint32_t>(b,0);
    append<uint32_t>(b,uint32_t(keys.size()));
    for (auto key : keys) {
        append(b,key);
        str(b,key==stray ? "" : "Floor1_Large");
        append(b,2.0*key); append(b,1.0); append(b,4.0);
    }
    return b;
}

struct DB {
    sqlite3* db = nullptr;
    DB() { CHECK(!sqlite3_open(":memory:",&db)); }
    explicit DB(const Bytes& b) : DB() {
        auto* data = static_cast<unsigned char*>(sqlite3_malloc(int(b.size())));
        CHECK(data);
        std::memcpy(data,b.data(),b.size());
        data[18]=data[19]=1;
        CHECK(!sqlite3_deserialize(db,"main",data,b.size(),b.size(),
             SQLITE_DESERIALIZE_FREEONCLOSE|SQLITE_DESERIALIZE_RESIZEABLE));
    }
    ~DB() { CHECK(!sqlite3_close(db)); }
    DB(const DB&)=delete;
    void exec(const std::string& sql) {
        char* error=nullptr;
        if (sqlite3_exec(db,sql.c_str(),nullptr,nullptr,&error)!=SQLITE_OK) {
            std::fprintf(stderr,"fixture sqlite: %s\n",error);
            std::exit(1);
        }
    }
    void set(const std::string& key, int64_t value) {
        exec("INSERT OR REPLACE INTO properties VALUES('"+key+"',"+std::to_string(value)+")");
    }
    void put(const std::string& sql,const Bytes& data) {
        sqlite3_stmt* s=nullptr;
        CHECK(!sqlite3_prepare_v2(db,sql.c_str(),-1,&s,nullptr));
        CHECK(!sqlite3_bind_blob(s,1,data.data(),int(data.size()),SQLITE_STATIC));
        CHECK(sqlite3_step(s)==SQLITE_DONE);
        sqlite3_finalize(s);
    }
    void put_cat(uint64_t key,const Bytes& data) {
        put("INSERT OR REPLACE INTO cats VALUES("+std::to_string(key)+",?)",data);
    }
    void file(const std::string& name,const Bytes& data) {
        put("INSERT OR REPLACE INTO files VALUES('"+name+"',?)",data);
    }
    template<class T> T select(const std::string& sql) {
        sqlite3_stmt* s=nullptr;
        CHECK(!sqlite3_prepare_v2(db,sql.c_str(),-1,&s,nullptr));
        CHECK(sqlite3_step(s)==SQLITE_ROW);
        T result{};
        if constexpr (std::is_same_v<T, Bytes>) {
            auto b=static_cast<const uint8_t*>(sqlite3_column_blob(s,0));
            result=Bytes(b,b+sqlite3_column_bytes(s,0));
        } else result=sqlite3_column_int64(s,0);
        sqlite3_finalize(s);
        return result;
    }
    Bytes record(uint64_t key) {
        return select<Bytes>("SELECT data FROM cats WHERE key="+std::to_string(key));
    }
    Bytes inventory(const std::string& key="inventory_storage") {
        return select<Bytes>("SELECT data FROM files WHERE key='"+key+"'");
    }
    int64_t value(const std::string& name) {
        return select<int64_t>("SELECT data FROM properties WHERE key='"+name+"'");
    }
    Bytes bytes() {
        sqlite3_int64 len=0;
        auto p=sqlite3_serialize(db,"main",&len,0);
        CHECK(p && len>0);
        Bytes b(p,p+len);
        sqlite3_free(p);
        return b;
    }
};

inline Bytes home(uint64_t base,int64_t day) {
    DB db;
    db.exec("CREATE TABLE cats(key INTEGER PRIMARY KEY,data BLOB) STRICT;"
            "CREATE TABLE files(key TEXT PRIMARY KEY,data BLOB) STRICT;"
            "CREATE TABLE properties(key TEXT PRIMARY KEY,data ANY) STRICT;");
    db.set("current_day",day);
    db.set("on_adventure",0);
    db.set("house_gold",base);
    db.set("house_food",base+9);
    db.set("keep_me",base+10);
    db.file("house_state",room({1,2,3,4,5}));
    db.file("inventory_storage",bucket({}));
    db.file("inventory_backpack",bucket({}));
    db.file("inventory_trash",bucket({}));
    db.file("pedigree",Bytes{uint8_t(base),77,255});
    db.put_cat(1,cat(base+1,day-4,0,0,"Original"));
    db.put_cat(2,cat(base+2,day-2));
    db.put_cat(3,cat(base+3,day-4,0,2));
    db.put_cat(4,cat(base+4,day));
    db.put_cat(5,cat(base+5,day-2,0,0x20));
    db.put_cat(8,cat(base+8,day-4));
    return db.bytes();
}
inline void map_start(Bytes& b,const std::string& location="start") {
    append<uint32_t>(b,10); append<uint32_t>(b,1); append<uint8_t>(b,0);
    str(b,location); append<uint32_t>(b,0); append<uint64_t>(b,22);
}
// Simulate only the native two-cat map. Production code must parse both
// rosters, validate equipment, merge saves and reload the four-cat map.
inline void private_scene(DB& launch,bool guest,const std::string& file) {
    launch.set("on_adventure",1);
    Bytes adventure;
    append<uint32_t>(adventure,5);
    Bytes team;
    append<uint64_t>(team,2);append<uint64_t>(team,2);append<uint64_t>(team,1);
    adventure.insert(adventure.end(),team.begin(),team.end());
    adventure.resize(96);
    adventure.insert(adventure.end(),team.begin(),team.end());
    launch.file("adventure_state",adventure);
    Bytes chapter(32,guest?45:98);
    str(chapter,file);
    map_start(chapter);
    launch.set("adventure_started",1);
    launch.file("chapter_map",chapter);
}
inline Bytes launch(const Bytes& sandbox,Keys order) {
    DB db(sandbox);
    db.set("on_adventure",1);
    Bytes b;
    append<uint32_t>(b,5); append<uint64_t>(b,4);
    for (auto k:order) append(b,k);
    db.file("adventure_state",b);
    return db.bytes();
}
inline Bytes finish(const Bytes& sandbox) {
    DB db(sandbox);
    db.set("house_gold",107);
    db.set("house_food",120);
    db.put_cat(1,cat(101,6,4,2,"RunItem"));
    db.put_cat(2,cat(102,8,2,0x20)); // dead but incorrectly still in house
    db.put_cat(9,cat(201,6,6,2,"OtherItem"));
    db.exec("DELETE FROM cats WHERE key=10");
    db.file("house_state",room({9,1,2}));
    return db.bytes();
}
inline Pair picks(const Bytes& b) {
    Home h;
    OK(read_home(b,h));
    CHECK(h.cats.size()==2);
    return {h.cats[0].cat,h.cats[1].cat};
}
} // namespace fixture
