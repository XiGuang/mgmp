#include "expedition_fixtures.h"
#include <fstream>
#include <algorithm>
#include <random>
using namespace fixture;

static void write(const Path& path, const Bytes& bytes) {
    std::ofstream f(path,std::ios::binary);
    CHECK(f && f.write(reinterpret_cast<const char*>(bytes.data()),bytes.size()));
}
static Bytes read(const Path& path) {
    std::ifstream f(path,std::ios::binary);
    CHECK(f);
    return Bytes(std::istreambuf_iterator<char>(f),{});
}
static void disk(const Bytes& src, const Result& r) {
    auto dir=std::filesystem::temp_directory_path() /
        ("mgmp-test-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    CHECK(std::filesystem::create_directory(dir));
    auto slot=dir/"steamcampaign01.sav";
    write(slot,src);
    char mirror[16]{};
    CHECK(stage_mirror(slot,42,r.updated,mirror) && std::strlen(mirror)==15);
    CHECK(mirror_matches(slot,mirror,r.updated) && !mirror_matches(slot,mirror,src));
    CHECK(!stage_mirror(slot,42,src,mirror));
    CHECK(!mirror_matches(slot,"../campaign.sav",src));
    CHECK(read(slot)==src && read(dir/mirror)==r.updated);
    write(dir/(std::string(mirror)+"-wal"), Bytes{1});
    CHECK(!mirror_matches(slot,mirror,r.updated));
    Bytes check;
    OK(read_slot(slot,check));
    CHECK(check==src);
    Path backup;
    CHECK(apply_result(dir/"unrelated.sav",65,src,r,backup));
    auto journal=dir/"steamcampaign01.sav-wal";
    write(journal,Bytes{1});
    CHECK(read_slot(slot,check) && apply_result(slot,65,src,r,backup));
    CHECK(std::filesystem::remove(journal));
    auto modified=src;
    modified.back()^=42;
    write(slot,modified);
    CHECK(apply_result(slot,65,src,r,backup) && read(slot)==modified);
    write(slot,src);
    auto opened=CreateFileW(slot.c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,0,nullptr);
    CHECK(opened!=INVALID_HANDLE_VALUE && apply_result(slot,65,src,r,backup));
    CloseHandle(opened);
    CHECK(read(slot)==src);
    auto twin=dir/"another.sav";
    CHECK(CreateHardLinkW(twin.c_str(),slot.c_str(),nullptr));
    CHECK(read_slot(slot,check) && apply_result(slot,65,src,r,backup));
    CHECK(std::filesystem::remove(twin));
    auto no_delete=CreateFileW(slot.c_str(),GENERIC_READ,FILE_SHARE_READ,
                              nullptr,OPEN_EXISTING,0,nullptr);
    CHECK(no_delete!=INVALID_HANDLE_VALUE);
    CHECK(apply_result(slot,65,src,r,backup));
    CloseHandle(no_delete);
    CHECK(read(slot)==src && read(backup)==src);
    OK(apply_result(slot,65,src,r,backup));
    CHECK(read(slot)==r.updated && read(backup)==src);
    OK(apply_result(slot,65,src,r,backup)); // retry the same confirmation
    CHECK(read(slot)==r.updated && read(backup)==src);
    CHECK(apply_result(slot,66,src,r,backup)); // stale baseline for new request
    CHECK(read(slot)==r.updated);
    std::filesystem::remove_all(dir);
}

// Verify a native four-cat departure, then construct two private home images
// from those four records. Keep all other tables and their real schemas.
// No fabricated home or edited image ever leaves process memory.
static void trial(const Bytes& source) {
    DB db(source);
    const auto run=db.select<Bytes>("SELECT data FROM files WHERE key='adventure_state'");
    CHECK(run.size()>=12+sizeof(Keys));
    Keys original;
    std::memcpy(original.data(),run.data()+12,sizeof(original));
    Party current;
    current.keys=original;
    for(int i=0;i<4;++i) {
        Details d;
        CHECK(describe(db.record(original[i]),d));
        current.identities[i]=d.identity;
    }
    CHECK(verify_departure(source,current));
    Bytes test;
    Home copy;
    OK(lab_home(source,test,copy));
    CHECK(copy.cats.size()>=2 && !DB(test).value("on_adventure"));
    for (const auto& c:copy.cats) CHECK(c.cat.record==db.record(c.cat.key));
    CHECK(DB(source).value("on_adventure")==1);
    auto home_image=[&](int offset) {
        DB copy(source);
        copy.set("on_adventure",0);
        copy.file("house_state",room({original[offset],original[offset+1]}));
        copy.exec("DELETE FROM files WHERE key='adventure_state'");
        copy.set("current_day",db.value("current_day")+10+offset);
        return copy.bytes();
    };
    const auto host=home_image(0),guest=home_image(2);
    Home h,g;
    OK(read_home(host,h));
    OK(read_home(guest,g));
    auto mine=picks(host),visitors=picks(guest);
    Keys keys;
    Bytes party;
    OK(assemble(host,mine,visitors,g.day,keys,party));
    Party a,b;
    OK(inspect_party(party,keys,mine,false,h.day,a));
    OK(inspect_party(party,keys,visitors,true,g.day,b));
    CHECK(a.identities==current.identities && b.identities==a.identities);
    auto adventure=launch(party,{keys[3],keys[2],keys[1],keys[0]});
    CHECK(verify_departure(adventure,a) && verify_departure(adventure,b));
    DB back(party);
    back.set("house_gold",a.gold+3);
    back.set("house_food",a.food+5);
    Result hr,gr;
    OK(settle(host,mine,a,false,back.bytes(),hr));
    OK(settle(guest,visitors,b,true,back.bytes(),gr));
    CHECK(hr.gold==3 && hr.food==4 && gr.gold==3 && gr.food==4);
    for(int i=0;i<2;++i) {
        CHECK(hr.survivor[i] && gr.survivor[i]);
        Details before,after;
        CHECK(describe(visitors[i].record,before));
        CHECK(describe(DB(gr.updated).record(visitors[i].key),after));
        CHECK(before.identity==after.identity && before.birthday==after.birthday);
    }
    // Simulate native auto-unequip with real, variable-length v5 records.
    // Start a second in-memory trip without gear, then return those items
    // in storage. Ownership must survive loss of the original slot.
    mgmp::WornGear hints{};
    Items rewards;
    size_t expected[2]{};
    auto bare=[&](const Bytes& image, int side) {
        DB copy(image);
        for (const auto* key : {"inventory_storage","inventory_backpack","inventory_trash"})
            copy.file(key,bucket({}));
        for (int i=side*2; i<side*2+2; ++i) {
            Details d;
            Outfit outfit;
            const auto record=copy.record(original[i]);
            CHECK(describe(record,d,&outfit));
            Bytes literal;
            CHECK(return_cat(record,record,outfit,literal));
            uint32_t n=0;
            std::memcpy(&n,literal.data(),4);
            CHECK(n<literal.size());
            Bytes raw(literal.end()-n,literal.end());
            CHECK(!worn_hints(raw,d.identity^1,hints.data()+5*i));
            CHECK(worn_hints(raw,d.identity,hints.data()+5*i));
            for (auto& item : outfit) {
                if (!item.empty() && !item.quest()) { rewards.push_back(item); ++expected[side]; }
                item={"",{5,0,0,0,0}};
            }
            CHECK(return_cat(record,record,outfit,literal));
            copy.put_cat(original[i],literal);
        }
        return copy.bytes();
    };
    const auto naked_host=bare(host,0),naked_guest=bare(guest,1);
    auto hosts=picks(naked_host),guests=picks(naked_guest);
    OK(assemble(naked_host,hosts,guests,g.day,keys,party));
    OK(inspect_party(party,keys,hosts,false,h.day,a));
    CHECK(verify_departure(launch(party,keys),a));
    DB finish(party);
    finish.file("inventory_storage",bucket(rewards));
    OK(settle(naked_host,hosts,a,false,finish.bytes(),hr,hints));
    OK(settle(naked_guest,guests,a,true,finish.bytes(),gr,hints));
    CHECK(hr.choices.empty() && gr.choices.empty());
    CHECK(hr.stored.size()+hr.overflow.size()==expected[0]);
    CHECK(gr.stored.size()+gr.overflow.size()==expected[1]);
    std::printf("Native item records returned to their owners in memory: %zu\n",rewards.size());
    std::puts("Native departure, private home images, re-keyed party and split in memory passed");
}

// Optional read-only inspection of a local v19 fixture. No writes, never call
// apply_result on this path. No names, IDs or file contents in the log.
static void inspect(const Path& path, bool active_trial) {
    const auto source=read(path);
    DB db(source);
    const auto n=db.select<int>("SELECT count(*) FROM cats");
    CHECK(n>0);
    sqlite3_stmt* q=nullptr;
    CHECK(!sqlite3_prepare_v2(db.db,"SELECT key FROM cats",-1,&q,nullptr));
    int count=0;
    while(sqlite3_step(q)==SQLITE_ROW) {
        auto b=db.record(sqlite3_column_int64(q,0));
        Details d;
        Outfit slots;
        CHECK(describe(b,d,&slots));
        if (!d.missing()) {
            Bytes updated;
            CHECK(return_cat(b,b,slots,updated));
            Details after;
            CHECK(describe(updated,after) && d.name==after.name && d.identity==after.identity);
        }
        ++count;
    }
    sqlite3_finalize(q);
    if (active_trial) trial(source);
    CHECK(n==count && read(path)==source);
    std::printf("Read-only v19 compatibility: %d/%d records, original unchanged\n",count,n);
}

void replay_alley(wchar_t** paths);
void replay_sewers(wchar_t** paths);
void replay_box(wchar_t** paths,const wchar_t* midway=nullptr);
void replay_private(wchar_t** paths,bool both);
void replay_marker(const wchar_t* slot,const wchar_t* moved);

int wmain(int argc,wchar_t** argv) {
    if (argc==4 && !wcscmp(argv[1],L"--replay-marker")) {
        replay_marker(argv[2],argv[3]);
        return 0;
    }
    if ((argc==4 || argc==6) && !wcscmp(argv[1],L"--replay-private")) {
        replay_private(argv+2,argc==6);
        return 0;
    }
    if (argc==7 && !wcscmp(argv[1],L"--replay-resume")) {
        replay_box(argv+2,argv[6]);
        return 0;
    }
    if (argc==6 && !wcscmp(argv[1],L"--replay-box")) {
        replay_box(argv+2);
        return 0;
    }
    if (argc==5 && !wcscmp(argv[1],L"--replay-sewers")) {
        replay_sewers(argv+2);
        return 0;
    }
    if (argc==9 && !wcscmp(argv[1],L"--replay-alley")) {
        replay_alley(argv+2);
        return 0;
    }
    if (argc==4 && !wcscmp(argv[1],L"--audit")) {
        SettlementAudit a;
        OK(audit_settlement(read(argv[2]),read(argv[3]),a));
        std::printf("Day %lld: +%lld gold, +%lld food. %zu/%zu cats changed. Storage +%zu, trash +%zu.\n",
                    a.day,a.gold,a.food,a.changed.size(),a.cats,a.stored,a.overflow);
        for (const auto& cat : a.changed)
            std::printf("#%llu %s Lv%u -> %s Lv%u (%s)\n",cat.key,cat.before.job.c_str(),
                        cat.before.level,cat.after.job.c_str(),cat.after.level,
                        cat.after.retired() ? "retired" : "active");
        for (const auto& item : a.gains) std::printf("  + %s\n",item.name.c_str());
        return 0;
    }
    if (argc==2) { inspect(argv[1],false); return 0; }
    if (argc==3 && !wcscmp(argv[1],L"--trial")) { inspect(argv[2],true); return 0; }
    CHECK(argc==1);
    const auto host=home(100,10), guest=home(200,90);
    {
        uint8_t mask=0;
        OK(starting_routes(host,mask));
        CHECK(mask==1);
        for (int desert:{0,1}) for (int lab:{0,1}) {
            DB copy(host);
            copy.set("mapflag_DesertUnlocked",desert);
            copy.set("mapflag_LabUnlocked",lab);
            const auto image=copy.bytes();
            const auto before=image;
            OK(starting_routes(image,mask));
            CHECK(mask==(desert?(lab?7:3):1) && image==before);
        }
        auto reject=[&](const Bytes& image) {
            mask=7;
            CHECK(starting_routes(image,mask) && !mask);
        };
        DB copy(host);
        copy.set("mapflag_DesertUnlocked",1);
        OK(starting_routes(copy.bytes(),mask));
        CHECK(mask==3);
        copy.exec("UPDATE properties SET data='1' WHERE key='mapflag_DesertUnlocked'");
        reject(copy.bytes());
        copy.set("mapflag_DesertUnlocked",0);
        copy.exec("INSERT INTO properties VALUES('mapflag_LabUnlocked',1.0)");
        reject(copy.bytes());
        copy.set("mapflag_LabUnlocked",2);
        reject(copy.bytes());
        copy.set("mapflag_LabUnlocked",-1);
        reject(copy.bytes());
        reject(launch(host,{1,2,3,8}));
        reject(Bytes(512,0));
    }
    {
        DB yard(host);
        yard.file("house_state",room({1,2,3,4,5},2));
        yard.put_cat(4,cat(104,9)); // age one, indoors
        Home h;
        OK(read_home(yard.bytes(),h));
        CHECK(h.cats.size()==2 && h.cats[0].cat.key==1 && h.cats[1].cat.key==2);
        CHECK(h.cats[1].info.birthday==8);
        CHECK(!h.cats[0].saved_outdoor && h.cats[1].saved_outdoor);
        Bytes translated;
        CHECK(!travel_cat(yard.record(4),10,0,translated));
        CHECK(travel_cat(yard.record(2),10,0,translated));
        Details d;
        CHECK(describe(translated,d) && d.birthday==-2 && d.eligible(0));
        // Moving the same kitten outside must not make it eligible.
        yard.file("house_state",room({1,3,4,5},4));
        OK(read_home(yard.bytes(),h,true));
        CHECK(h.cats.size()==1 && h.cats[0].cat.key==1 && !h.cats[0].saved_outdoor);
    }
    {
        Home preview;
        Bytes copy;
        OK(lab_home(host,copy,preview));
        CHECK(copy==host && preview.cats.size()==2);
        CHECK(lab_home(launch(host,{1,1,2,8}),copy,preview) && copy.empty());
        CHECK(lab_home(Bytes(512,0),copy,preview) && copy.empty());
        const auto away=launch(host,{1,2,3,8});
        OK(lab_home(away,copy,preview));
        CHECK(preview.cats.size()==3 && DB(away).value("on_adventure")==1);
        CHECK(DB(copy).record(8)==DB(host).record(8) && DB(copy).value("house_gold")==100);
    }
    auto mine=picks(host), theirs=picks(guest);
    CHECK(mine[0].key==theirs[0].key && mine[1].key==theirs[1].key);
    Keys keys{};
    Bytes sandbox;
    OK(assemble(host,mine,theirs,90,keys,sandbox));
    CHECK((keys==Keys{1,2,9,10}));
    CHECK(DB(sandbox).record(3)==DB(host).record(3));
    Party hp,gp;
    OK(inspect_party(sandbox,keys,mine,false,10,hp));
    OK(inspect_party(sandbox,keys,theirs,true,90,gp));
    CHECK(gp.identities==hp.identities && gp.identities[2]==201);
    CHECK(verify_house_sync(sandbox,hp) && !verify_house_sync(guest,hp));
    DB changed_home(sandbox);
    changed_home.put_cat(9,cat(999,6,0));
    CHECK(!verify_house_sync(changed_home.bytes(),gp));
    CHECK(DB(sandbox).record(9)==cat(201,6,0,0,"Original"));
    auto adventure=launch(sandbox,{10,9,2,1});
    CHECK(verify_departure(adventure,hp) && verify_departure(adventure,gp));
    CHECK(!verify_departure(sandbox,hp) && !verify_departure(launch(sandbox,{1,2,2,10}),gp));
    auto prep_party=hp;
    DB prep(adventure);
    prep.set("house_gold",104); prep.set("house_food",6);
    CHECK(verify_departure(prep.bytes(),prep_party));
    CHECK(prep_party.gold==104 && prep_party.food==109);
    prep.put_cat(9,cat(999,6,0));
    CHECK(!verify_departure(prep.bytes(),prep_party));
    Home invalid;
    CHECK(read_home(adventure,invalid));
    const auto returned=finish(sandbox);
    Result a,b;
    OK(settle(host,mine,prep_party,false,returned,a));
    CHECK(a.gold==3 && a.food==9);
    OK(settle(host,mine,hp,false,returned,a));
    OK(settle(guest,theirs,gp,true,returned,b));
    CHECK(a.survivor[0] && !a.survivor[1] && b.survivor[0] && !b.survivor[1]);
    CHECK(a.gold==7 && b.gold==7 && a.food==9 && b.food==9);
    CHECK(hp.cats[2].identity==201 && b.returned[0].level==6 && b.returned[0].retired());
    CHECK(a.returned[0].level==4 && !a.returned[1].identity && !b.returned[1].identity);
    DB h(a.updated),g(b.updated);
    CHECK(h.value("house_gold")==107 && h.value("house_food")==118);
    CHECK(g.value("house_gold")==207 && g.value("house_food")==218);
    CHECK(h.record(1)==cat(101,6,4,2,"RunItem") && h.record(2)==mine[1].record);
    CHECK(g.record(1)==cat(201,86,6,2,"OtherItem") && g.record(2)==theirs[1].record);
    CHECK(h.inventory()==bucket({gear("Original")}) && g.inventory()==h.inventory());
    CHECK(g.record(3)==DB(guest).record(3) && g.value("keep_me")==210);
    CHECK(g.select<int>("SELECT count(*) FROM cats")==6);
    CHECK(g.select<Bytes>("SELECT data FROM files WHERE key='pedigree'")==
          DB(guest).select<Bytes>("SELECT data FROM files WHERE key='pedigree'"));
    disk(host,a);
    disk(guest,b);
    CHECK(settle(guest,theirs,gp,true,adventure,b) && b.updated.empty());
    CHECK(settle(guest,mine,hp,true,returned,b) && b.updated.empty());
    DB tampered(returned);
    tampered.put_cat(9,cat(999,6,4,2));
    CHECK(settle(guest,theirs,gp,true,tampered.bytes(),b) && b.updated.empty());
    tampered.put_cat(9,cat(201,6,4,2));
    tampered.set("house_gold",3); tampered.set("house_food",0);
    OK(settle(guest,theirs,gp,true,tampered.bytes(),b));
    CHECK(!b.gold && !b.food);
    // Both sides independently round 4/5 of the positive net change.
    for (auto [gain,expected] : std::vector<std::pair<int64_t,uint32_t>>{
             {-1,0},{0,0},{1,1},{2,2},{3,2},{4,3},{5,4},{18,14},{29,23},{900000000,720000000}}) {
        DB meal(returned);
        meal.set("house_food",hp.food+gain);
        Result x,y;
        OK(settle(host,mine,hp,false,meal.bytes(),x));
        OK(settle(guest,theirs,gp,true,meal.bytes(),y));
        CHECK(x.food==expected && y.food==expected && x.gold==7 && y.gold==7);
        CHECK(DB(x.updated).value("house_food")==109+expected);
        CHECK(DB(y.updated).value("house_food")==209+expected);
    }
    auto duplicate=theirs;
    duplicate[1].key=duplicate[0].key;
    CHECK(assemble(host,mine,duplicate,90,keys,sandbox));
    CHECK(inspect_party(sandbox,keys,theirs,false,90,hp));
    CHECK(inspect_party(sandbox,Keys{1,2,9,9},theirs,true,90,gp));
    DB broken(host);
    broken.file("house_state",Bytes{0,0,0,0,1,0,0,0});
    CHECK(read_home(broken.bytes(),invalid));
    broken.exec("CREATE TRIGGER unsafe AFTER UPDATE ON cats BEGIN DELETE FROM properties; END;");
    CHECK(read_home(broken.bytes(),invalid));
    auto wal=host; wal[18]=wal[19]=2;
    OK(read_home(wal,invalid));
    CHECK(read_home(Bytes(4096,42),invalid));
    Details details;
    auto record=cat(901,1);
    for (size_t n=0;n<record.size();++n)
        CHECK(!describe(Bytes(record.begin(),record.begin()+n),details));
    std::mt19937 random(111);
    for (int i=0;i<5000;++i) {
        Bytes malformed=record;
        for (int j=0;j<6;++j) malformed[random()%malformed.size()]=uint8_t(random());
        describe(malformed,details);
    }
    std::puts("Independent saves, remapping, survival, split and atomic replay passed");
}
